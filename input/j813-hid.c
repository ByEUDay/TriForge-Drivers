// SPDX-License-Identifier: MIT
#include "j813-hid.h"

const uint8_t j813_hid_descriptor[] = {
    // Keyboard, ID 1: eight modifiers, reserved byte and six usages.
    0x05,1, 0x09,6, 0xa1,1, 0x85,1, 0x05,7, 0x19,0xe0, 0x29,0xe7,
    0x15,0, 0x25,1, 0x75,1, 0x95,8, 0x81,2, 0x75,8, 0x95,1, 0x81,1,
    0x19,0, 0x2a,0xff,0, 0x26,0xff,0, 0x95,6, 0x81,0, 0xc0,
    // Relative pointer, ID 2: three buttons, X and Y.
    0x05,1, 0x09,2, 0xa1,1, 0x85,2, 0x09,1, 0xa1,0, 0x05,9,
    0x19,1, 0x29,3, 0x15,0, 0x25,1, 0x75,1, 0x95,3, 0x81,2,
    0x75,5, 0x95,1, 0x81,1, 0x05,1, 0x09,0x30, 0x09,0x31,
    0x15,0x81, 0x25,0x7f, 0x75,8, 0x95,2, 0x81,6, 0xc0,0xc0,
};
const size_t j813_hid_descriptor_size = sizeof(j813_hid_descriptor);

enum {
    DISCOVERY_MS = 350,
    STM_PHASE_MS = 1500,
    STM_GET_ID = 0x10,
    STM_GET_SERIAL = 0x11,
    STM_ID_REPORT_BYTES = 12,
};

static void stm_phase(struct j813_hid *state, enum j813_stm_phase phase)
{
    state->stm_phase = phase;
    state->stm_deadline_ms = 0;
}

void j813_hid_begin_startup(struct j813_hid *state, uint64_t now_ms)
{
    state->stm_phase = J813_STM_DISCOVER;
    state->stm_deadline_ms = now_ms + DISCOVERY_MS;
}

bool j813_hid_startup_done(const struct j813_hid *state)
{
    return state->stm_phase == J813_STM_BYPASS || state->stm_phase >= J813_STM_DONE;
}

static void finish_stm_query(struct j813_hid *state, bool ok)
{
    bool id = state->stm_phase == J813_STM_READ_ID;
    if (!ok)
        state->stm_errors |= id ? J813_STM_ID_FAILED : J813_STM_SERIAL_FAILED;
    stm_phase(state, id ? J813_STM_READ_SERIAL : J813_STM_DONE);
}

void j813_hid_tick(struct j813_hid *state, uint64_t now_ms)
{
    if (j813_hid_startup_done(state) || state->in_flight)
        return;
    if (!state->stm_deadline_ms)
        state->stm_deadline_ms = now_ms + STM_PHASE_MS;
    if (now_ms >= state->stm_deadline_ms) {
        switch (state->stm_phase) {
        case J813_STM_DISCOVER:
            stm_phase(state, J813_STM_MISSING);
            return;
        case J813_STM_WAIT_READY:
        case J813_STM_ENABLE:
            state->stm_errors |= state->stm_phase == J813_STM_WAIT_READY ?
                                 J813_STM_READY_TIMEOUT : J813_STM_ENABLE_FAILED;
            stm_phase(state, J813_STM_FAILED);
            return;
        case J813_STM_READ_ID:
        case J813_STM_READ_SERIAL:
            finish_stm_query(state, false);
            return;
        default:
            return;
        }
    }
    if (state->stm_phase == J813_STM_WAIT_READY && state->stm_ready)
        stm_phase(state, J813_STM_READ_ID);
}

static bool named(const uint8_t *field, const char *name)
{
    size_t i = 0;
    while (i < 16 && name[i] && field[i] == (uint8_t)name[i])
        ++i;
    return i < 16 && !name[i] && !field[i];
}

static uint8_t pointer_delta(int distance, int *residual)
{
    distance += *residual;
    int steps = distance / 8;
    *residual = distance % 8;
    if (steps < -127) steps = -127;
    if (steps > 127) steps = 127;
    return (uint8_t)steps;
}

static bool touch_pointer(struct j813_hid *state, const struct mtp_packet *packet,
                          struct j813_report *out)
{
    struct mtp_touch touch;
    if (!mtp_decode_j813_touch(packet, &touch))
        return false;
    state->raw_touch = true;
    out->bytes[0] = 2;
    out->bytes[1] = touch.pressed;
    out->bytes[2] = out->bytes[3] = 0;
    out->length = 4;
    const struct mtp_contact *finger = touch.contacts;
    bool on_surface = touch.count == 1 && finger->touch_major &&
                      (finger->state == 3 || finger->state == 4);
    if (on_surface && state->tracking && state->contact == finger->id) {
        out->bytes[2] = pointer_delta(finger->x - state->x, &state->residual_x);
        out->bytes[3] = pointer_delta(state->y - finger->y, &state->residual_y);
    } else {
        state->residual_x = state->residual_y = 0;
    }
    if (on_surface) {
        state->contact = finger->id;
        state->x = finger->x;
        state->y = finger->y;
    }
    state->tracking = on_surface;
    return true;
}

