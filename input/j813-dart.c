// SPDX-License-Identifier: MIT
#include "j813-dart.h"

enum {
    dart_params1 = 0x0,
    dart_params3 = 0x8,
    dart_params4 = 0xc,
    dart_tlb = 0x80,
    dart_error = 0x100,
    dart_protect = 0x200,
    dart_enable = 0xc00,
    dart_disable = 0xc20,
    dart_tcr0 = 0,
    dart_ttbr0 = 0x400,
    dart_page = 0x4000,
    dma_base = 0x02000000,
    dma_size = 0x200000
};

static ULONG reg(volatile ULONG *base, unsigned offset)
{
    return READ_REGISTER_ULONG(base + offset / sizeof(ULONG));
}

static void set(volatile ULONG *base, unsigned offset, ULONG value)
{
    WRITE_REGISTER_ULONG(base + offset / sizeof(ULONG), value);
}

static BOOLEAN tlb_ready(struct j813_dart *dart)
{
    // Two milliseconds, with a finite bound even before normal timer ticks.
    for (unsigned count = 0; count < 200; ++count) {
        if (!(reg(dart->regs, dart_tlb) & 0x80000000u))
            return TRUE;
        KeStallExecutionProcessor(10);
    }
    return FALSE;
}

static BOOLEAN invalidate(struct j813_dart *dart)
{
    ULONG rev = reg(dart->regs, dart_params3) & 0xffff;
    if (!tlb_ready(dart))
        return FALSE;
    KeMemoryBarrier();
    set(dart->regs, dart_tlb, rev >= 0x0202 ? 0x8100 : 0x100);
    if (!tlb_ready(dart))
        return FALSE;
    return TRUE;
}

static ULONG64 address_pte(ULONG64 physical)
{
    // T8110 DART2 stores PA[41:14] in the table entry's bits [37:10].
    return ((physical >> 4) & 0x3ffffffc00ULL) | 1;
}

NTSTATUS j813_dart_check_idle(const struct j813_dart *dart, ULONG *pa_bits)
{
    if (!dart->regs || !dart->sid || dart->allocation)
        return STATUS_INVALID_DEVICE_STATE;

    ULONG protect = reg(dart->regs, dart_protect);
    ULONG tcr = reg(dart->sid, dart_tcr0);
    ULONG current_ttbr = reg(dart->sid, dart_ttbr0);
    if ((protect & 1) || tcr != 1 || current_ttbr ||
        (reg(dart->regs, dart_error) & 0x80000000u))
        return STATUS_DEVICE_BUSY;

    ULONG page_shift = (reg(dart->regs, dart_params1) >> 24) & 15;
    ULONG params3 = reg(dart->regs, dart_params3);
    ULONG output_bits = (params3 >> 24) & 63;
    ULONG input_bits = (params3 >> 16) & 63;
    ULONG stream_count = reg(dart->regs, dart_params4) & 0x1ff;
    if (page_shift != 14 || output_bits < 32 || output_bits > 42 ||
        input_bits < 26 || input_bits > 48 || !stream_count || stream_count > 256)
        return STATUS_NOT_SUPPORTED;
    for (ULONG bank = 0; bank < (stream_count + 31) / 32; ++bank)
        if (reg(dart->regs, dart_enable + 4 * bank))
            return STATUS_DEVICE_BUSY;
    if (pa_bits)
        *pa_bits = output_bits;
    return STATUS_SUCCESS;
}

NTSTATUS j813_dart_start(struct j813_dart *dart)
{
    ULONG output_bits;
    NTSTATUS status = j813_dart_check_idle(dart, &output_bits);
    if (!NT_SUCCESS(status))
        return status;

    // A Windows 4K page alignment does not suffice for DART. Over-allocate and
    // align the first 16K table within one contiguous, noncached allocation.
    PHYSICAL_ADDRESS low = {0}, high = {0}, boundary = {0};
    high.QuadPart = (1ULL << output_bits) - 1;
    dart->allocation = MmAllocateContiguousMemorySpecifyCache(dma_size + 3 * dart_page,
                                                              low, high, boundary, MmNonCached);
    if (!dart->allocation)
        return STATUS_INSUFFICIENT_RESOURCES;
    ULONG64 pa = MmGetPhysicalAddress(dart->allocation).QuadPart;
    SIZE_T skip = (0ULL - pa) & (dart_page - 1);
    UCHAR *pages = (UCHAR *)dart->allocation + skip;
    ULONG64 root_pa = pa + skip;
    RtlZeroMemory(pages, 2 * dart_page + dma_size);
    ULONG64 *root = (ULONG64 *)pages;
    dart->leaf = (ULONG64 *)(pages + dart_page);
    dart->data = pages + 2 * dart_page;
    dart->data_pa = root_pa + 2 * dart_page;
    root[dma_base >> 25] = address_pte(root_pa + dart_page);
    dart->ttbr = (ULONG)((root_pa >> 14) << 2) | 1;
    KeMemoryBarrier();
    set(dart->sid, dart_ttbr0, dart->ttbr);
    dart->published = TRUE;
    if (reg(dart->sid, dart_ttbr0) != dart->ttbr || !invalidate(dart))
        return STATUS_IO_DEVICE_ERROR;
    set(dart->regs, dart_enable, 1);
    dart->enabled = TRUE;
    if (reg(dart->regs, dart_enable) != 1)
        return STATUS_IO_DEVICE_ERROR;
    return STATUS_SUCCESS;
}

BOOLEAN j813_dart_stop(struct j813_dart *dart)
{
    if (!dart->allocation)
        return TRUE;
    if (!dart->regs || !dart->sid)
        return FALSE;
    if (dart->published) {
        if (dart->enabled) {
            set(dart->regs, dart_disable, 1);
            if (reg(dart->regs, dart_enable) & 1)
                return FALSE;
            dart->enabled = FALSE;
        }
        ULONG current = reg(dart->sid, dart_ttbr0);
        if (current && current != dart->ttbr)
            return FALSE;
        set(dart->sid, dart_ttbr0, 0);
        if (reg(dart->sid, dart_ttbr0) || !invalidate(dart))
            return FALSE;
        dart->published = FALSE;
    }
    MmFreeContiguousMemory(dart->allocation);
    dart->allocation = NULL;
    dart->leaf = NULL;
    dart->data = NULL;
    dart->used = 0;
    return TRUE;
}

void *j813_dart_alloc(struct j813_dart *dart, SIZE_T size, ULONG64 *iova)
{
    if (!dart->enabled || !size || size > dma_size - dart->used)
        return NULL;
    SIZE_T count = (size + dart_page - 1) & ~(SIZE_T)(dart_page - 1);
    for (SIZE_T offset = dart->used; offset < dart->used + count; offset += dart_page) {
        // The leaf covers the whole dedicated DMA window and no other memory.
        dart->leaf[offset / dart_page] =
            address_pte(dart->data_pa + offset) | (0xfffULL << 40);
    }
    if (!invalidate(dart)) {
        for (SIZE_T offset = dart->used; offset < dart->used + count; offset += dart_page)
            dart->leaf[offset / dart_page] = 0;
        KeMemoryBarrier();
        return NULL;
    }
    *iova = dma_base + dart->used;
    void *buffer = dart->data + dart->used;
    dart->used += count;
    return buffer;
}
