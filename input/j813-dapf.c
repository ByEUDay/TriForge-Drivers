// SPDX-License-Identifier: MIT
#include "j813-dapf.h"
#include <aux_klib.h>

enum {
    DART_PARAMS_4 = 0x004,
    DART_PARAMS_C = 0x00c,
    DART_STREAMS_ENABLED = 0xc00,
    DAPF_LOCK = 0x208,
    DAPF_LOCKED = 4,
    DAPF_STRIDE = 0x40,
    DAPF_WORDS = 13,
    DAPF_SLICES = J813_MTP_DAPF_RULES,
    DAPF_MAX_SLICES = 64,
    DAPF_ACCESS = 0x30,
    DAPF_ATTRIBUTES = 0x300,
    ACPI_HEADER_SIZE = 36,
    DSDT_LIMIT = 1024 * 1024,
};
#define DSD_TAG 'd813'

struct dapf_range { ULONG64 start, end; };

// J813 dart-mtp reg[1], TP 26.x. Accept only this board's specific ADT
// policy for now. A different firmware layout requires requalification.
#ifndef TRIFORGE_J616C
static const struct dapf_range j813_ranges[DAPF_SLICES] = {
    {0x38828c000ULL, 0x38828c06fULL}, {0x38829c880ULL, 0x38829ca27ULL},
    {0x3882d0018ULL, 0x3882d0113ULL}, {0x3882cc020ULL, 0x3882cc023ULL},
    {0x388204324ULL, 0x388204327ULL}, {0x39060c110ULL, 0x39060c81fULL},
    {0x390668000ULL, 0x390668003ULL}, {0x390eec000ULL, 0x390eee000ULL},
    {0x3881f008cULL, 0x3881f008fULL},
};
#endif

// Only the literal objects emitted by SiliconNT PutDsdtBody/PutDevice
// are admitted. Do not scan raw data for ambiguous property-name strings.
struct aml_cursor { const UCHAR *next; SIZE_T left; };

static BOOLEAN take(struct aml_cursor *cursor, const void *expected, SIZE_T bytes)
{
    if (bytes > cursor->left || (expected && !RtlEqualMemory(cursor->next, expected, bytes)))
        return FALSE;
    cursor->next += bytes;
    cursor->left -= bytes;
    return TRUE;
}

static BOOLEAN byte(struct aml_cursor *cursor, UCHAR expected)
{
    return take(cursor, &expected, 1);
}

static BOOLEAN object(struct aml_cursor *cursor, struct aml_cursor *body)
{
    // PkgLength includes its own encoded bytes, not the opcode before it.
    if (!cursor->left)
        return FALSE;
    const UCHAR *p = cursor->next;
    unsigned follow = p[0] >> 6;
    unsigned header = follow + 1;
    if (header > cursor->left || (follow && (p[0] & 0x30)))
        return FALSE;
    SIZE_T length = p[0] & (follow ? 0x0f : 0x3f);
    for (unsigned i = 0; i < follow; ++i)
        length |= (SIZE_T)p[i + 1] << (4 + 8 * i);
    if (length < header || length > cursor->left)
        return FALSE;
    *body = (struct aml_cursor){p + header, length - header};
    return take(cursor, NULL, length);
}

static BOOLEAN package(struct aml_cursor *cursor, struct aml_cursor *body, SIZE_T *count)
{
    if (!byte(cursor, 0x12) || !object(cursor, body) || !body->left)
        return FALSE;
    *count = *body->next;
    return take(body, NULL, 1);
}

static BOOLEAN integer(struct aml_cursor *cursor, ULONG *value)
{
    if (!cursor->left)
        return FALSE;
    UCHAR op = *cursor->next;
    take(cursor, NULL, 1);
    switch (op) {
    case 0:
    case 1:
        *value = op;
        return TRUE;
    case 0x0a:
    case 0x0b:
    case 0x0c: {
        SIZE_T bytes = (SIZE_T)1 << (op - 0x0a);
        if (bytes > cursor->left)
            return FALSE;
        *value = 0;
        RtlCopyMemory(value, cursor->next, bytes);
        return take(cursor, NULL, bytes);
    }
    default:
        return FALSE;
    }
}

static BOOLEAN name(struct aml_cursor *cursor, const char *segment)
{
    return byte(cursor, 0x08) && take(cursor, segment, 4);
}

static BOOLEAN property_key(struct aml_cursor *cursor, struct aml_cursor *key)
{
    if (!byte(cursor, 0x0d))
        return FALSE;
    for (SIZE_T i = 0; i < cursor->left; ++i) {
        if (!cursor->next[i]) {
            *key = (struct aml_cursor){cursor->next, i + 1};
            return take(cursor, NULL, key->left);
        }
    }
    return FALSE;
}

