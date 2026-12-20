/* SPDX-License-Identifier: MIT */
#include "n1-bss.h"
#include "n1-station.h"

enum { BSSID_OFFSET = 16, BSSID_BYTES = 6, MIN_FRAME = 36 };

static unsigned le16(const uint8_t *p)
{
    return p[0] | (unsigned)p[1] << 8;
}

static int rsn_suite(const uint8_t *p, unsigned type)
{
    return p[0] == 0 && p[1] == 0x0f && p[2] == 0xac && p[3] == type;
}

static int has_rsn_suite(const uint8_t **p, size_t *bytes, unsigned type)
{
    if (*bytes < 2)
        return 0;
    unsigned count = le16(*p);
    *p += 2;
    *bytes -= 2;
    if (count > *bytes / 4)
        return 0;
    int found = 0;
    for (unsigned i = 0; i < count; i++)
        found |= rsn_suite(*p + 4 * i, type);
    *p += 4 * count;
    *bytes -= 4 * count;
    return found;
}

static int wpa2_capabilities(const uint8_t *p, size_t bytes, uint16_t *caps)
{
    if (bytes < 6 || le16(p) != 1 || !rsn_suite(p + 2, 4))
        return 0;
    p += 6;
    bytes -= 6;
    if (!has_rsn_suite(&p, &bytes, 4) || !has_rsn_suite(&p, &bytes, 2) || bytes == 1)
        return 0;
    *caps = bytes ? le16(p) : 0;
    return !(*caps & 0x40); /* PMF-required networks need a different association path. */
}

static int same_bssid(const uint8_t *first, const uint8_t *second)
{
    unsigned different = 0;
    for (unsigned i = 0; i < BSSID_BYTES; i++)
        different |= first[BSSID_OFFSET + i] ^ second[BSSID_OFFSET + i];
    return !different;
}

static int valid_header(unsigned channel, size_t length, int32_t rssi)
{
    return (channel <= 14 ? channel != 0 : channel >= 32 && channel <= 177) &&
           length >= MIN_FRAME && length <= N1_RUNTIME_BSS_FRAME_MAX && rssi >= -127 && rssi < 0;
}

static int valid_frame(const uint8_t *frame)
{
    unsigned type = frame[0] & 0xfc;
    unsigned present = 0;
    for (unsigned i = 0; i < BSSID_BYTES; i++)
        present |= frame[BSSID_OFFSET + i];
    return (type == 0x80 || type == 0x50) && present && !(frame[BSSID_OFFSET] & 1);
}

int n1_bss_join_target(const struct n1_bss_entry *entry, int open, struct n1_wpa2_network *out)
{
    if (!valid_header(entry->channel, entry->length, entry->rssi) || !valid_frame(entry->frame))
        return 0;
    /* Privacy, RSN and legacy WPA are independent reasons to refuse an open join. */
    if (open && (le16(entry->frame + 34) & 0x13) != 1)
        return 0;
    struct n1_wpa2_network network = {.channel = entry->channel, .open = !!open};
    const uint8_t *p = entry->frame + MIN_FRAME;
    size_t bytes = entry->length - MIN_FRAME;
    int rsn = 0;
    while (bytes >= 2) {
        unsigned id = p[0], length = p[1];
        if (length > bytes - 2)
            return 0;
        if (id == 0) {
            if (network.ssid_length || !length || length > sizeof(network.ssid))
                return 0;
            network.ssid_length = length;
            for (unsigned i = 0; i < length; i++)
                network.ssid[i] = p[2 + i];
        }
        if (id == 48) {
            if (open || rsn || !wpa2_capabilities(p + 2, length, &network.rsn_capabilities))
                return 0;
            rsn = 1;
        }
        if (open && id == 221 && length >= 4 && p[2] == 0 && p[3] == 0x50 && p[4] == 0xf2 && p[5] == 1)
            return 0;
        p += length + 2;
        bytes -= length + 2;
    }
    if (bytes || (!open && !rsn) || !network.ssid_length)
        return 0;
    for (unsigned i = 0; i < BSSID_BYTES; i++)
        network.bssid[i] = entry->frame[BSSID_OFFSET + i];
    *out = network;
    return 1;
}

int n1_bss_wpa2(const struct n1_bss_entry *entry, struct n1_wpa2_network *out)
{
    return n1_bss_join_target(entry, 0, out);
}