static void announce(struct j813_hid *state, const struct mtp_packet *p)
{
    // EVENT_INIT contains a fixed 16-byte name. Interface numbers can change.
    if (p->length < 22 || p->payload[0] != 0xf0)
        return;
    uint8_t id = p->payload[3];
    if (!id || id >= 16)
        return;
    if (named(p->payload + 4, "stm")) {
        if (state->stm_phase == J813_STM_DISCOVER && (!state->stm || state->stm == id)) {
            state->stm = id;
            if (!p->payload[20])
                stm_phase(state, J813_STM_ENABLE);
        }
        return;
    }
    if (state->keyboard == id)
        state->keyboard = 0;
    if (state->trackpad == id)
        state->trackpad = 0;
    if (named(p->payload + 4, "keyboard"))
        state->keyboard = id;
    if (named(p->payload + 4, "multi-touch"))
        state->trackpad = id;
    uint16_t bit = (uint16_t)(1u << id);
    if (id != state->keyboard && id != state->trackpad) {
        state->pending &= ~bit;
        state->enabled &= ~bit;
    } else if (!p->payload[20] && !((state->enabled | state->rejected) & bit) && state->in_flight != id) {
        state->pending |= bit;
    }
}

bool j813_command_next(struct j813_hid *state, uint32_t words[6])
{
    if (state->in_flight)
        return false;
    uint8_t id;
    if (state->stm_phase == J813_STM_READ_ID || state->stm_phase == J813_STM_READ_SERIAL) {
        id = state->stm;
        state->stm_report = state->stm_phase == J813_STM_READ_ID ? STM_GET_ID : STM_GET_SERIAL;
        words[1] = state->stm_sequence | ((uint32_t)id << 8);
        words[2] = 0x00010081; // HID feature GET on the STM interface.
        words[4] = state->stm_report;
    } else {
        if (state->stm_phase == J813_STM_ENABLE) {
            id = state->stm;
        } else {
            if (!j813_hid_startup_done(state) || !state->pending)
                return false;
            id = state->keyboard && (state->pending & (1u << state->keyboard)) ? state->keyboard : 1;
            while (id < 16 && !(state->pending & (1u << id)))
                ++id;
            if (id == 16)
                return false;
            state->pending &= ~(1u << id);
        }
        words[1] = state->sequence;
        words[2] = 0x00020080; // B4 enables a named interface on comm.
        words[4] = 0xb4u | ((uint32_t)id << 8);
    }
    words[0] = 0x000c1108;
    words[3] = 0;
    words[5] = ~(words[0] + words[1] + words[2] + words[4]);
    state->in_flight = id;
    return true;
}

static void finish_command(struct j813_hid *state, bool ok)
{
    uint8_t id = state->in_flight;
    state->in_flight = 0;
    if (state->stm_report) {
        state->stm_report = 0;
        ++state->stm_sequence;
        finish_stm_query(state, ok);
        return;
    }
    ++state->sequence;
    uint16_t bit = (uint16_t)(1u << id);
    if (ok)
        state->enabled |= bit;
    else
        state->rejected |= bit;
    if (state->stm_phase == J813_STM_ENABLE) {
        if (!ok)
            state->stm_errors |= J813_STM_ENABLE_FAILED;
        stm_phase(state, ok ? J813_STM_WAIT_READY : J813_STM_FAILED);
    }
}

void j813_command_timeout(struct j813_hid *state)
{
    if (state->in_flight)
        finish_command(state, false);
}

bool j813_hid_receive(struct j813_hid *state, const uint8_t *frame,
                      size_t length, struct j813_report *out)
{
    struct mtp_packet packet;
    if (!state || !out)
        return false;
    out->length = 0;
    return mtp_decode_frame(frame, length, &packet) &&
           j813_hid_receive_packet(state, &packet, out);
}

bool j813_hid_receive_packet(struct j813_hid *state, const struct mtp_packet *packet,
                             struct j813_report *out)
{
    const struct mtp_packet p = *packet;
    out->length = 0;
    if (p.kind == MTP_ACK && state->in_flight && p.length) {
        if (state->stm_report) {
            if (p.interface_id == state->stm && p.sequence == state->stm_sequence &&
                p.flags == 0x81 && p.payload[0] == state->stm_report) {
                // The response data is not needed for the Windows device and
                // must not be copied or logged, especially the serial.
                bool good_size = state->stm_report != STM_GET_ID || p.length >= STM_ID_REPORT_BYTES;
                finish_command(state, !p.status && good_size);
            }
        } else if (p.interface_id == 0 && p.sequence == state->sequence &&
                   p.flags == 0x80 && p.payload[0] == 0xb4) {
            finish_command(state, !p.status);
        }
    }
    if (p.status)
        return false;
    if (p.kind == MTP_EVENT) {
        announce(state, &p);
        if (state->stm && p.length >= 2 && p.payload[0] == 0xf1 && p.payload[1] == state->stm)
            state->stm_ready = true;
    }
    if (p.kind != MTP_INPUT)
        return false;
    const uint8_t *data = p.payload;
    if (p.interface_id == state->keyboard && p.length == 10 && data[0] == 1) {
        // Omit the vendor/eject byte. Preserve key-up and rollover reports.
        out->bytes[0] = 1;
        out->bytes[1] = data[1];
        out->bytes[2] = 0;
        for (size_t i = 3; i < 9; ++i)
            out->bytes[i] = data[i];
        out->length = 9;
        state->saw_key = true;
    } else if (p.interface_id == state->trackpad && !state->raw_touch &&
               p.length == 8 && data[0] == 2) {
        out->bytes[0] = 2;
        out->bytes[1] = data[1] & 7;
        out->bytes[2] = data[2];
        out->bytes[3] = data[3];
        out->length = 4;
        state->saw_pointer = true;
    } else if (p.interface_id == state->trackpad && data[0] == 0x75) {
        if (touch_pointer(state, &p, out))
            state->saw_pointer = true;
    }
    return out->length != 0;
}