static BOOLEAN parse_range_rows(struct aml_cursor words, SIZE_T rows, SIZE_T stride,
                                struct dapf_range *ranges)
{
    for (SIZE_T i = 0; i < rows; ++i) {
        ULONG row[DAPF_WORDS];
        for (SIZE_T j = 0; j < DAPF_WORDS; ++j)
            if (!integer(&words, &row[j]))
                return FALSE;
        ULONG64 start = row[0] | (ULONG64)row[1] << 32;
        ULONG64 end = row[2] | (ULONG64)row[3] << 32;
        // 52-byte T8110 record: r20, zero fields, then packed bytes 00 03 01 00.
#ifdef TRIFORGE_J616C
        // This firmware supplies the T6041 MTP SID0 policy in AML. Its
        // peripheral windows are on die zero, outside guest RAM.
        if (start < 0x400000000ULL || end >= 0x600000000ULL || end < start)
            return FALSE;
#else
        if (start != j813_ranges[i].start || end != j813_ranges[i].end)
            return FALSE;
#endif
        if (row[4] != 1 || row[12] != 0x00010300)
            return FALSE;
        for (SIZE_T j = 5; j < 12; ++j)
            if (row[j])
                return FALSE;
        if (stride > DAPF_WORDS) {
            ULONG padding;
            if (!integer(&words, &padding) || padding)
                return FALSE;
        }
        ranges[i] = (struct dapf_range){start, end};
    }
    return words.left == 0;
}

static ULONG parse_ranges(struct aml_cursor *value, struct dapf_range *ranges)
{
    SIZE_T count;
    struct aml_cursor words;
    if (!package(value, &words, &count) || value->left || !count)
        return 0;
#ifdef TRIFORGE_J616C
    for (SIZE_T stride = DAPF_WORDS; stride <= DAPF_WORDS + 1; ++stride) {
        SIZE_T rows = count / stride;
        if (count % stride == 0 && rows <= DAPF_SLICES &&
            parse_range_rows(words, rows, stride, ranges))
            return (ULONG)rows;
    }
    return 0;
#else
    return count == DAPF_SLICES * DAPF_WORDS && parse_range_rows(words, DAPF_SLICES, DAPF_WORDS, ranges)
               ? DAPF_SLICES : 0;
#endif
}

#ifndef TRIFORGE_J616C
static BOOLEAN parse_instance(struct aml_cursor *value)
{
    static const ULONG expected[] = {
        0x44415254,0,0x54524144,0,       // reg[0] DART
        0x44415046,0,0x46504144,0,       // reg[1] DAPF instance 0
        0x50535752,0,0x52575350,0x00534944,
        0x50535752,1,0x52575350,0x00534944, // reg[2..3] PSWRDIS
    };
    struct aml_cursor words;
    SIZE_T count;
    if (!package(value, &words, &count) || value->left || count != RTL_NUMBER_OF(expected))
        return FALSE;
    for (SIZE_T i = 0; i < count; ++i) {
        ULONG word;
        if (!integer(&words, &word) || word != expected[i])
            return FALSE;
    }
    return words.left == 0;
}
#endif

static BOOLEAN parse_property_list(struct aml_cursor *properties, SIZE_T count,
                                   struct dapf_range *ranges, ULONG *rules)
{
    static const char records_key[] = "dart-mtp/dapf-instance-0";
#ifndef TRIFORGE_J616C
    static const char instance_key[] = "dart-mtp/instance";
    BOOLEAN has_instance = FALSE;
#endif
    for (SIZE_T i = 0; i < count; ++i) {
        struct aml_cursor pair, key;
        SIZE_T elements;
        if (!package(properties, &pair, &elements) || elements != 2 || !property_key(&pair, &key))
            return FALSE;
#ifndef TRIFORGE_J616C
        if (key.left == sizeof(instance_key) && take(&key, instance_key, key.left)) {
            if (has_instance || !parse_instance(&pair))
                return FALSE;
            has_instance = TRUE;
            continue;
        }
#endif
        if (key.left == sizeof(records_key) && take(&key, records_key, key.left)) {
            if (*rules)
                return FALSE;
            *rules = parse_ranges(&pair, ranges);
            if (!*rules)
                return FALSE;
        }
    }
#ifndef TRIFORGE_J616C
    if (!has_instance)
        return FALSE;
#endif
    return properties->left == 0 && *rules != 0;
}

