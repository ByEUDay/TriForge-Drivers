// SPDX-License-Identifier: MIT
#include "j813-touch-init.h"

enum {
    HIDF_MIN_HEADER = 20,
    CMD_UPLOAD = 0x95,
    CMD_POWER = 0x40,
    EVENT_READY = 0xf1,
    AFE_SETTLE_MS = 50,
    COMMAND_TIMEOUT_MS = 1000,
    READY_TIMEOUT_MS = 2000,
};

static uint32_t read32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 |
           (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

bool j813_hidf_parse(const uint8_t *image, size_t size, struct j813_hidf *firmware)
{
    if (!firmware)
        return false;
    *firmware = (struct j813_hidf){0};
    if (!image || size < HIDF_MIN_HEADER || read32(image) != 0x46444948 ||
        read32(image + 4) != 1)
        return false;
    uint32_t header = read32(image + 8), length = read32(image + 12);
    uint32_t offset = read32(image + 16);
    if (header < HIDF_MIN_HEADER || header > size || length > size - header || offset >= length)
        return false;
    *firmware = (struct j813_hidf){image + header, length, offset};
    return true;
}

bool j813_hidf_copy(const struct j813_hidf *firmware, uint8_t interface_id,
                   uint8_t *dest, size_t capacity)
{
    if (!firmware || !firmware->data || !dest || !interface_id || interface_id >= 16 ||
        firmware->length > capacity || firmware->interface_offset >= firmware->length)
        return false;
    for (uint32_t i = 0; i < firmware->length; ++i)
        dest[i] = firmware->data[i];
    if (firmware->interface_offset)
        dest[firmware->interface_offset] = interface_id;
    return true;
}

bool j813_touch_begin(struct j813_touch_init *state, uint8_t interface_id,
                      bool retained, uint64_t firmware_dva, uint32_t firmware_length)
{
    if (state->phase != J813_TOUCH_INACTIVE || !interface_id || interface_id >= 16 ||
        !firmware_dva || !firmware_length || UINT64_MAX - firmware_dva < firmware_length - 1u)
        return false;
    *state = (struct j813_touch_init){
        .phase = retained ? J813_TOUCH_ASSERT_FOR_UPLOAD : J813_TOUCH_UPLOAD,
        .interface_id = interface_id,
        .retained = retained,
        .firmware_dva = firmware_dva,
        .firmware_length = firmware_length,
    };
    return true;
}

static void fail(struct j813_touch_init *state, enum j813_touch_error error)
{
    state->phase = J813_TOUCH_FAILED;
    state->pending = false;
    state->error = error;
}

static bool afe_phase(enum j813_touch_phase phase)
{
    return phase == J813_TOUCH_ASSERT_FOR_UPLOAD || phase == J813_TOUCH_OFF_ASSERT ||
           phase == J813_TOUCH_ON_RELEASE;
}

static void command(struct j813_touch_action *action, uint8_t sequence,
                    const uint8_t *payload, size_t length)
{
    size_t body_words = (length + 3) / 4;
    action->type = J813_TOUCH_SEND;
    action->word_count = 5 + body_words;
    action->words[0] = 0x00001108 | (uint32_t)(8 + 4 * body_words) << 16;
    action->words[1] = sequence;
    action->words[2] = 0x80 | (uint32_t)length << 16;
    action->words[3] = 0;
    uint32_t sum = action->words[0] + action->words[1] + action->words[2];
    for (size_t i = 0; i < body_words; ++i) {
        uint32_t word = 0;
        for (size_t byte = 0; byte < 4 && 4 * i + byte < length; ++byte)
            word |= (uint32_t)payload[4 * i + byte] << (8 * byte);
        action->words[4 + i] = word;
        sum += word;
    }
    action->words[4 + body_words] = ~sum;
}

bool j813_touch_next(struct j813_touch_init *state, uint64_t now_ms, uint8_t sequence,
                     struct j813_touch_action *action)
{
    if (state->phase == J813_TOUCH_WAIT_READY) {
        if (now_ms >= state->deadline_ms)
            fail(state, J813_TOUCH_READY_TIMEOUT);
        return false;
    }
    if (state->pending) {
        if (now_ms >= state->deadline_ms)
            fail(state, afe_phase(state->phase) ? J813_TOUCH_AFE_FAILED :
                 J813_TOUCH_COMMAND_TIMEOUT);
        return false;
    }
    if (now_ms < state->not_before_ms)
        return false;

    switch (state->phase) {
    case J813_TOUCH_ASSERT_FOR_UPLOAD:
    case J813_TOUCH_OFF_ASSERT:
    case J813_TOUCH_ON_RELEASE:
        action->type = state->phase == J813_TOUCH_ON_RELEASE ? J813_TOUCH_RELEASE_AFE :
                       J813_TOUCH_ASSERT_AFE;
        action->word_count = 0;
        break;
    case J813_TOUCH_UPLOAD: {
        uint8_t payload[16] = {CMD_UPLOAD, 2, 0, state->interface_id};
        for (unsigned i = 0; i < 8; ++i)
            payload[4 + i] = (uint8_t)(state->firmware_dva >> (8 * i));
        for (unsigned i = 0; i < 4; ++i)
            payload[12 + i] = (uint8_t)(state->firmware_length >> (8 * i));
        command(action, sequence, payload, sizeof(payload));
        state->report_id = CMD_UPLOAD;
        break;
    }
    case J813_TOUCH_OFF_WILL:
    case J813_TOUCH_OFF_DID:
    case J813_TOUCH_ON_WILL:
    case J813_TOUCH_ON_DID: {
        bool on = state->phase == J813_TOUCH_ON_WILL || state->phase == J813_TOUCH_ON_DID;
        bool done = state->phase == J813_TOUCH_OFF_DID || state->phase == J813_TOUCH_ON_DID;
        uint8_t payload[9] = {CMD_POWER, 2, state->interface_id, on ? 2 : 0, done};
        if (state->pm1_retried)
            payload[1] = 1;
        command(action, sequence, payload, state->pm1_retried ? 4 : sizeof(payload));
        state->report_id = CMD_POWER;
        break;
    }
    default:
        return false;
    }
    state->pending = true;
    state->sequence = sequence;
    state->deadline_ms = now_ms + COMMAND_TIMEOUT_MS;
    return true;
}

void j813_touch_afe_complete(struct j813_touch_init *state, uint64_t now_ms, bool success)
{
    if (!state->pending || !afe_phase(state->phase))
        return;
    if (!success || now_ms >= state->deadline_ms) {
        fail(state, J813_TOUCH_AFE_FAILED);
        return;
    }
    state->pending = false;
    state->not_before_ms = now_ms + AFE_SETTLE_MS;
    ++state->phase;
}

bool j813_touch_receive(struct j813_touch_init *state, uint64_t now_ms,
                        const struct mtp_packet *packet)
{
    if (packet->kind == MTP_EVENT && !packet->interface_id && !packet->status &&
        packet->length >= 2 && packet->payload[0] == EVENT_READY &&
        packet->payload[1] == state->interface_id &&
        state->phase >= J813_TOUCH_ON_WILL && state->phase <= J813_TOUCH_WAIT_READY) {
        // Once the power-on transition begins, READY can precede the GPIO
        // operation or either ACK. Keep it until HasChanged is acknowledged.
        if (state->phase == J813_TOUCH_WAIT_READY) {
            if (now_ms >= state->deadline_ms)
                fail(state, J813_TOUCH_READY_TIMEOUT);
            else
                state->phase = J813_TOUCH_READY;
        }
        state->ready_received = true;
        return false;
    }

    if (packet->kind != MTP_ACK || packet->interface_id || packet->flags != 0x80 ||
        !state->pending || afe_phase(state->phase) || packet->sequence != state->sequence ||
        !packet->length || packet->payload[0] != state->report_id)
        return false;
    state->pending = false;
    if (now_ms >= state->deadline_ms) {
        fail(state, J813_TOUCH_COMMAND_TIMEOUT);
    } else if (packet->status) {
        state->device_error = packet->status;
        fail(state, J813_TOUCH_REJECTED);
    } else if (state->phase == J813_TOUCH_UPLOAD && state->retained) {
        state->phase = J813_TOUCH_ON_WILL;
    } else if (state->pm1_retried && state->phase == J813_TOUCH_OFF_DID) {
        state->phase = J813_TOUCH_ON_DID;
    } else if (state->phase == J813_TOUCH_ON_DID) {
        state->phase = state->ready_received ? J813_TOUCH_READY : J813_TOUCH_WAIT_READY;
        state->deadline_ms = now_ms + READY_TIMEOUT_MS;
    } else {
        ++state->phase;
    }
    return true;
}

void j813_touch_receive_after_power_on(struct j813_touch_init *state, const struct mtp_packet *packet)
{
    if (state->phase != J813_TOUCH_WAIT_READY &&
        !(state->phase == J813_TOUCH_FAILED && state->error == J813_TOUCH_READY_TIMEOUT))
        return;
    if (!packet->length || packet->status)
        return;
    if (packet->kind == MTP_EVENT && !packet->interface_id && packet->length >= 2 &&
        packet->payload[0] == EVENT_READY && packet->payload[1] == state->interface_id) {
        state->ready_received = true;
    } else if (packet->kind == MTP_INPUT && packet->interface_id == state->interface_id) {
        struct mtp_touch report;
        if (!(packet->length == 8 && packet->payload[0] == 2) &&
            !mtp_decode_j813_touch(packet, &report))
            return;
    } else {
        return;
    }
    state->phase = J813_TOUCH_READY;
    state->error = J813_TOUCH_NO_ERROR;
}

bool j616c_touch_retry_reset_upload(struct j813_touch_init *state, uint64_t now_ms)
{
    if (state->phase != J813_TOUCH_FAILED || state->error != J813_TOUCH_READY_TIMEOUT ||
        state->pm1_retried || now_ms < state->deadline_ms ||
        now_ms - state->deadline_ms < READY_TIMEOUT_MS)
        return false;
    if (state->reset_upload_retried) {
        // FIFO power method 1 sends one command per transition. A rejected
        // OFF stops the sequence. Only an acknowledged OFF permits ON.
        state->pm1_retried = true;
        state->ready_received = false;
        state->error = J813_TOUCH_NO_ERROR;
        state->phase = J813_TOUCH_OFF_DID;
        return true;
    }
    // Retry with reset asserted before uploading the already mapped HIDF.
    state->reset_upload_retried = true;
    state->retained = true;
    state->ready_received = false;
    state->pending = false;
    state->error = J813_TOUCH_NO_ERROR;
    state->phase = J813_TOUCH_ASSERT_FOR_UPLOAD;
    return true;
}
