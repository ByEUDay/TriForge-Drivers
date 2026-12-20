// SPDX-License-Identifier: MIT
#include <ntddk.h>
// This private context has a constant, self-referencing WDF type descriptor.
// Keep Clang from emitting a second, read-only section also named .data.
#define WDF_TYPE_DEFAULT_SECTION_NAME ".rdata"
#include <wdf.h>
#include <ntstrsafe.h>
#include "j813-dapf.h"
#include "j813-dart.h"
#include "j813-rtkit.h"
#include "j813-vhf.h"

// Map only pages assigned to this ACPI device by PnP.
#ifdef TRIFORGE_J616C
#define ASC_BASE  0x514600000ULL
#define FIFO_BASE 0x514b34000ULL
#define MAILBOX_BASE 0x514608000ULL
#define DART_BASE 0x514800000ULL
#define DAPF_BASE 0x514810000ULL
#define SRAM_BASE 0x514c00000ULL
#define J813_AFE_VERSION 0x4a363136
#else
#define ASC_BASE  0x394600000ULL
#define FIFO_BASE 0x394b34000ULL
#define MAILBOX_BASE 0x394608000ULL
#define DART_BASE 0x394800000ULL
#define DAPF_BASE 0x394810000ULL
#define SRAM_BASE 0x394c00000ULL
#define J813_AFE_VERSION 0x4a383133
#endif
#define SRAM_SIZE 0x100000
#define ASC_CONTROL 0x44
#define ASC_STATUS 0x48
#define ASC_RUN 0x10
#define ASC_STOPPED_IDLE 0x22
#define BANK_SIZE 0x1000
#define J813_AFE_FN 0x86004a13
#define TRACKPAD_TAG '813T'
#define TRACKPAD_FIRMWARE_LIMIT (128 * 1024)

typedef struct {
    struct j813_vhf input;
    volatile ULONG *asc, *fifo;
    volatile ULONG *mailbox, *dapf, *dart_fault_regs, *dart_sid0_fault;
    struct j813_dart dart;
    struct j813_dapf_result dapf_state;
    struct j813_rtkit rtkit;
    BOOLEAN sram_assigned, started_asc;
    BOOLEAN afe_gpio_readback;
    ULONG64 asc_pa, fifo_pa;
    WDFTIMER poll;
    WDFKEY key;
    ULONG stage;
    ULONG touch_status;
    ULONG input_observed[7];
    volatile LONG stopping;
} MTP_DEVICE;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MTP_DEVICE, MtpDevice)

// An MTP boot cannot be replayed after Windows re-enumerates the ACPI device.
static volatile LONG cold_start_claimed;

DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD MtpAdd;
static EVT_WDF_DEVICE_PREPARE_HARDWARE MtpPrepare;
static EVT_WDF_DEVICE_RELEASE_HARDWARE MtpRelease;
static EVT_WDF_DEVICE_D0_ENTRY MtpPowerOn;
static EVT_WDF_DEVICE_D0_EXIT MtpPowerOff;
static EVT_WDF_TIMER MtpPoll;

static void record_stage(MTP_DEVICE *ctx, ULONG stage)
{
    DECLARE_CONST_UNICODE_STRING(name, L"InputStage");
    if (ctx->key && ctx->stage != stage)
        WdfRegistryAssignULong(ctx->key, &name, stage);
    ctx->stage = stage;
}

static BOOLEAN find_range(WDFCMRESLIST raw, WDFCMRESLIST translated, ULONG64 address, ULONG length,
                         PHYSICAL_ADDRESS *physical)
{
    for (ULONG i = 0; i < WdfCmResourceListGetCount(raw); i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR r = WdfCmResourceListGetDescriptor(raw, i);
        PCM_PARTIAL_RESOURCE_DESCRIPTOR t = WdfCmResourceListGetDescriptor(translated, i);
        if (!r || !t || r->Type != CmResourceTypeMemory || t->Type != CmResourceTypeMemory)
            continue;
        ULONG64 start = r->u.Memory.Start.QuadPart;
        if (address < start || r->u.Memory.Length < length || t->u.Memory.Length < length)
            continue;
        ULONG64 offset = address - start;
        if (offset > r->u.Memory.Length - length || offset > t->u.Memory.Length - length)
            continue;
        physical->QuadPart = t->u.Memory.Start.QuadPart + offset;
        return TRUE;
    }
    return FALSE;
}