static BOOLEAN parse_mtp(struct aml_cursor *mtp, struct dapf_range *ranges, ULONG *rules)
{
    static const UCHAR device_properties_uuid[] = {
        0x14,0xd8,0xff,0xda,0xba,0x6e,0x8c,0x4d,0x8a,0x91,0xbc,0x9b,0xbf,0x4a,0xa3,0x01
    };
    struct aml_cursor crs, dsd, uuid, properties;
    ULONG value;
    SIZE_T count;
    if (!name(mtp, "_HID") || !byte(mtp, 0x0d) || !take(mtp, "SLNT0002", sizeof("SLNT0002")) ||
        !name(mtp, "_UID") || !integer(mtp, &value) || value ||
        !name(mtp, "_CCA") || !integer(mtp, &value) || value ||
        !name(mtp, "_CRS") || !byte(mtp, 0x11) || !object(mtp, &crs) ||
        !name(mtp, "_DSD") || !package(mtp, &dsd, &count) || count != 2 || mtp->left)
        return FALSE;
    if (!byte(&dsd, 0x11) || !object(&dsd, &uuid) || !integer(&uuid, &value) ||
        value != sizeof(device_properties_uuid) || !take(&uuid, device_properties_uuid, value) ||
        uuid.left || !package(&dsd, &properties, &count) || dsd.left)
        return FALSE;
    return parse_property_list(&properties, count, ranges, rules);
}

static BOOLEAN parse_dsdt(const UCHAR *table, SIZE_T bytes, struct dapf_range *ranges, ULONG *rules)
{
    ULONG length;
    if (bytes < ACPI_HEADER_SIZE || !RtlEqualMemory(table, "DSDT", 4))
        return FALSE;
    RtlCopyMemory(&length, table + 4, sizeof(length));
    if (length != bytes || table[8] != 2)
        return FALSE;
    UCHAR checksum = 0;
    for (SIZE_T i = 0; i < bytes; ++i)
        checksum += table[i];
    if (checksum)
        return FALSE;

    struct aml_cursor root = {table + ACPI_HEADER_SIZE, bytes - ACPI_HEADER_SIZE};
    struct aml_cursor scope;
    if (!byte(&root, 0x10) || !object(&root, &scope) || root.left || !take(&scope, "_SB_", 4))
        return FALSE;
    BOOLEAN found = FALSE;
    while (scope.left) {
        static const UCHAR device_op[] = {0x5b, 0x82};
        struct aml_cursor dev;
        if (!take(&scope, device_op, sizeof(device_op)) || !object(&scope, &dev) || dev.left < 4)
            return FALSE;
        if (take(&dev, "MTP0", 4)) {
            if (found || !parse_mtp(&dev, ranges, rules))
                return FALSE;
            found = TRUE;
        }
    }
    return found;
}

static NTSTATUS read_dsd(struct dapf_range *ranges, ULONG *rules)
{
    NTSTATUS status = AuxKlibInitialize();
    if (!NT_SUCCESS(status))
        return status;
    ULONG capacity = 0;
    status = AuxKlibGetSystemFirmwareTable('ACPI', 'TDSD', NULL, 0, &capacity);
    if (status != STATUS_SUCCESS && status != STATUS_BUFFER_TOO_SMALL)
        return status;
    if (capacity < ACPI_HEADER_SIZE || capacity > DSDT_LIMIT)
        return STATUS_ACPI_INVALID_DATA;

    UCHAR *table = ExAllocatePool2(POOL_FLAG_NON_PAGED, capacity, DSD_TAG);
    if (!table)
        return STATUS_INSUFFICIENT_RESOURCES;
    ULONG bytes = 0;
    status = AuxKlibGetSystemFirmwareTable('ACPI', 'TDSD', table, capacity, &bytes);
    if (NT_SUCCESS(status) && (bytes > capacity || !parse_dsdt(table, bytes, ranges, rules)))
        status = STATUS_ACPI_INVALID_DATA;
    ExFreePoolWithTag(table, DSD_TAG);
    return status;
}

static ULONG read32(volatile ULONG *bank, ULONG offset)
{
    return READ_REGISTER_ULONG(bank + offset / sizeof(ULONG));
}

static ULONG64 read64(volatile ULONG *bank, ULONG offset)
{
    // AppleT8110DART captures bounds as adjacent low/high 32-bit registers.
    ULONG low = read32(bank, offset);
    ULONG high = read32(bank, offset + sizeof(ULONG));
    return low | (ULONG64)high << 32;
}

static void write32(volatile ULONG *bank, ULONG offset, ULONG value)
{
    WRITE_REGISTER_ULONG(bank + offset / sizeof(ULONG), value);
}

