// SPDX-License-Identifier: MIT
#ifndef TRIFORGE_MTP_H
#define TRIFORGE_MTP_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

enum mtp_packet_kind { MTP_ACK, MTP_EVENT, MTP_INPUT };

struct mtp_packet {
    enum mtp_packet_kind kind;
    uint8_t interface_id, sequence, flags;
    uint32_t status;
    const uint8_t *payload;
    size_t length;
};

// Decode one complete FIFO frame. The payload borrows the caller's input buffer.
// A keyboard input packet carries the HID report including its report ID.
bool mtp_decode_frame(const uint8_t *frame, size_t length, struct mtp_packet *packet);

// Contact values are in the panel's native coordinates. State and ID are kept so
// that a Windows pointer device can track lifts and reject hovering contacts.
struct mtp_contact {
    uint8_t id, state;
    int16_t x, y;
    uint16_t touch_major, pressure;
};
struct mtp_touch {
    bool pressed;
    uint8_t count;
    struct mtp_contact contacts[16];
};
bool mtp_decode_j813_touch(const struct mtp_packet *packet, struct mtp_touch *touch);
#endif
