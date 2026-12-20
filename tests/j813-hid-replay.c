#include "../input/j813-hid.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static size_t make_frame(uint8_t *frame, uint8_t iface, const uint8_t *data, size_t len)
{
    size_t size = 20 + ((len + 3) & ~(size_t)3);
    memset(frame, 0, size);
    frame[0] = 8;
    frame[1] = 0x12;
    frame[2] = (uint8_t)(size - 12);
    frame[5] = iface;
    frame[10] = (uint8_t)len;
    memcpy(frame + 16, data, len);
    uint32_t sum = 0;
    for (size_t i = 0; i < size - 4; ++i)
        sum += (uint32_t)frame[i] << (8 * (i % 4));
    for (size_t i = 0; i < 4; ++i)
        frame[size - 4 + i] = (uint8_t)(~sum >> (8 * i));
    return size;
}

static void announce(struct j813_hid *state, uint8_t id, const char *name)
{
    uint8_t frame[64], payload[22] = {0xf0,0,0,id};
    struct j813_report report;
    memcpy(payload + 4, name, strlen(name));
    size_t n = make_frame(frame, 0, payload, sizeof(payload));
    assert(!j813_hid_receive(state, frame, n, &report) && !report.length);
}

static void ack(struct j813_hid *state, uint8_t iface, uint8_t sequence,
                uint8_t flags, uint32_t status, uint8_t report, size_t length)
{
    uint8_t payload[16] = {report};
    struct mtp_packet packet = {MTP_ACK, iface, sequence, flags, status, payload, length};
    struct j813_report output;
    assert(length <= sizeof(payload));
    assert(!j813_hid_receive_packet(state, &packet, &output));
}

static void test_stm(void)
{
    struct j813_hid state = {0};
    uint32_t command[6];
    struct j813_report output;
    uint8_t ready[] = {0xf1, 3};
    const struct mtp_packet event = {MTP_EVENT, 0, 0, 0, 0, ready, sizeof(ready)};

    j813_hid_begin_startup(&state, 1000);
    announce(&state, 2, "keyboard");
    announce(&state, 1, "multi-touch");
    assert(!j813_hid_startup_done(&state) && !j813_command_next(&state, command));
    announce(&state, 3, "stm");
    assert(j813_command_next(&state, command) && command[2] == 0x20080 && command[4] == 0x3b4);
    assert(!j813_hid_receive_packet(&state, &event, &output)); // READY can arrive before ACK.
    ack(&state, 0, 0, 0x80, 0, 0xb4, 1);
    j813_hid_tick(&state, 1200);
    assert(state.stm_phase == J813_STM_READ_ID && j813_command_next(&state, command));
    assert(command[1] == 0x300 && command[2] == 0x10081 && command[4] == 0x10);
    ack(&state, 0, 0, 0x81, 0, 0x10, 12);
    ack(&state, 3, 1, 0x81, 0, 0x10, 12);
    assert(state.in_flight == 3 && state.stm_phase == J813_STM_READ_ID);
    ack(&state, 3, 0, 0x81, 0, 0x10, 12);
    assert(j813_command_next(&state, command));
    assert(command[1] == 0x301 && command[2] == 0x10081 && command[4] == 0x11);
    ack(&state, 3, 1, 0x81, 0, 0x11, 12);
    assert(j813_hid_startup_done(&state) && !state.stm_errors);
    assert(j813_command_next(&state, command) && command[1] == 1 && command[4] == 0x2b4);
    ack(&state, 0, 1, 0x80, 0, 0xb4, 1);
    assert(j813_command_next(&state, command) && command[4] == 0x1b4);

    state = (struct j813_hid){0};
    j813_hid_begin_startup(&state, 1000);
    announce(&state, 2, "keyboard");
    j813_hid_tick(&state, 2000);
    assert(state.stm_phase == J813_STM_MISSING);
    assert(j813_command_next(&state, command) && command[4] == 0x2b4);

    state = (struct j813_hid){0};
    j813_hid_begin_startup(&state, 1000);
    announce(&state, 3, "stm");
    announce(&state, 2, "keyboard");
    assert(j813_command_next(&state, command));
    ack(&state, 0, 0, 0x80, 0, 0xb4, 1);
    j813_hid_tick(&state, 1200);
    assert(!j813_command_next(&state, command));
    j813_hid_tick(&state, 2800);
    assert(state.stm_phase == J813_STM_FAILED && state.stm_errors == J813_STM_READY_TIMEOUT);
    assert(j813_command_next(&state, command) && command[4] == 0x2b4);

    state = (struct j813_hid){0};
    j813_hid_begin_startup(&state, 1000);
    announce(&state, 3, "stm");
    announce(&state, 2, "keyboard");
    assert(j813_command_next(&state, command));
    ack(&state, 0, 0, 0x80, 0, 0xb4, 1);
    assert(!j813_hid_receive_packet(&state, &event, &output));
    j813_hid_tick(&state, 1200);
    assert(j813_command_next(&state, command) && command[4] == 0x10);
    j813_command_timeout(&state);
    assert(j813_command_next(&state, command) && command[4] == 0x11);
    ack(&state, 3, 1, 0x81, 1, 0x11, 1);
    assert(j813_hid_startup_done(&state));
    assert(state.stm_errors == (J813_STM_ID_FAILED | J813_STM_SERIAL_FAILED));
    assert(j813_command_next(&state, command) && command[4] == 0x2b4);
}