static void write64(volatile ULONG *bank, ULONG offset, ULONG64 value)
{
    WRITE_REGISTER_ULONG64((volatile ULONG64 *)((volatile UCHAR *)bank + offset), value);
}

static struct dapf_slice snapshot(volatile ULONG *slice)
{
    return (struct dapf_slice){
        .control = read32(slice, 0), .r4 = read32(slice, 4), .r20 = read32(slice, 0x20),
        .start = read64(slice, 8), .end = read64(slice, 0x10)
    };
}

static BOOLEAN slice_matches(struct dapf_slice slice, const struct dapf_range *range)
{
    return slice.control == 0x31 && slice.r4 == 0 && slice.r20 == 1 &&
           slice.start == range->start && (slice.end & ~3ULL) == (range->end & ~3ULL);
}

static void record_slot(struct j813_dapf_result *result, ULONG phase, ULONG index,
                        struct dapf_slice slice)
{
    result->phase = phase;
    result->slot = index;
    result->control = slice.control;
    result->r4 = slice.r4;
    result->r20 = slice.r20;
    result->start = slice.start;
    result->end = slice.end;
}

static BOOLEAN can_install_board_rule(struct dapf_slice slot, ULONG valid_sids)
{
    if (!slot.control)
        return TRUE;
    // The native control encodes mode in bits 1:0, access in 5:4 and
    // attributes in 9:8. R20 covers every SID in the qualified geometry.
    // An indexed J813 rule can replace a mode-zero slot with residual
    // attributes while every stream is idle. Keep any SID 0 selector whose
    // bounds describe a usable range. An inverted range describes no window.
    const ULONG allowed = DAPF_ACCESS | DAPF_ATTRIBUTES;
    return !(slot.control & ~allowed) && !slot.r4 && !(slot.r20 & ~valid_sids) &&
           (!(slot.r20 & 1u) || (slot.start & ~3ULL) > (slot.end & ~3ULL));
}

static void put_slice(volatile ULONG *slice, struct dapf_slice state)
{
    write32(slice, 4, state.r4);
    write64(slice, 8, state.start);
    write64(slice, 0x10, state.end);
    write32(slice, 0x20, state.r20);
    write32(slice, 0, state.control);
}

static BOOLEAN same_slice(struct dapf_slice a, struct dapf_slice b)
{
    return a.control == b.control && a.r4 == b.r4 && a.r20 == b.r20 &&
           a.start == b.start && a.end == b.end;
}

// A rejected MMIO write can leave a mix of old and requested fields. A
// different value in any field means we cannot claim ownership for rollback.
static BOOLEAN from_attempt(struct dapf_slice value, struct dapf_slice old,
                            struct dapf_slice target)
{
    return (value.control == old.control || value.control == target.control) &&
           (value.r4 == old.r4 || value.r4 == target.r4) &&
           (value.r20 == old.r20 || value.r20 == target.r20) &&
           (value.start == old.start || value.start == target.start) &&
           (value.end == old.end || (value.end & ~3ULL) == (target.end & ~3ULL));
}

BOOLEAN j813_mtp_restore_dapf(volatile ULONG *dart, volatile ULONG *dapf,
                              struct j813_dapf_result *result)
{
    if (!result || !dart || !dapf)
        return FALSE;
    BOOLEAN complete = TRUE;
    for (ULONG i = 0; i < result->rules; ++i) {
        ULONG bit = 1u << i;
        if (!(result->changed & bit))
            continue;
        if (read32(dart, DART_STREAMS_ENABLED) || (read32(dart, DAPF_LOCK) & DAPF_LOCKED))
            return FALSE;
        volatile ULONG *slot = dapf + i * DAPF_STRIDE / sizeof(ULONG);
        if (!same_slice(snapshot(slot), result->installed[i])) {
            // A different owner changed this slot. Never reclaim it on a later exit.
            result->changed &= ~bit;
            complete = FALSE;
            continue;
        }
        write32(slot, 0, 0);
        if (read32(slot, 0) || read32(dart, DART_STREAMS_ENABLED) ||
            (read32(dart, DAPF_LOCK) & DAPF_LOCKED))
            return FALSE;
        put_slice(slot, result->original[i]);
        if (!same_slice(snapshot(slot), result->original[i]))
            complete = FALSE;
        result->changed &= ~bit;
    }
    return complete;
}

