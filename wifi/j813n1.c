#include <ntddk.h>
#include <wdf.h>
#include "n1-pci.h"
#include "n1-runtime.h"
#include "n1-upload-report.h"
#include "wlan/n1-bss.h"
#include "wlan/n1-wdi.h"

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD N1Add;
EVT_WDF_DEVICE_PREPARE_HARDWARE N1Prepare;
EVT_WDF_DEVICE_RELEASE_HARDWARE N1Release;
EVT_WDF_DEVICE_D0_ENTRY N1D0Entry;
EVT_WDF_DEVICE_D0_EXIT N1D0Exit;
EVT_WDF_TIMER N1PollScan;

typedef struct {
    PULONG Registers;
    WDFTIMER Timer;
    LONG Enabled;
    ULONGLONG Deadline;
    BOOLEAN Started;
    BOOLEAN Cancelling;
} N1_CONTEXT;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(N1_CONTEXT, N1Context)

#define N1_RUNTIME_BYTES (N1_RUNTIME_BSS_END * sizeof(ULONG))

static void save_scan(WDFDEVICE device, NTSTATUS status, ULONG result, PULONG registers)
{
    ULONG report[] = {1, (ULONG)status, result, 0, 0, 0};
    if (registers && result != N1_RUNTIME_PENDING && result != N1_RUNTIME_IDLE) {
        for (ULONG i = 0; i < 3; i++)
            report[3 + i] = READ_REGISTER_ULONG(registers + N1_RUNTIME_REPORTS + i);
    }
    WDFKEY key;
    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(device, PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE,
                                            WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        DECLARE_CONST_UNICODE_STRING(name, L"N1RuntimeScan");
        WdfRegistryAssignValue(key, &name, REG_BINARY, sizeof(report), report);
        WdfRegistryClose(key);
    }
}

static uint32_t bss_read_register(void *context, unsigned word)
{
    return READ_REGISTER_ULONG((PULONG)context + word);
}

static void bss_write_register(void *context, unsigned word, uint32_t value)
{
    WRITE_REGISTER_ULONG((PULONG)context + word, value);
}

static void save_bss(WDFDEVICE device, int read_snapshot)
{
    N1_CONTEXT *context = N1Context(device);
    PULONG registers = context->Registers;
    ULONG report[] = {1, STATUS_NOT_SUPPORTED, 0, 0, 0, 0, 0};
    if (read_snapshot && READ_REGISTER_ULONG(registers + N1_RUNTIME_BSS_CAPS) == N1_RUNTIME_BSS_MAGIC) {
        report[2] = READ_REGISTER_ULONG(registers + N1_RUNTIME_BSS_GENERATION);
        report[3] = READ_REGISTER_ULONG(registers + N1_RUNTIME_BSS_COUNT);
        report[5] = READ_REGISTER_ULONG(registers + N1_RUNTIME_BSS_DROPPED);
        report[1] = STATUS_DEVICE_DATA_ERROR;
        if (report[2] && report[3] <= N1_RUNTIME_BSS_MAX) {
            struct {
                struct n1_bss_entry entry;
                uint8_t indication[N1_WDI_BSS_BUFFER_BYTES];
            } *sample = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*sample), 'sB1N');
            report[1] = STATUS_INSUFFICIENT_RESOURCES;
            if (sample) {
                const struct n1_bss_io io = {registers, bss_read_register, bss_write_register};
                for (ULONG i = 0; i < report[3] && InterlockedCompareExchange(&context->Enabled, 0, 0); i++) {
                    struct n1_bss_entry *entry = &sample->entry;
                    if (!n1_bss_read(&io, report[2], i, entry))
                        continue;
                    report[4]++;
                    struct n1_scan_result bss = {.channel = entry->channel, .rssi_dbm = entry->rssi,
                                                  .frame = entry->frame, .frame_length = entry->length};
                    RtlCopyMemory(bss.bssid, entry->frame + 16, sizeof(bss.bssid));
                    if (n1_wdi_encode_bss(&bss, 0, sample->indication, sizeof(sample->indication)))
                        report[6]++;
                }
                report[1] = report[4] == report[3] && report[6] == report[3] &&
                            READ_REGISTER_ULONG(registers + N1_RUNTIME_BSS_GENERATION) == report[2]
                                ? STATUS_SUCCESS : STATUS_DEVICE_DATA_ERROR;
                ExFreePoolWithTag(sample, 'sB1N');
            }
        }
    }
    WDFKEY key;
    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(device, PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE,
                                            WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        DECLARE_CONST_UNICODE_STRING(name, L"N1RuntimeBss");
        WdfRegistryAssignValue(key, &name, REG_BINARY, sizeof(report), report);
        WdfRegistryClose(key);
    }
}