static volatile ULONG *map_bank(WDFCMRESLIST raw, WDFCMRESLIST translated,
                                ULONG64 address, ULONG64 *physical)
{
    PHYSICAL_ADDRESS target;
    if (!find_range(raw, translated, address, BANK_SIZE, &target))
        return NULL;
    // The SiliconNT selfboot guest has identity-mapped MTP MMIO.
    if (!physical && (ULONG64)target.QuadPart != address)
        return NULL;

    volatile ULONG *mapped = MmMapIoSpaceEx(target, BANK_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (mapped && physical)
        *physical = target.QuadPart;
    return mapped;
}

static void record_value(WDFKEY key, const WCHAR *label, ULONG value)
{
    if (!key)
        return;
    UNICODE_STRING name;
    RtlInitUnicodeString(&name, label);
    WdfRegistryAssignULong(key, &name, value);
}

static ULONG read_reg(volatile ULONG *bank, ULONG offset)
{
    return READ_REGISTER_ULONG(bank + offset / sizeof(ULONG));
}

static void write_reg(volatile ULONG *bank, ULONG offset, ULONG value)
{
    WRITE_REGISTER_ULONG(bank + offset / sizeof(ULONG), value);
}

static void record_register(WDFKEY key, const WCHAR *label, volatile ULONG *bank, ULONG offset)
{
    record_value(key, label, read_reg(bank, offset));
}

static void record_address(WDFKEY key, const WCHAR *label, ULONG64 address)
{
    if (!key)
        return;
    UNICODE_STRING name;
    RtlInitUnicodeString(&name, label);
    WdfRegistryAssignValue(key, &name, REG_QWORD, sizeof(address), &address);
}

static void record_dapf_conflicts(WDFKEY key, const struct j813_dapf_result *result)
{
    if (!key)
        return;
    record_value(key, L"DapfConflicts", result->conflicts);
    for (ULONG i = 0; i < result->rules; ++i) {
        if (!(result->conflicts & (1u << i)))
            continue;
        const struct dapf_slice *slot = &result->original[i];
        WCHAR label[16], row[80];
        if (!NT_SUCCESS(RtlStringCchPrintfW(label, RTL_NUMBER_OF(label), L"DapfRow%lu", i)))
            continue;
        if (!NT_SUCCESS(RtlStringCchPrintfW(row, RTL_NUMBER_OF(row),
                       L"%08lx %08lx %08lx  %016I64x..%016I64x",
                       slot->control, slot->r4, slot->r20, slot->start, slot->end)))
            continue;
        UNICODE_STRING name, value;
        RtlInitUnicodeString(&name, label);
        RtlInitUnicodeString(&value, row);
        WdfRegistryAssignUnicodeString(key, &name, &value);
    }
}

static void record_hardware(MTP_DEVICE *ctx)
{
    if (!ctx->key)
        return;

    record_address(ctx->key, L"AscPA", ctx->asc_pa);
    record_address(ctx->key, L"FifoPA", ctx->fifo_pa);
    if (ctx->sram_assigned)
        record_address(ctx->key, L"SramPA", SRAM_BASE);
    ULONG control = read_reg(ctx->asc, ASC_CONTROL);
    record_value(ctx->key, L"AscControl", control);
    if (control == MAXULONG)
        return;
    record_register(ctx->key, L"AscStatus", ctx->asc, ASC_STATUS);

    // The mailbox control registers do not consume a queued RTKit packet.
    if (ctx->mailbox) {
        record_register(ctx->key, L"MailboxTx", ctx->mailbox, 0x110);
        record_register(ctx->key, L"MailboxRx", ctx->mailbox, 0x114);
    }
    if (ctx->dart.regs) {
        record_register(ctx->key, L"DartProtect", ctx->dart.regs, 0x200);
        record_register(ctx->key, L"DartStreams", ctx->dart.regs, 0xc00);
        record_register(ctx->key, L"DartParams1", ctx->dart.regs, 0);
        record_register(ctx->key, L"DartParams3", ctx->dart.regs, 8);
    }
    if (ctx->dart.sid) {
        record_register(ctx->key, L"DartTcr0", ctx->dart.sid, 0x0);
        record_register(ctx->key, L"DartTtbr0", ctx->dart.sid, 0x400);
    }
}

static int mailbox_send(void *context, uint64_t word, uint32_t endpoint)
{
    MTP_DEVICE *ctx = context;
    ULONG control = read_reg(ctx->mailbox, 0x110);
    if (control == MAXULONG)
        return -1;
    if (control & (1u << 16))
        return 0;
    WRITE_REGISTER_ULONG64((volatile ULONG64 *)((volatile UCHAR *)ctx->mailbox + 0x800), word);
    WRITE_REGISTER_ULONG64((volatile ULONG64 *)((volatile UCHAR *)ctx->mailbox + 0x808), endpoint);
    return 1;
}

static int mailbox_receive(void *context, uint64_t *word, uint32_t *endpoint)
{
    MTP_DEVICE *ctx = context;
    ULONG control = read_reg(ctx->mailbox, 0x114);
    if (control == MAXULONG)
        return -1;
    if (control & (1u << 17))
        return 0;
    *word = READ_REGISTER_ULONG64((volatile ULONG64 *)((volatile UCHAR *)ctx->mailbox + 0x830));
    *endpoint = (uint32_t)READ_REGISTER_ULONG64(
        (volatile ULONG64 *)((volatile UCHAR *)ctx->mailbox + 0x838));
    return *endpoint < 256 ? 1 : -1;
}

static void mailbox_wait(void *context, unsigned microseconds)
{
    UNREFERENCED_PARAMETER(context);
    LARGE_INTEGER wait;
    wait.QuadPart = -(LONGLONG)microseconds * 10;
    KeDelayExecutionThread(KernelMode, FALSE, &wait);
}

static uint64_t mailbox_now(void *context)
{
    UNREFERENCED_PARAMETER(context);
    ULONG64 counter;
    return KeQueryInterruptTimePrecise(&counter) / 10;
}

static int mailbox_buffer(void *context, uint32_t endpoint, uint64_t requested,
                          size_t size, uint64_t *iova)
{
    MTP_DEVICE *ctx = context;
    UNREFERENCED_PARAMETER(endpoint);
    if (!requested)
        return j813_dart_alloc(&ctx->dart, size, iova) != NULL;
    // A buffer in the ASC's own SRAM is already visible to its firmware.
    if (!ctx->sram_assigned || size > SRAM_SIZE ||
        requested < SRAM_BASE || requested - SRAM_BASE > SRAM_SIZE - size)
        return 0;
    *iova = requested;
    return 1;
}

static const struct j813_rtkit_ops rtkit_ops = {
    .send = mailbox_send,
    .recv = mailbox_receive,
    .wait = mailbox_wait,
    .dma = mailbox_buffer,
    .now_us = mailbox_now
};

static int64_t afe_call(uint32_t operation)
{
    register uint64_t result __asm__("x0") = J813_AFE_FN;
    register uint64_t argument __asm__("x1") = operation;
    __asm__ volatile("hvc #0" : "+r"(result), "+r"(argument) :
                     : "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9",
                       "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
    return (int64_t)result;
}

static bool touch_reset(void *context, bool asserted)
{
    MTP_DEVICE *ctx = context;
    int64_t result = afe_call(asserted ? 1 : 2);
    record_value(ctx->key, L"TouchReset", (ULONG)result);
    if (!result && ctx->afe_gpio_readback) {
        int64_t level = afe_call(3);
        record_value(ctx->key, asserted ? L"TouchGpioLow" : L"TouchGpioHigh", (ULONG)level);
    }
    return result == 0;
}

static NTSTATUS read_touch_firmware(UCHAR **image, SIZE_T *length)
{
#ifdef TRIFORGE_J616C
    // The model-checked preboot stage supplies locally extracted firmware.
    uint64_t size = (uint64_t)afe_call(5);
    if (!size || size > TRACKPAD_FIRMWARE_LIMIT)
        return STATUS_OBJECT_NAME_NOT_FOUND;
    *length = (SIZE_T)size;
    *image = ExAllocatePool2(POOL_FLAG_NON_PAGED, *length, TRACKPAD_TAG);
    if (!*image)
        return STATUS_INSUFFICIENT_RESOURCES;
    for (SIZE_T offset = 0; offset < *length; offset += 8) {
        uint64_t word = (uint64_t)afe_call((uint32_t)(0x1000 + offset));
        SIZE_T remaining = *length - offset;
        RtlCopyMemory(*image + offset, &word, remaining < 8 ? remaining : 8);
    }
    return STATUS_SUCCESS;
#else
    DECLARE_CONST_UNICODE_STRING(path, L"\\SystemRoot\\System32\\J813Mtp\\tpmtfw-j813.bin");
    OBJECT_ATTRIBUTES attrs;
    IO_STATUS_BLOCK io;
    HANDLE file;
    InitializeObjectAttributes(&attrs, (PUNICODE_STRING)&path,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS status = ZwOpenFile(&file, FILE_GENERIC_READ, &attrs, &io,
                                 FILE_SHARE_READ, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE);
    if (!NT_SUCCESS(status))
        return status;

    FILE_STANDARD_INFORMATION info;
    status = ZwQueryInformationFile(file, &io, &info, sizeof(info), FileStandardInformation);
    if (NT_SUCCESS(status)) {
        if (info.EndOfFile.QuadPart <= 0 || info.EndOfFile.QuadPart > TRACKPAD_FIRMWARE_LIMIT) {
            status = STATUS_INVALID_IMAGE_FORMAT;
        } else {
            *length = (SIZE_T)info.EndOfFile.QuadPart;
            *image = ExAllocatePool2(POOL_FLAG_NON_PAGED, *length, TRACKPAD_TAG);
            status = *image ? ZwReadFile(file, NULL, NULL, NULL, &io, *image,
                                         (ULONG)*length, NULL, NULL) : STATUS_INSUFFICIENT_RESOURCES;
            if (NT_SUCCESS(status) && io.Information != *length)
                status = STATUS_END_OF_FILE;
        }
    }
    ZwClose(file);
    return status;
#endif
}

static bool touch_prepare(void *context, uint8_t interface_id, uint64_t *iova, uint32_t *length)
{
    MTP_DEVICE *ctx = context;
    UCHAR *image = NULL;
    SIZE_T image_size = 0;
    NTSTATUS status = read_touch_firmware(&image, &image_size);
    if (NT_SUCCESS(status)) {
        struct j813_hidf firmware;
        if (!j813_hidf_parse(image, image_size, &firmware)) {
            status = STATUS_INVALID_IMAGE_FORMAT;
        } else {
            UCHAR *dest = j813_dart_alloc(&ctx->dart, firmware.length, iova);
            if (!dest)
                status = STATUS_INSUFFICIENT_RESOURCES;
            else if (!j813_hidf_copy(&firmware, interface_id, dest, firmware.length))
                status = STATUS_INVALID_PARAMETER;
            else {
                *length = firmware.length;
                KeMemoryBarrier();
            }
        }
    }
    if (image)
        ExFreePoolWithTag(image, TRACKPAD_TAG);
    record_value(ctx->key, L"TouchFirmware", (ULONG)status);
    return NT_SUCCESS(status);
}

static void record_dart_faults(MTP_DEVICE *ctx)
{
    if (ctx->dart.regs)
        record_register(ctx->key, L"DartFault", ctx->dart.regs, 0x100);
    if (!ctx->dart_fault_regs)
        return;
    ULONG pending = read_reg(ctx->dart_fault_regs, 0);
    record_value(ctx->key, L"DartPending", pending);
    record_register(ctx->key, L"DartFaultV24", ctx->dart_fault_regs, 0x204);
    if (!ctx->dart_sid0_fault || pending == MAXULONG)
        return;
    ULONG status = 0;
    ULONG64 address = 0;
    if (pending & 1) {
        status = read_reg(ctx->dart_sid0_fault, 0);
        address = read_reg(ctx->dart_sid0_fault, 8);
        address |= (ULONG64)read_reg(ctx->dart_sid0_fault, 12) << 32;
    }
    record_value(ctx->key, L"DartFaultSid0", status);
    record_address(ctx->key, L"DartFaultDva", address);
}

static void record_touch(MTP_DEVICE *ctx)
{
    const struct j813_touch_init *touch = &ctx->input.touch;
    ULONG status = (touch->phase << 8) | touch->error;
    if (status == ctx->touch_status)
        return;
    ctx->touch_status = status;
    record_value(ctx->key, L"TouchPhase", touch->phase);
#ifdef TRIFORGE_J616C
    record_value(ctx->key, L"TouchPowerMethod", touch->pm1_retried ? 1 : 2);
#endif
    record_value(ctx->key, L"TouchError", touch->error);
    record_value(ctx->key, L"TouchDeviceError", touch->device_error);
    if (touch->phase == J813_TOUCH_FAILED || touch->phase == J813_TOUCH_READY) {
        record_dart_faults(ctx);
        record_address(ctx->key, L"TouchDmaAddress", touch->firmware_dva);
    }
}

static void record_input(MTP_DEVICE *ctx)
{
    const struct j813_vhf *input = &ctx->input;
    const ULONG observed[] = {
        (ULONG)input->interfaces.keyboard << 8 | input->interfaces.trackpad,
        (input->ready_interfaces << 16) | input->interfaces.enabled,
        input->wire_inputs,
        input->keyboard_wire_length,
        input->gpio_request,
        (ULONG)input->interfaces.stm << 24 | (ULONG)input->interfaces.stm_phase << 16 |
            input->interfaces.stm_errors,
        input->touch_wire,
    };
    static const WCHAR *const labels[] = {
        L"HidInterfaces", L"HidReadyEnabled", L"HidWireInputs", L"HidKeyWireLength",
        L"TouchGpioRequest", L"HidStm", L"TouchWire"
    };
    _Static_assert(RTL_NUMBER_OF(observed) == RTL_NUMBER_OF(labels), "Missing input diagnostic label");
    _Static_assert(sizeof(observed) == sizeof(ctx->input_observed), "Wrong input diagnostic state size");
    for (SIZE_T i = 0; i < RTL_NUMBER_OF(observed); ++i) {
        if (observed[i] == ctx->input_observed[i])
            continue;
        ctx->input_observed[i] = observed[i];
        record_value(ctx->key, labels[i], observed[i]);
    }
}

static void record_rtkit(MTP_DEVICE *ctx)
{
    record_value(ctx->key, L"RtPhase", ctx->rtkit.phase);
    record_value(ctx->key, L"RtError", (ULONG)ctx->rtkit.error);
    record_value(ctx->key, L"RtVersion", ctx->rtkit.version);
    record_value(ctx->key, L"RtEndpoint", ctx->rtkit.last_endpoint);
    record_address(ctx->key, L"RtWord", ctx->rtkit.last_word);
    record_address(ctx->key, L"RtBuffer", ctx->rtkit.requested_iova);
    record_value(ctx->key, L"RtBufferSize", (ULONG)ctx->rtkit.requested_size);
    record_register(ctx->key, L"AscAtResult", ctx->asc, ASC_CONTROL);
    record_register(ctx->key, L"AscStateAtResult", ctx->asc, ASC_STATUS);
    record_register(ctx->key, L"MailTxAtResult", ctx->mailbox, 0x110);
    record_register(ctx->key, L"MailRxAtResult", ctx->mailbox, 0x114);
    record_dart_faults(ctx);
}

static void stop_cold_start(MTP_DEVICE *ctx)
{
    if (ctx->started_asc && ctx->asc) {
        ULONG control = read_reg(ctx->asc, ASC_CONTROL);
        if (control != MAXULONG) {
            write_reg(ctx->asc, ASC_CONTROL, control & ~ASC_RUN);
            ctx->started_asc = (read_reg(ctx->asc, ASC_CONTROL) & ASC_RUN) != 0;
        }
    }
    // Free the buffers only after DART confirms the stream is off and the
    // translation root is detached, even if the coprocessor cannot be stopped.
    BOOLEAN detached = j813_dart_stop(&ctx->dart);
    if (!detached || ctx->started_asc) {
        record_value(ctx->key, L"ColdCleanup", !detached ? 1 : 2);
        return;
    }
    if (!ctx->dapf_state.changed)
        return;
    // RUN can clear before STOPPED and IDLE arrive. Leave the policy intact
    // if either the ASC or a DART stream is still active.
    BOOLEAN idle = FALSE;
    if (ctx->asc) {
        for (unsigned retry = 0; retry < 100; ++retry) {
            ULONG control = read_reg(ctx->asc, ASC_CONTROL);
            ULONG state = read_reg(ctx->asc, ASC_STATUS);
            if (control || state == MAXULONG)
                break;
            if ((state & ASC_STOPPED_IDLE) == ASC_STOPPED_IDLE) {
                idle = TRUE;
                break;
            }
            KeStallExecutionProcessor(10);
        }
    }
    if (!idle || !NT_SUCCESS(j813_dart_check_idle(&ctx->dart, NULL))) {
        record_value(ctx->key, L"ColdCleanup", 3);
        return;
    }
    BOOLEAN restored = j813_mtp_restore_dapf(ctx->dart.regs, ctx->dapf, &ctx->dapf_state);
    record_value(ctx->key, L"ColdCleanup", restored ? 0 : 4);
}

static NTSTATUS start_cold(MTP_DEVICE *ctx, ULONG control)
{
    ULONG rx = ctx->mailbox ? read_reg(ctx->mailbox, 0x114) : MAXULONG;
    ULONG state = read_reg(ctx->asc, ASC_STATUS);
    if (control || !ctx->mailbox || !ctx->sram_assigned ||
        ctx->asc_pa != ASC_BASE || ctx->fifo_pa != FIFO_BASE ||
        rx == MAXULONG || !(rx & (1u << 17)) ||
        state == MAXULONG || (state & ASC_STOPPED_IDLE) != ASC_STOPPED_IDLE) {
        record_stage(ctx, 3);
        return STATUS_DEVICE_NOT_READY;
    }
    if (InterlockedCompareExchange(&cold_start_claimed, 1, 0))
        return STATUS_DEVICE_NOT_READY;

    // Every stream must be idle before changing the MTP address filter.
    NTSTATUS status = j813_dart_check_idle(&ctx->dart, NULL);
    if (!NT_SUCCESS(status)) {
        record_value(ctx->key, L"DartSetup", (ULONG)status);
        record_stage(ctx, 14);
        return status;
    }

    struct j813_dapf_result *dapf = &ctx->dapf_state;
    status = j813_mtp_prepare_dapf(ctx->dart.regs, ctx->dapf, dapf);
    record_value(ctx->key, L"DapfSetup", (ULONG)status);
    if (dapf->phase != J813_DAPF_FIRMWARE) {
        record_value(ctx->key, L"DapfCapacity", dapf->capacity);
        record_value(ctx->key, L"DapfStreams", dapf->streams);
        record_value(ctx->key, L"DapfRules", dapf->rules);
    }
    if (!NT_SUCCESS(status)) {
        record_value(ctx->key, L"DapfPhase", dapf->phase);
        if (dapf->phase == J813_DAPF_CONFLICT)
            record_dapf_conflicts(ctx->key, dapf);
        if (dapf->phase != J813_DAPF_FIRMWARE) {
            record_value(ctx->key, L"DapfLock", dapf->lock);
            if (dapf->slot != MAXULONG) {
                record_value(ctx->key, L"DapfSlot", dapf->slot);
                record_value(ctx->key, L"DapfControl", dapf->control);
                record_value(ctx->key, L"DapfR4", dapf->r4);
                record_value(ctx->key, L"DapfR20", dapf->r20);
                record_address(ctx->key, L"DapfStart", dapf->start);
                record_address(ctx->key, L"DapfEnd", dapf->end);
            }
        }
        record_stage(ctx, 18);
        if (dapf->changed)
            stop_cold_start(ctx);
        return status;
    }

    status = j813_dart_start(&ctx->dart);
    record_value(ctx->key, L"DartSetup", (ULONG)status);
    if (!NT_SUCCESS(status)) {
        record_stage(ctx, 14);
        stop_cold_start(ctx);
        return status;
    }

    ctx->started_asc = TRUE;
    write_reg(ctx->asc, ASC_CONTROL, ASC_RUN);
    control = read_reg(ctx->asc, ASC_CONTROL);
    if (control == MAXULONG || !(control & ASC_RUN)) {
        record_stage(ctx, 15);
        stop_cold_start(ctx);
        return STATUS_DEVICE_NOT_READY;
    }

    int result = j813_rtkit_boot(&ctx->rtkit, &rtkit_ops, ctx);
    record_rtkit(ctx);
    if (result) {
        record_stage(ctx, 16);
        stop_cold_start(ctx);
        return STATUS_DEVICE_NOT_READY;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS MtpPrepare(WDFDEVICE dev, WDFCMRESLIST raw, WDFCMRESLIST translated)
{
    MTP_DEVICE *ctx = MtpDevice(dev);
    // A missing diagnostics key must not prevent input from starting.
    (void)WdfDeviceOpenRegistryKey(dev, PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE,
                                   WDF_NO_OBJECT_ATTRIBUTES, &ctx->key);
    if (WdfCmResourceListGetCount(raw) != WdfCmResourceListGetCount(translated))
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    ctx->asc = map_bank(raw, translated, ASC_BASE, &ctx->asc_pa);
    ctx->fifo = map_bank(raw, translated, FIFO_BASE, &ctx->fifo_pa);
    if (!ctx->asc || !ctx->fifo) {
        record_stage(ctx, 1);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    ctx->mailbox = map_bank(raw, translated, MAILBOX_BASE, NULL);
    ctx->dart.regs = map_bank(raw, translated, DART_BASE, NULL);
    ctx->dart.sid = map_bank(raw, translated, DART_BASE + BANK_SIZE, NULL);
    ctx->dapf = map_bank(raw, translated, DAPF_BASE, NULL);
    if (ctx->dart.regs && (read_reg(ctx->dart.regs, 8) & 0xffff) >= 0x0204) {
        ctx->dart_fault_regs = map_bank(raw, translated, DART_BASE + 0x4000, NULL);
        ctx->dart_sid0_fault = map_bank(raw, translated, DART_BASE + 0x8000, NULL);
    }
    PHYSICAL_ADDRESS sram;
    ctx->sram_assigned = find_range(raw, translated, SRAM_BASE, SRAM_SIZE, &sram) &&
                         sram.QuadPart == SRAM_BASE;
    if (!InterlockedCompareExchange(&cold_start_claimed, 0, 0)) {
        record_hardware(ctx);
        record_stage(ctx, 2);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS MtpRelease(WDFDEVICE dev, WDFCMRESLIST translated)
{
    UNREFERENCED_PARAMETER(translated);
    MTP_DEVICE *ctx = MtpDevice(dev);
    stop_cold_start(ctx);
    if (ctx->asc) MmUnmapIoSpace((PVOID)ctx->asc, BANK_SIZE);
    if (ctx->fifo) MmUnmapIoSpace((PVOID)ctx->fifo, BANK_SIZE);
    if (ctx->mailbox) MmUnmapIoSpace((PVOID)ctx->mailbox, BANK_SIZE);
    if (ctx->dart.regs) MmUnmapIoSpace((PVOID)ctx->dart.regs, BANK_SIZE);
    if (ctx->dart.sid) MmUnmapIoSpace((PVOID)ctx->dart.sid, BANK_SIZE);
    if (ctx->dapf) MmUnmapIoSpace((PVOID)ctx->dapf, BANK_SIZE);
    if (ctx->dart_fault_regs) MmUnmapIoSpace((PVOID)ctx->dart_fault_regs, BANK_SIZE);
    if (ctx->dart_sid0_fault) MmUnmapIoSpace((PVOID)ctx->dart_sid0_fault, BANK_SIZE);
    ctx->asc = ctx->fifo = ctx->mailbox = ctx->dart.regs = ctx->dart.sid = NULL;
    ctx->dapf = ctx->dart_fault_regs = ctx->dart_sid0_fault = NULL;
    if (ctx->key) WdfRegistryClose(ctx->key);
    ctx->key = NULL;
    return STATUS_SUCCESS;
}

static NTSTATUS MtpPowerOn(WDFDEVICE dev, WDF_POWER_DEVICE_STATE previous)
{
    UNREFERENCED_PARAMETER(previous);
    MTP_DEVICE *ctx = MtpDevice(dev);
    ULONG control = read_reg(ctx->asc, ASC_CONTROL);
    if (control == MAXULONG) {
        record_stage(ctx, 13);
        return STATUS_DEVICE_NOT_READY;
    }
    if (InterlockedCompareExchange(&cold_start_claimed, 0, 0))
        return STATUS_DEVICE_NOT_READY;
    // Query only on the J813 boot path. The previous SiliconNT boot object
    // answers unknown HVC #0 services with -1.
    int64_t backend = -1;
    if (ctx->asc_pa == ASC_BASE && ctx->fifo_pa == FIFO_BASE && ctx->sram_assigned) {
        backend = afe_call(0);
        record_value(ctx->key, L"TouchBackend", (ULONG)backend);
        if (backend == J813_AFE_VERSION) {
            ctx->afe_gpio_readback = afe_call(4) == 1;
            record_value(ctx->key, L"TouchGpioOutput", ctx->afe_gpio_readback);
        }
    }
    if (!(control & ASC_RUN)) {
        NTSTATUS status = start_cold(ctx, control);
        if (!NT_SUCCESS(status))
            return status;
    }
    ctx->input.device = WdfDeviceWdmGetDeviceObject(dev);
    if (ctx->started_asc)
        j813_hid_begin_startup(&ctx->input.interfaces, KeQueryInterruptTime() / 10000);
    if (ctx->started_asc && backend == J813_AFE_VERSION) {
        ctx->input.touch_context = ctx;
        ctx->input.touch_prepare = touch_prepare;
        ctx->input.touch_set_reset = touch_reset;
    }
    RtlFillMemory(ctx->input_observed, sizeof(ctx->input_observed), 0xff);
    InterlockedExchange(&ctx->stopping, 0);
    record_stage(ctx, 4);
    WdfTimerStart(ctx->poll, WDF_REL_TIMEOUT_IN_MS(1));
    return STATUS_SUCCESS;
}

static NTSTATUS MtpPowerOff(WDFDEVICE dev, WDF_POWER_DEVICE_STATE next)
{
    UNREFERENCED_PARAMETER(next);
    MTP_DEVICE *ctx = MtpDevice(dev);
    InterlockedExchange(&ctx->stopping, 1);
    WdfTimerStop(ctx->poll, TRUE);
    // A running callback may have rearmed this one-shot just before exiting.
    WdfTimerStop(ctx->poll, TRUE);
    j813_vhf_stop(&ctx->input);
    stop_cold_start(ctx);
    return STATUS_SUCCESS;
}

static void MtpPoll(WDFTIMER timer)
{
    WDFDEVICE dev = (WDFDEVICE)WdfTimerGetParentObject(timer);
    MTP_DEVICE *ctx = MtpDevice(dev);
    if (InterlockedCompareExchange(&ctx->stopping, 0, 0))
        return;
    if (ctx->started_asc && j813_rtkit_poll(&ctx->rtkit, &rtkit_ops, ctx, 32)) {
        record_rtkit(ctx);
        record_stage(ctx, 17);
        j813_vhf_stop(&ctx->input);
        stop_cold_start(ctx);
        return;
    }
    NTSTATUS status = j813_vhf_drain(&ctx->input, ctx->fifo);
    record_touch(ctx);
    record_input(ctx);
    if (!NT_SUCCESS(status)) {
        record_value(ctx->key, L"HidStatus", (ULONG)status);
        record_stage(ctx, 7);
        j813_vhf_stop(&ctx->input);
        stop_cold_start(ctx);
        return;
    }
    if (ctx->input.handle) {
        ULONG seen = (ctx->input.interfaces.saw_key ? 1 : 0) |
                     (ctx->input.interfaces.saw_pointer ? 2 : 0);
        record_stage(ctx, 8 + seen);
    }
    else if (ctx->input.interfaces.rejected) record_stage(ctx, 12);
    else if (ctx->input.interfaces.keyboard || ctx->input.interfaces.trackpad) record_stage(ctx, 5);
    if (!InterlockedCompareExchange(&ctx->stopping, 0, 0))
        WdfTimerStart(timer, WDF_REL_TIMEOUT_IN_MS(8));
}

static NTSTATUS MtpAdd(WDFDRIVER driver, PWDFDEVICE_INIT init)
{
    UNREFERENCED_PARAMETER(driver);
    WDF_PNPPOWER_EVENT_CALLBACKS power;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&power);
    power.EvtDevicePrepareHardware = MtpPrepare;
    power.EvtDeviceReleaseHardware = MtpRelease;
    power.EvtDeviceD0Entry = MtpPowerOn;
    power.EvtDeviceD0Exit = MtpPowerOff;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &power);
    WDF_OBJECT_ATTRIBUTES attr;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, MTP_DEVICE);
    attr.ExecutionLevel = WdfExecutionLevelPassive;
    WDFDEVICE dev;
    NTSTATUS status = WdfDeviceCreate(&init, &attr, &dev);
    if (!NT_SUCCESS(status)) return status;
    MTP_DEVICE *ctx = MtpDevice(dev);
    WDF_TIMER_CONFIG cfg;
    WDF_TIMER_CONFIG_INIT(&cfg, MtpPoll);
    cfg.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    attr.ParentObject = dev;
    attr.ExecutionLevel = WdfExecutionLevelPassive;
    return WdfTimerCreate(&cfg, &attr, &ctx->poll);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING path)
{
    UNICODE_STRING result_name;
    RtlInitUnicodeString(&result_name, L"FrameworkCreateStatus");
    OBJECT_ATTRIBUTES attrs;
    HANDLE key = NULL;
    InitializeObjectAttributes(&attrs, path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS opened = ZwOpenKey(&key, KEY_SET_VALUE, &attrs);
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, MtpAdd);
    NTSTATUS status = WdfDriverCreate(driver, path, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
    if (NT_SUCCESS(opened)) {
        ZwSetValueKey(key, &result_name, 0, REG_DWORD, &status, sizeof(status));
        ZwClose(key);
    }
    return status;
}