int main(void)
{
    test_stm();
    uint8_t frame[64], key[] = {1,2,0xfe,4,5,6,7,8,9,0xff};
    uint8_t pointer[] = {2,0xfa,0x81,127,9,8,7,6};
    struct j813_hid state = {0};
    struct j813_report out;
    size_t n = make_frame(frame, 9, key, sizeof(key));
    assert(!j813_hid_receive(&state, frame, n, &out));
    announce(&state, 5, "multi-touch");
    announce(&state, 9, "keyboard");
    assert(j813_hid_receive(&state, frame, n, &out) && out.length == 9);
    assert(!memcmp(out.bytes,(uint8_t[]){1,2,0,4,5,6,7,8,9},9));
    memset(key+1, 0, sizeof(key)-1);
    n = make_frame(frame, 9, key, sizeof(key));
    assert(j813_hid_receive(&state, frame, n, &out) && !memcmp(key,out.bytes,9));
    n = make_frame(frame, 5, pointer, sizeof(pointer));
    assert(j813_hid_receive(&state, frame, n, &out) && out.length == 4);
    assert(!memcmp(out.bytes,(uint8_t[]){2,2,0x81,127},4));
    for (size_t shorter = 0; shorter < n; ++shorter)
        assert(!j813_hid_receive(&state, frame, shorter, &out));
    frame[n-1] ^= 1;
    assert(!j813_hid_receive(&state, frame, n, &out));
    n = make_frame(frame, 5, pointer, sizeof(pointer)-1);
    assert(!j813_hid_receive(&state, frame, n, &out));
    n = make_frame(frame, 9, pointer, sizeof(pointer));
    assert(!j813_hid_receive(&state, frame, n, &out));
    announce(&state, 9, "keyboard-extra");
    n = make_frame(frame, 9, key, sizeof(key));
    assert(!j813_hid_receive(&state, frame, n, &out));
    uint32_t command[6];
    assert(j813_command_next(&state, command));
    assert(state.in_flight == 5 && !j813_command_next(&state, command));
    assert(command[0] == 0xc1108 && command[2] == 0x20080 && command[4] == 0x5b4);
    assert(command[0] + command[1] + command[2] + command[3] + command[4] + command[5] == UINT32_MAX);
    uint8_t ack[24] = {8,0x11,12,0,0,0,0,0,0x80,0,1,0,0,0,0,0,0xb4};
    uint32_t sum = 0;
    for (size_t i = 0; i < 20; i++) sum += (uint32_t)ack[i] << (8 * (i % 4));
    for (size_t i = 0; i < 4; i++) ack[20 + i] = (uint8_t)(~sum >> (8 * i));
    assert(!j813_hid_receive(&state, ack, sizeof(ack), &out));
    assert(!state.in_flight && state.sequence == 1 && (state.enabled & (1u << 5)));
    uint8_t large[100], touch[68] = {0x75};
    touch[22] = touch[23] = 1;
    touch[38] = 7; touch[39] = 4; touch[56] = 3;
    n = make_frame(large, 5, touch, sizeof(touch));
    assert(j813_hid_receive(&state, large, n, &out) &&
           !memcmp(out.bytes,(uint8_t[]){2,1,0,0},4));
    touch[42] = 16; touch[44] = 8;
    n = make_frame(large, 5, touch, sizeof(touch));
    assert(j813_hid_receive(&state, large, n, &out) &&
           !memcmp(out.bytes,(uint8_t[]){2,1,2,255},4));
    n = make_frame(large, 5, pointer, sizeof(pointer));
    assert(!j813_hid_receive(&state, large, n, &out));
    touch[22] = touch[23] = 0;
    n = make_frame(large, 5, touch, 38);
    assert(j813_hid_receive(&state, large, n, &out) &&
           !memcmp(out.bytes,(uint8_t[]){2,0,0,0},4));
    puts("PASS: bounded STM discovery and feature handshake, keyboard release, touch motion/click/release");
}