void N1PollScan(WDFTIMER timer)
{
    WDFDEVICE device = (WDFDEVICE)WdfTimerGetParentObject(timer);
    N1_CONTEXT *context = N1Context(device);
    if (!InterlockedCompareExchange(&context->Enabled, 0, 0))
        return;
    PULONG registers = context->Registers;
    if (READ_REGISTER_ULONG(registers + N1_RUNTIME_SIGNATURE) != N1_RUNTIME_MAGIC) {
        save_scan(device, STATUS_DEVICE_NOT_READY, N1_RUNTIME_IDLE, NULL);
        return;
    }
    if (!context->Started) {
        /* A previous D0 epoch may have been interrupted. Finish its cancel
         * before submitting a new scan. */
        ULONG previous = READ_REGISTER_ULONG(registers + N1_RUNTIME_RESULT);
        if (previous == N1_RUNTIME_PENDING) {
            WRITE_REGISTER_ULONG(registers + N1_RUNTIME_COMMAND, N1_RUNTIME_CANCEL);
            if (KeQueryInterruptTime() >= context->Deadline) {
                save_scan(device, STATUS_IO_TIMEOUT, previous, NULL);
                return;
            }
            if (InterlockedCompareExchange(&context->Enabled, 0, 0))
                WdfTimerStart(timer, WDF_REL_TIMEOUT_IN_MS(20));
            return;
        }
        WRITE_REGISTER_ULONG(registers + N1_RUNTIME_COMMAND, N1_RUNTIME_SCAN);
        context->Started = TRUE;
        context->Deadline = KeQueryInterruptTime() + 350000000ULL;
    }
    ULONG result = READ_REGISTER_ULONG(registers + N1_RUNTIME_RESULT);
    if (result != N1_RUNTIME_PENDING) {
        if (!result && !context->Cancelling)
            save_bss(device, 1);
        save_scan(device, context->Cancelling ? STATUS_IO_TIMEOUT : STATUS_SUCCESS, result, registers);
        return;
    }
    if (KeQueryInterruptTime() >= context->Deadline) {
        if (context->Cancelling) {
            save_scan(device, STATUS_IO_TIMEOUT, result, NULL);
            return;
        }
        WRITE_REGISTER_ULONG(registers + N1_RUNTIME_COMMAND, N1_RUNTIME_CANCEL);
        context->Cancelling = TRUE;
        context->Deadline = KeQueryInterruptTime() + 45000000ULL;
    }
    if (InterlockedCompareExchange(&context->Enabled, 0, 0))
        WdfTimerStart(timer, WDF_REL_TIMEOUT_IN_MS(20));
}

/* GUID_BUS_INTERFACE_STANDARD from Wdmguid.h in the full WDK. */
static const GUID bus_interface_standard = {
    0x496b8280, 0x6f25, 0x11d0, {0xbe, 0xaf, 0x08, 0x00, 0x2b, 0xe2, 0x09, 0x2f}
};

/* One atomic snapshot under the PnP instance's Device Parameters key. */
typedef struct {
    ULONG Version;
    NTSTATUS Status;
    ULONG ConfigBytes;
    ULONG ConfigResult;
    ULONG DeviceId;
    ULONG Revision;
    ULONG MsiOffset;
    ULONG Msi64;
    ULONG MessageInterruptResources;
    ULONG Reserved;
    ULONGLONG Bar0Length;
} N1_REPORT;

static BOOLEAN is_memory(PCM_PARTIAL_RESOURCE_DESCRIPTOR r)
{
    return r && (r->Type == CmResourceTypeMemory || r->Type == CmResourceTypeMemoryLarge);
}