void n1_bss_reset(struct n1_bss_cache *cache)
{
    if (++cache->generation == 0)
        ++cache->generation;
    cache->count = 0;
    cache->dropped = 0;
    cache->selected = UINT32_MAX;
}

void n1_bss_record(struct n1_bss_cache *cache, const struct n1_scan_result *result)
{
    if (!result->frame || !valid_header(result->channel, result->frame_length, result->rssi_dbm) ||
        !valid_frame(result->frame))
        return;
    unsigned index = 0;
    while (index < cache->count && !same_bssid(cache->entries[index].frame, result->frame))
        index++;
    if (index == N1_RUNTIME_BSS_MAX) {
        cache->dropped++;
        return;
    }
    if (index == cache->count)
        cache->count++;
    struct n1_bss_entry *entry = &cache->entries[index];
    entry->length = (uint16_t)result->frame_length;
    entry->rssi = result->rssi_dbm;
    entry->channel = result->channel;
    for (unsigned i = 0; i < entry->length; i++)
        entry->frame[i] = result->frame[i];
}

int n1_bss_access(struct n1_bss_cache *cache, int ready, unsigned word, uint32_t *value, int write)
{
    if (word < N1_RUNTIME_BSS_CAPS || word >= N1_RUNTIME_BSS_END)
        return 0;
    if (write) {
        if (word == N1_RUNTIME_BSS_SELECT)
            cache->selected = ready && *value < cache->count ? *value : UINT32_MAX;
        return 1;
    }
    *value = 0;
    switch (word) {
    case N1_RUNTIME_BSS_CAPS: *value = N1_RUNTIME_BSS_MAGIC; return 1;
    case N1_RUNTIME_BSS_GENERATION: *value = cache->generation; return 1;
    case N1_RUNTIME_BSS_COUNT: *value = ready ? cache->count : 0; return 1;
    case N1_RUNTIME_BSS_DROPPED: *value = ready ? cache->dropped : 0; return 1;
    case N1_RUNTIME_BSS_SELECT: *value = ready ? cache->selected : UINT32_MAX; return 1;
    default: break;
    }
    if (!ready || cache->selected >= cache->count)
        return 1;
    const struct n1_bss_entry *entry = &cache->entries[cache->selected];
    if (word == N1_RUNTIME_BSS_HEADER)
        *value = entry->length | ((uint32_t)entry->channel << 16);
    else if (word == N1_RUNTIME_BSS_RSSI)
        *value = (uint32_t)(int32_t)entry->rssi;
    else if (word >= N1_RUNTIME_BSS_DATA) {
        unsigned index = (word - N1_RUNTIME_BSS_DATA) * 4;
        for (unsigned i = 0; i < 4 && index + i < entry->length; i++)
            *value |= (uint32_t)entry->frame[index + i] << (8 * i);
    }
    return 1;
}

int n1_bss_read(const struct n1_bss_io *io, uint32_t generation, unsigned index,
                struct n1_bss_entry *out)
{
    out->length = 0;
    if (!generation || index >= N1_RUNTIME_BSS_MAX)
        return 0;
    io->write(io->context, N1_RUNTIME_BSS_SELECT, index);
    if (io->read(io->context, N1_RUNTIME_BSS_GENERATION) != generation ||
        io->read(io->context, N1_RUNTIME_BSS_SELECT) != index)
        return 0;
    uint32_t header = io->read(io->context, N1_RUNTIME_BSS_HEADER);
    unsigned channel = header >> 16, length = header & 0xffff;
    int32_t signal = (int32_t)io->read(io->context, N1_RUNTIME_BSS_RSSI);
    if (!valid_header(channel, length, signal))
        return 0;
    for (unsigned i = 0; i < length; i += 4) {
        uint32_t word = io->read(io->context, N1_RUNTIME_BSS_DATA + i / 4);
        for (unsigned j = 0; j < 4 && i + j < length; j++)
            out->frame[i + j] = (uint8_t)(word >> (8 * j));
    }
    if (io->read(io->context, N1_RUNTIME_BSS_GENERATION) != generation ||
        io->read(io->context, N1_RUNTIME_BSS_SELECT) != index || !valid_frame(out->frame))
        return 0;
    out->length = (uint16_t)length;
    out->rssi = (int16_t)signal;
    out->channel = (uint8_t)channel;
    return 1;
}
