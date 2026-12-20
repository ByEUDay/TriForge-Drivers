#include "../input/mtp.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void checksum(uint8_t *frame, size_t size)
{
    uint32_t sum = 0;
    for (size_t i = 0; i < size - 4; i++)
        sum += (uint32_t)frame[i] << (8 * (i % 4));
    for (size_t i = 0; i < 4; i++)
        frame[size - 4 + i] = (uint8_t)(~sum >> (8 * i));
}

int main(void)
{
    struct mtp_packet packet;
    struct mtp_touch touch;
    uint8_t key[32] = {8,0x12,20,0,7,9,0xab,0xba,0,0,9,0,0x25,0,0,0,1,0,0,4};
    checksum(key, sizeof(key));
    assert(mtp_decode_frame(key, sizeof(key), &packet));
    assert(packet.kind == MTP_INPUT && packet.interface_id == 9 && packet.length == 9);
    assert(packet.status == 0);
    assert(memcmp(packet.payload, key + 16, 9) == 0 && !mtp_decode_j813_touch(&packet, &touch));
    for (size_t len = 0; len < sizeof(key); len++)
        assert(!mtp_decode_frame(key, len, &packet));
    key[7] ^= 1;
    assert(!mtp_decode_frame(key, sizeof(key), &packet));
    key[10] = 13;
    checksum(key, sizeof(key));
    assert(!mtp_decode_frame(key, sizeof(key), &packet));

    uint8_t frame[88] = {8,0x12,76,0,111,5,0,0,0,0,68,0};
    uint8_t *report = frame + 16;
    report[0] = 0x75;
    report[22] = report[23] = 1;
    uint8_t *contact = report + 38;
    contact[0] = 27;
    contact[1] = 4;
    contact[4] = 0xfd;
    contact[5] = 0xff;
    contact[6] = 101;
    contact[18] = 60;
    contact[26] = 12;
    checksum(frame, sizeof(frame));
    assert(mtp_decode_frame(frame, sizeof(frame), &packet) && mtp_decode_j813_touch(&packet, &touch));
    assert(touch.pressed && touch.count == 1 && touch.contacts[0].id == 27);
    assert(touch.contacts[0].state == 4 && touch.contacts[0].x == -3 && touch.contacts[0].y == 101);
    assert(touch.contacts[0].touch_major == 60 && touch.contacts[0].pressure == 12);
    report[22]++;
    assert(!mtp_decode_j813_touch(&packet, &touch));
    report[22] = report[23] = 0;
    assert(mtp_decode_j813_touch(&packet, &touch) && !touch.count && !touch.pressed);
    frame[5] = 0;
    frame[12] = 0x42;
    checksum(frame, sizeof(frame));
    assert(mtp_decode_frame(frame, sizeof(frame), &packet) && packet.kind == MTP_EVENT && !packet.status);
    assert(!mtp_decode_j813_touch(&packet, &touch));
    frame[1] = 0x11;
    checksum(frame, sizeof(frame));
    assert(mtp_decode_frame(frame, sizeof(frame), &packet) && packet.kind == MTP_ACK && packet.status == 0x42);
    puts("PASS: keyboard payload, touch/click/lift, channel selection, checksum and framing");
}