static NTSTATUS qualify_resources(WDFCMRESLIST raw, WDFCMRESLIST translated,
                                  ULONGLONG bar0, N1_REPORT *report, PHYSICAL_ADDRESS *address)
{
    ULONG count = WdfCmResourceListGetCount(raw);
    if (count != WdfCmResourceListGetCount(translated))
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    for (ULONG i = 0; i < count; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR bus = WdfCmResourceListGetDescriptor(raw, i);
        PCM_PARTIAL_RESOURCE_DESCRIPTOR sys = WdfCmResourceListGetDescriptor(translated, i);
        if (!bus || !sys)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        if (sys->Type == CmResourceTypeInterrupt && (sys->Flags & CM_RESOURCE_INTERRUPT_MESSAGE))
            report->MessageInterruptResources++;
        if (is_memory(bus) && is_memory(sys)) {
            ULONGLONG base;
            ULONGLONG length = RtlCmDecodeMemIoResource(bus, &base);
            if (base == bar0) {
                ULONGLONG translated_base;
                if (report->Bar0Length || !length || length != RtlCmDecodeMemIoResource(sys, &translated_base))
                    return STATUS_DEVICE_CONFIGURATION_ERROR;
                report->Bar0Length = length;
                address->QuadPart = translated_base;
            }
        }
    }
    /* ACIPC control stage register is a dword at BAR0+0x8000. */
    return report->Bar0Length >= 0x8004 ? STATUS_SUCCESS : STATUS_DEVICE_CONFIGURATION_ERROR;
}

static NTSTATUS read_control(WDFDEVICE device, WDFCMRESLIST raw, WDFCMRESLIST translated,
                             N1_REPORT *report, struct n1_pci_info *info,
                             PHYSICAL_ADDRESS *address, BOOLEAN *runtime)
{
    BUS_INTERFACE_STANDARD bus = {0};
    NTSTATUS status = WdfFdoQueryForInterface(device, &bus_interface_standard,
        (PINTERFACE)&bus, sizeof(bus), 1, NULL);
    if (!NT_SUCCESS(status))
        return status;
    UCHAR config[256] = {0};
    report->ConfigBytes = bus.GetBusData(bus.Context, PCI_WHICHSPACE_CONFIG, config, 0, sizeof(config));
    bus.InterfaceDereference(bus.Context);
    if (report->ConfigBytes > sizeof(config))
        return STATUS_DEVICE_DATA_ERROR;
    report->ConfigResult = n1_read_config(config, report->ConfigBytes, info);
    report->DeviceId = info->device;
    report->Revision = info->revision;
    report->MsiOffset = info->msi_offset;
    report->Msi64 = info->msi_64;
    if (report->ConfigResult != N1_PCI_OK)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    ULONG marker[3];
    if (report->ConfigBytes >= N1_UPLOAD_CFG_OFFSET + sizeof(marker)) {
        RtlCopyMemory(marker, config + N1_UPLOAD_CFG_OFFSET, sizeof(marker));
        *runtime = info->device == 0x1901 && marker[0] == N1_UPLOAD_CFG_HEADER &&
                   marker[1] == N1_UPLOAD_SIGNATURE && marker[2] == N1_UPLOAD_RUNTIME_READY;
    }
    return qualify_resources(raw, translated, info->bar0, report, address);
}