static NTSTATUS prepare_bank(volatile ULONG *dart, volatile ULONG *dapf,
                             const struct dapf_range *ranges, ULONG rules, struct j813_dapf_result *result)
{
    struct dapf_slice before[DAPF_SLICES];
    ULONG missing = 0;
    result->lock = read32(dart, DAPF_LOCK);
    result->capacity = (read32(dart, DART_PARAMS_4) >> 8) & 0xff;
    result->streams = read32(dart, DART_PARAMS_C) & 0x1ff;
    if (!rules || rules > DAPF_SLICES || result->capacity < rules || result->capacity > DAPF_MAX_SLICES ||
        !result->streams || result->streams > 32) {
        result->phase = J813_DAPF_GEOMETRY;
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    result->rules = rules;
    ULONG valid_sids = MAXULONG >> (32 - result->streams);
    result->conflicts = 0;
    for (ULONG i = 0; i < rules; ++i) {
        before[i] = snapshot(dapf + i * DAPF_STRIDE / sizeof(ULONG));
        if (slice_matches(before[i], &ranges[i]))
            continue;
        #ifdef TRIFORGE_J616C
        // The six firmware-owned J616c entries are indexed by their ADT
        // order. Mode-zero entries can retain different bounds and SID masks
        // across cold starts. Install the validated board rule before starting
        // any stream, preserving the complete original entry for rollback.
        if (rules == 6 && !(before[i].control & ~(DAPF_ACCESS | DAPF_ATTRIBUTES)) &&
            !before[i].r4 && !(before[i].r20 & ~valid_sids)) {
            missing |= 1u << i;
            continue;
        }
#endif
        if (!can_install_board_rule(before[i], valid_sids)) {
            if (!result->conflicts)
                record_slot(result, J813_DAPF_CONFLICT, i, before[i]);
            result->original[i] = before[i];
            result->conflicts |= 1u << i;
            continue;
        }
        missing |= 1u << i;
    }
    if (result->conflicts)
        return STATUS_DEVICE_BUSY;

    for (ULONG i = 0; i < rules; ++i) {
        if (!(missing & (1u << i)))
            continue;
        if (read32(dart, DART_STREAMS_ENABLED)) {
            record_slot(result, J813_DAPF_IN_USE, i, before[i]);
            return STATUS_DEVICE_BUSY;
        }
        result->lock = read32(dart, DAPF_LOCK);
        if (result->lock & DAPF_LOCKED) {
            record_slot(result, J813_DAPF_LOCKED, i, before[i]);
            return STATUS_DEVICE_BUSY;
        }
        volatile ULONG *slice = dapf + i * DAPF_STRIDE / sizeof(ULONG);
        struct dapf_slice current = snapshot(slice);
        if (!same_slice(current, before[i])) {
            record_slot(result, J813_DAPF_CONFLICT, i, current);
            result->original[i] = current;
            result->conflicts = 1u << i;
            (void)j813_mtp_restore_dapf(dart, dapf, result);
            return STATUS_DEVICE_BUSY;
        }
        struct dapf_slice target = {
            .control = 0x31, .r20 = 1, .start = ranges[i].start, .end = ranges[i].end
        };
        put_slice(slice, target);
        struct dapf_slice after = snapshot(slice);
        if (from_attempt(after, before[i], target) && !same_slice(after, before[i])) {
            result->original[i] = before[i];
            result->installed[i] = after;
            result->changed |= 1u << i;
        }
        if (!slice_matches(after, &ranges[i])) {
            record_slot(result, J813_DAPF_READBACK, i, after);
            (void)j813_mtp_restore_dapf(dart, dapf, result);
            return STATUS_DEVICE_DATA_ERROR;
        }
    }
    // Verify that earlier rules still hold after writing the rest of the bank.
    if (missing) {
        for (ULONG i = 0; i < rules; ++i) {
            struct dapf_slice current = snapshot(dapf + i * DAPF_STRIDE / sizeof(ULONG));
            if (!slice_matches(current, &ranges[i])) {
                record_slot(result, J813_DAPF_READBACK, i, current);
                (void)j813_mtp_restore_dapf(dart, dapf, result);
                return STATUS_DEVICE_DATA_ERROR;
            }
        }
    }
    result->phase = J813_DAPF_READY;
    return STATUS_SUCCESS;
}

NTSTATUS j813_mtp_prepare_dapf(volatile ULONG *dart, volatile ULONG *dapf,
                               struct j813_dapf_result *result)
{
    if (!result)
        return STATUS_INVALID_PARAMETER;
    *result = (struct j813_dapf_result){.phase = J813_DAPF_FIRMWARE, .slot = MAXULONG};
    if (!dart || !dapf)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    struct dapf_range ranges[DAPF_SLICES];
    ULONG rules = 0;
    NTSTATUS status = read_dsd(ranges, &rules);
    if (!NT_SUCCESS(status))
        return status;
    return prepare_bank(dart, dapf, ranges, rules, result);
}
