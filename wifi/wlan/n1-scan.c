/* SPDX-License-Identifier: MIT */
/* J813 Centauri Alpha scan protocol documented by the J813 centauri_wifi
 * implementation; this Windows implementation is independent. */
#include "n1-scan.h"

enum { HEADER = N1_COMMAND_HEADER_BYTES, RX_METADATA = N1_RX_METADATA_BYTES, BEACON_FIXED = 36 };

static uint16_t word(const uint8_t *p)
{
    return p[0] | ((uint16_t)p[1] << 8);
}

static void command_header(uint8_t *packet, uint16_t size, uint16_t sequence, uint32_t id)
{
    for (unsigned i = 0; i < HEADER; i++) packet[i] = 0;
    packet[16] = (uint8_t)size;
    packet[17] = (uint8_t)(size >> 8);
    packet[18] = (uint8_t)sequence;
    packet[19] = (uint8_t)(sequence >> 8);
    for (unsigned i = 0; i < 4; i++) packet[20+i] = (uint8_t)(id >> (8*i));
}

size_t n1_command_encode(uint32_t id, uint16_t sequence, const uint8_t *payload, size_t bytes,
                         uint8_t *packet, size_t capacity)
{
    if (!packet || (bytes && !payload) || capacity < HEADER || bytes > capacity - HEADER ||
        bytes > N1_COMMAND_BUFFER_BYTES - HEADER || id & UINT32_C(0xc0000000))
        return 0;
    command_header(packet, (uint16_t)(HEADER + bytes), sequence, id);
    for (size_t i = 0; i < bytes; i++)
        packet[HEADER + i] = payload[i];
    return HEADER + bytes;
}

int n1_command_decode(const uint8_t *packet, size_t bytes, struct n1_command_header *header)
{
    if (!packet || !header || bytes < HEADER)
        return 0;
    uint16_t length = word(packet + 16);
    if (length < HEADER || length > bytes || length > N1_COMMAND_BUFFER_BYTES)
        return 0;
    *header = (struct n1_command_header){
        .id = (word(packet + 20) | ((uint32_t)word(packet + 22) << 16)) & ~UINT32_C(0x40000000),
        .length = length, .sequence = word(packet + 18), .status = word(packet + 14),
        .reply_bit30 = (packet[23] >> 6) & 1,
    };
    return 1;
}

size_t n1_scan_request(unsigned chunk, uint16_t sequence, uint8_t *packet, size_t capacity)
{
    static const uint8_t parameters[] = {1, 0, 0, 0x80, 0, 2, 0, 0x10, 110, 0, 110, 0, 110, 0};
    const uint16_t length = HEADER + sizeof(parameters);
    if (!packet || capacity < length || chunk < 1 || chunk > 3) return 0;
    command_header(packet, length, sequence, N1_SCAN_START);
    for (unsigned i = 0; i < sizeof(parameters); i++) packet[HEADER+i] = parameters[i];
    packet[HEADER] = (uint8_t)chunk;
    return length;
}

size_t n1_scan_stop(uint16_t sequence, uint8_t *packet, size_t capacity)
{
    if (!packet || capacity < HEADER) return 0;
    command_header(packet, HEADER, sequence, N1_SCAN_STOP);
    return HEADER;
}

static enum n1_scan_event decode_bss(const uint8_t *payload, size_t bytes, struct n1_scan_result *out)
{
    if (bytes < RX_METADATA + BEACON_FIXED) return N1_SCAN_INVALID;
    const uint8_t *frame = payload + RX_METADATA;
    size_t size = bytes - RX_METADATA;
    if (frame[0] != 0x80 && frame[0] != 0x50) return N1_SCAN_OTHER;
    uint8_t channel = 0, ssid_length = 0;
    const uint8_t *ssid = NULL;
    for (size_t pos = BEACON_FIXED; pos < size; ) {
        if (size-pos < 2) return N1_SCAN_INVALID;
        unsigned tag = frame[pos], length = frame[pos+1];
        pos += 2;
        if (length > size-pos) return N1_SCAN_INVALID;
        if (tag == 0) {
            if (ssid || length > sizeof(out->ssid)) return N1_SCAN_INVALID;
            ssid = frame+pos;
            ssid_length = (uint8_t)length;
        }
        if ((tag == 3 || tag == 61) && length) channel = frame[pos];
        pos += length;
    }
    /* The J813 reference radio registers 1..13 and these 5 GHz blocks.
     * Leave out a result on an unknown channel until the band is known. */
    int known = (channel >= 1 && channel <= 13) ||
                (channel >= 36 && channel <= 64 && channel % 4 == 0) ||
                (channel >= 100 && channel <= 144 && channel % 4 == 0) ||
                (channel >= 149 && channel <= 165 && channel % 4 == 1);
    if (!known) return N1_SCAN_OTHER;
    for (unsigned i = 0; i < ssid_length; i++) out->ssid[i] = ssid[i];
    for (unsigned i = 0; i < sizeof(out->bssid); i++) out->bssid[i] = frame[16+i];
    out->ssid_length = ssid_length;
    out->channel = channel;
    int a = (int8_t)payload[0x16], b = (int8_t)payload[0x17];
    int signal = a > b ? a : b;
    out->rssi_dbm = (signal >= 0 || signal < -127) ? -95 : (int16_t)signal;
    out->frame = frame;
    out->frame_length = size;
    return N1_SCAN_BSS;
}

enum n1_scan_event n1_scan_decode(unsigned ring, const uint8_t *packet, size_t filled,
                                  struct n1_scan_result *out)
{
    if (!out) return N1_SCAN_INVALID;
    *out = (struct n1_scan_result){0};
    struct n1_command_header header;
    if (ring < 2 || ring > 4 || !n1_command_decode(packet, filled, &header)) return N1_SCAN_INVALID;
    out->sequence = header.sequence;
    out->status = header.status;
    out->command = header.id;
    if (ring == 4) return decode_bss(packet+HEADER, header.length-HEADER, out);
    switch (out->command) {
        case N1_SCAN_START:
        case N1_SCAN_STOP: return N1_SCAN_REPLY;
        case UINT32_C(0x80000030): return N1_SCAN_CHANNEL;
        case UINT32_C(0x80000005): return N1_SCAN_DONE;
        default: return N1_SCAN_OTHER;
    }
}
