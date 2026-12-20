/* SPDX-License-Identifier: MIT */
/* J813 Alpha command ring 1 and completion rings 2 through 4. */
#pragma once
#include <stddef.h>
#include <stdint.h>

#define N1_SCAN_START 0x1000fu
#define N1_SCAN_STOP  0x10001u
#define N1_COMMAND_HEADER_BYTES 24u
#define N1_RX_METADATA_BYTES 96u
#define N1_COMMAND_BUFFER_BYTES 2048u
struct n1_command_header {
    uint32_t id;
    uint16_t length, sequence, status;
    uint8_t reply_bit30;
};

size_t n1_command_encode(uint32_t id, uint16_t sequence, const uint8_t *payload, size_t bytes,
                         uint8_t *packet, size_t capacity);
int n1_command_decode(const uint8_t *packet, size_t bytes, struct n1_command_header *header);
enum n1_scan_event {
    N1_SCAN_INVALID, N1_SCAN_OTHER, N1_SCAN_REPLY, N1_SCAN_CHANNEL, N1_SCAN_DONE, N1_SCAN_BSS
};

struct n1_scan_result {
    uint32_t command;
    uint16_t sequence, status;
    uint8_t bssid[6], ssid[32], ssid_length, channel;
    int16_t rssi_dbm;
    /* Caller consumes frame before returning the RX descriptor to the NIC. */
    const uint8_t *frame;
    size_t frame_length;
};

size_t n1_scan_request(unsigned chunk, uint16_t sequence, uint8_t *packet, size_t capacity);
size_t n1_scan_stop(uint16_t sequence, uint8_t *packet, size_t capacity);
enum n1_scan_event n1_scan_decode(unsigned ring, const uint8_t *packet, size_t filled,
                                  struct n1_scan_result *result);
