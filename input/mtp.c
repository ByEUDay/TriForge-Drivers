// SPDX-License-Identifier: MIT
// Wire layouts from Asahi's dockchannel-hid and the standard J813 0x75 report.
#include "mtp.h"

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t le32(const uint8_t *p)
{
    return le16(p) | ((uint32_t)le16(p + 2) << 16);
}

bool mtp_decode_frame(const uint8_t *frame, size_t length, struct mtp_packet *packet)
{
    if (!frame || !packet || length < 20 || frame[0] != 8 || frame[5] >= 16)
        return false;
    size_t body = le16(frame + 2);
    if (body + 12 != length || (body & 3) || body < 8)
        return false;
    size_t payload = le16(frame + 10);
    if (payload > body - 8)
        return false;
    uint32_t checksum = 0;
    for (size_t i = 0; i < length; i += 4)
        checksum += le32(frame + i);
    if (checksum != UINT32_MAX)
        return false;

    enum mtp_packet_kind kind;
    if (frame[1] == 0x11)
        kind = MTP_ACK;
    else if (frame[1] == 0x12 && (frame[8] >> 6) == 0 && payload)
        kind = frame[5] ? MTP_INPUT : MTP_EVENT;
    else
        return false;

    packet->kind = kind;
    packet->interface_id = frame[5];
    packet->sequence = frame[4];
    packet->flags = frame[8];
    // Only replies to a command carry a meaningful return code. The same
    // bytes are opaque in asynchronous input and interface notifications.
    packet->status = kind == MTP_ACK ? le32(frame + 12) : 0;
    packet->payload = frame + 16;
    packet->length = payload;
    return true;
}

bool mtp_decode_j813_touch(const struct mtp_packet *packet, struct mtp_touch *touch)
{
    const size_t header = 38, record = 30;
    if (!packet || !touch || packet->kind != MTP_INPUT || !packet->payload ||
        packet->length < header || packet->payload[0] != 0x75)
        return false;
    const uint8_t *data = packet->payload;
    size_t records = (packet->length - header) / record;
    if ((packet->length - header) % record || records > 16 || data[22] > records)
        return false;
    touch->count = data[22];
    touch->pressed = (data[23] & 1) != 0;
    for (unsigned int i = 0; i < touch->count; i++) {
        const uint8_t *p = data + header + i * record;
        struct mtp_contact *out = &touch->contacts[i];
        out->id = p[0];
        out->state = p[1];
        out->x = (int16_t)le16(p + 4);
        out->y = (int16_t)le16(p + 6);
        out->touch_major = le16(p + 18);
        out->pressure = le16(p + 26);
    }
    return true;
}
