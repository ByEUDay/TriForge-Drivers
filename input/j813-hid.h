// SPDX-License-Identifier: MIT
#ifndef TRIFORGE_J813_HID_H
#define TRIFORGE_J813_HID_H
#include "mtp.h"

enum j813_stm_phase {
    J813_STM_BYPASS,
    J813_STM_DISCOVER,
    J813_STM_ENABLE,
    J813_STM_WAIT_READY,
    J813_STM_READ_ID,
    J813_STM_READ_SERIAL,
    J813_STM_DONE,
    J813_STM_MISSING,
    J813_STM_FAILED,
};

enum j813_stm_error {
    J813_STM_ENABLE_FAILED = 1u << 0,
    J813_STM_READY_TIMEOUT = 1u << 1,
    J813_STM_ID_FAILED = 1u << 2,
    J813_STM_SERIAL_FAILED = 1u << 3,
};

// Zero at startup and on every MTP restart. One FIFO consumer owns this state.
struct j813_hid {
    uint8_t keyboard, trackpad;
    uint16_t pending, enabled;
    uint8_t in_flight, sequence;
    uint16_t rejected;
    uint8_t stm, stm_sequence, stm_report, stm_errors;
    enum j813_stm_phase stm_phase;
    uint64_t stm_deadline_ms;
    bool stm_ready;
    bool raw_touch, tracking;
    uint8_t contact;
    int16_t x, y;
    int residual_x, residual_y;
    bool saw_key, saw_pointer;
};
// Start this bounded discovery only on the J813 cold-start path.
void j813_hid_begin_startup(struct j813_hid *state, uint64_t now_ms);
void j813_hid_tick(struct j813_hid *state, uint64_t now_ms);
bool j813_hid_startup_done(const struct j813_hid *state);
// At most one command may be outstanding. Reserve six FIFO words first.
bool j813_command_next(struct j813_hid *state, uint32_t words[6]);
void j813_command_timeout(struct j813_hid *state);
struct j813_report {
    uint8_t bytes[9]; // Includes the HID report ID.
    uint8_t length;
};
extern const uint8_t j813_hid_descriptor[];
extern const size_t j813_hid_descriptor_size;

// Consume each complete device-to-host FIFO frame, including control events.
// Returns true only when there is a Windows HID input report to submit.
bool j813_hid_receive(struct j813_hid *state, const uint8_t *frame,
                      size_t length, struct j813_report *out);
bool j813_hid_receive_packet(struct j813_hid *state, const struct mtp_packet *packet,
                             struct j813_report *out);
#endif