NTSTATUS N1Prepare(WDFDEVICE device, WDFCMRESLIST raw, WDFCMRESLIST translated)
{
    N1_REPORT report = {.Version = 1, .ConfigResult = MAXULONG};
    struct n1_pci_info info = {0};
    PHYSICAL_ADDRESS address = {0};
    BOOLEAN runtime = FALSE;
    report.Status = read_control(device, raw, translated, &report, &info, &address, &runtime);
    if (runtime && NT_SUCCESS(report.Status) && report.Bar0Length >= N1_RUNTIME_BASE + N1_RUNTIME_BYTES &&
        address.QuadPart > 0 && address.QuadPart <= MAXLONGLONG - (LONGLONG)(N1_RUNTIME_BASE + N1_RUNTIME_BYTES)) {
        address.QuadPart += N1_RUNTIME_BASE;
        N1Context(device)->Registers = MmMapIoSpaceEx(address, N1_RUNTIME_BYTES, PAGE_READWRITE | PAGE_NOCACHE);
    }
    if (report.ConfigResult != N1_PCI_OK) {
        info.stages = (struct n1_boot_stages){0};
        info.routes = (struct n1_port_routes){0};
    }
    WDFKEY key;
    NTSTATUS saved = WdfDeviceOpenRegistryKey(device, PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE,
                                               WDF_NO_OBJECT_ATTRIBUTES, &key);
    if (NT_SUCCESS(saved)) {
        UNICODE_STRING name;
        RtlInitUnicodeString(&name, L"N1PciProbe");
        saved = WdfRegistryAssignValue(key, &name, REG_BINARY, sizeof(report), &report);
        if (NT_SUCCESS(saved)) {
            RtlInitUnicodeString(&name, L"N1BootStages");
            saved = WdfRegistryAssignValue(key, &name, REG_BINARY, sizeof(info.stages), &info.stages);
        }
        if (NT_SUCCESS(saved)) {
            RtlInitUnicodeString(&name, L"N1PortRoutes");
            saved = WdfRegistryAssignValue(key, &name, REG_BINARY, sizeof(info.routes), &info.routes);
        }
        WdfRegistryClose(key);
    }
    return NT_SUCCESS(report.Status) ? saved : report.Status;
}

NTSTATUS N1D0Entry(WDFDEVICE device, WDF_POWER_DEVICE_STATE previous)
{
    UNREFERENCED_PARAMETER(previous);
    N1_CONTEXT *context = N1Context(device);
    save_bss(device, 0);
    if (!context->Registers) {
        save_scan(device, STATUS_DEVICE_NOT_READY, N1_RUNTIME_IDLE, NULL);
        return STATUS_SUCCESS;
    }
    context->Started = FALSE;
    context->Cancelling = FALSE;
    context->Deadline = KeQueryInterruptTime() + 50000000ULL;
    save_scan(device, STATUS_PENDING, N1_RUNTIME_PENDING, NULL);
    InterlockedExchange(&context->Enabled, 1);
    WdfTimerStart(context->Timer, WDF_REL_TIMEOUT_IN_MS(100));
    return STATUS_SUCCESS;
}

NTSTATUS N1D0Exit(WDFDEVICE device, WDF_POWER_DEVICE_STATE target)
{
    UNREFERENCED_PARAMETER(target);
    N1_CONTEXT *context = N1Context(device);
    InterlockedExchange(&context->Enabled, 0);
    WdfTimerStop(context->Timer, TRUE);
    if (context->Registers && READ_REGISTER_ULONG(context->Registers + N1_RUNTIME_SIGNATURE) == N1_RUNTIME_MAGIC)
        WRITE_REGISTER_ULONG(context->Registers + N1_RUNTIME_COMMAND, N1_RUNTIME_CANCEL);
    return STATUS_SUCCESS;
}

NTSTATUS N1Release(WDFDEVICE device, WDFCMRESLIST resources)
{
    UNREFERENCED_PARAMETER(resources);
    N1_CONTEXT *context = N1Context(device);
    if (context->Registers) {
        MmUnmapIoSpace(context->Registers, N1_RUNTIME_BYTES);
        context->Registers = NULL;
    }
    return STATUS_SUCCESS;
}

NTSTATUS N1Add(WDFDRIVER driver, PWDFDEVICE_INIT init)
{
    UNREFERENCED_PARAMETER(driver);
    WDF_PNPPOWER_EVENT_CALLBACKS callbacks;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&callbacks);
    callbacks.EvtDevicePrepareHardware = N1Prepare;
    callbacks.EvtDeviceReleaseHardware = N1Release;
    callbacks.EvtDeviceD0Entry = N1D0Entry;
    callbacks.EvtDeviceD0Exit = N1D0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &callbacks);
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, N1_CONTEXT);
    WDFDEVICE device;
    NTSTATUS result = WdfDeviceCreate(&init, &attributes, &device);
    if (!NT_SUCCESS(result))
        return result;
    WDF_TIMER_CONFIG config;
    WDF_TIMER_CONFIG_INIT(&config, N1PollScan);
    config.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = device;
    attributes.ExecutionLevel = WdfExecutionLevelPassive;
    return WdfTimerCreate(&config, &attributes, &N1Context(device)->Timer);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT object, PUNICODE_STRING path)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, N1Add);
    return WdfDriverCreate(object, path, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
