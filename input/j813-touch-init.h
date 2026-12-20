// SPDX-License-Identifier: MIT
#ifndef TRIFORGE_J813_TOUCH_INIT_H
#define TRIFORGE_J813_TOUCH_INIT_H
#include "mtp.h"

struct j813_hidf {
    const uint8_t *data;
    uint32_t length, interface_offset;
};

// HIDF v1 contains a payload offset, length and optional interface byte offset.
// The returned payload borrows the input image.
bool j813_hidf_parse(const uint8_t *image, size_t size, struct j813_hidf *firmware);
bool j813_hidf_copy(const struct j813_hidf *firmware, uint8_t interface_id,
                   uint8_t *dest, size_t capacity);

enum j813_touch_phase {
    J813_TOUCH_INACTIVE,
    J813_TOUCH_ASSERT_FOR_UPLOAD,
    J813_TOUCH_UPLOAD,
    J813_TOUCH_OFF_WILL,
    J813_TOUCH_OFF_ASSERT,
    J813_TOUCH_OFF_DID,
    J813_TOUCH_ON_WILL,
    J813_TOUCH_ON_RELEASE,
    J813_TOUCH_ON_DID,
    J813_TOUCH_WAIT_READY,
    J813_TOUCH_READY,
    J813_TOUCH_FAILED,
};

enum j813_touch_error {
    J813_TOUCH_NO_ERROR,
    J813_TOUCH_REJECTED,
    J813_TOUCH_COMMAND_TIMEOUT,
    J813_TOUCH_AFE_FAILED,
    J813_TOUCH_READY_TIMEOUT,
    J813_TOUCH_PREPARE_FAILED,
    J813_TOUCH_TRANSPORT_FAILED,
};

struct j813_touch_init {
    enum j813_touch_phase phase;
    enum j813_touch_error error;
    uint64_t firmware_dva, deadline_ms, not_before_ms;
    uint32_t firmware_length, device_error;
    uint8_t interface_id, sequence, report_id;
    bool retained, pending, ready_received, reset_upload_retried, pm1_retried;
};

enum j813_touch_action_type {
    J813_TOUCH_SEND,
    J813_TOUCH_ASSERT_AFE,
    J813_TOUCH_RELEASE_AFE,
};

// A SEND is a complete DockChannel frame written as 32-bit FIFO words.
#define J813_TOUCH_MAX_WORDS 9
struct j813_touch_action {
    enum j813_touch_action_type type;
    size_t word_count;
    uint32_t words[J813_TOUCH_MAX_WORDS];
};

// Start once B4 is acknowledged and the caller provides an AFE reset backend
// and a validated HIDF payload in a device-readable DMA buffer. Keep the
// buffer mapped and stable for the transport's lifetime.
bool j813_touch_begin(struct j813_touch_init *state, uint8_t interface_id,
                      bool retained, uint64_t firmware_dva, uint32_t firmware_length);

// The shared communication endpoint must be idle. Allow at least 9 words of
// free FIFO space before calling. Transmit the returned frame contiguously,
// or perform the requested GPIO operation and report its result.
// Also poll while awaiting this module's ACK to enforce its deadline. If a
// send times out, retire the shared sequence before sending another command.
// Use monotonic milliseconds throughout.
bool j813_touch_next(struct j813_touch_init *state, uint64_t now_ms, uint8_t sequence,
                     struct j813_touch_action *action);

void j813_touch_afe_complete(struct j813_touch_init *state, uint64_t now_ms, bool success);

// Feed decoded frames even when there is no outstanding command. Returns true
// if it consumed the ACK, so the transport can retire its shared sequence.
bool j813_touch_receive(struct j813_touch_init *state, uint64_t now_ms,
                        const struct mtp_packet *packet);

/* Once HasChanged has been acknowledged, a valid late notification or input
 * proves that the interface is ready, even after the diagnostic deadline. */
bool j616c_touch_retry_reset_upload(struct j813_touch_init *, uint64_t now_ms);

void j813_touch_receive_after_power_on(struct j813_touch_init *, const struct mtp_packet *);
#endif
