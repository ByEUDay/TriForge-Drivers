// SPDX-License-Identifier: MIT
#ifndef J813_RTKIT_H
#define J813_RTKIT_H

#include <stddef.h>
#include <stdint.h>

enum j813_rtkit_phase {
    J813_RTKIT_STOPPED,
    J813_RTKIT_WAIT_HELLO,
    J813_RTKIT_WAIT_MAP,
    J813_RTKIT_WAIT_AP,
    J813_RTKIT_WAIT_IOP,
    J813_RTKIT_READY,
};

enum j813_rtkit_error {
    J813_RTKIT_ERR_STATE = -1,
    J813_RTKIT_ERR_TX = -2,
    J813_RTKIT_ERR_RX = -3,
    J813_RTKIT_ERR_TIMEOUT = -4,
    J813_RTKIT_ERR_VERSION = -5,
    J813_RTKIT_ERR_MESSAGE = -6,
    J813_RTKIT_ERR_BUFFER = -7,
    J813_RTKIT_ERR_CRASH = -8,
};

struct j813_rtkit_buffer {
    uint64_t iova;
    size_t size;
    int fixed;
};

struct j813_rtkit {
    enum j813_rtkit_phase phase;
    int error;
    uint32_t version;
    uint32_t system_endpoints;
    uint32_t iop_state;
    uint32_t last_endpoint;
    uint64_t last_word;
    uint32_t buffer_endpoint;
    uint64_t requested_iova;
    size_t requested_size;
    struct j813_rtkit_buffer crashlog, syslog, ioreport, oslog;
};

struct j813_rtkit_ops {
    // Return 1 for a transfer, 0 for a full/empty mailbox, negative on failure.
    int (*send)(void *ctx, uint64_t word, uint32_t endpoint);
    int (*recv)(void *ctx, uint64_t *word, uint32_t *endpoint);
    void (*wait)(void *ctx, unsigned microseconds);
    // Return positive on success. Validate nonzero requests without changing
    // their address. For zero requests publish a zeroed, device-visible buffer.
    // The caller retains all advertised allocations until the ASC is stopped.
    int (*dma)(void *ctx, uint32_t endpoint, uint64_t requested_iova,
               size_t size, uint64_t *iova);
    // Monotonic microseconds. A wait may round up to a system timer tick.
    uint64_t (*now_us)(void *ctx);
};

// Use a zeroed session once per confirmed cold start, after setting ASC RUN.
// All calls into a session, including its callbacks, must be serialized.
int j813_rtkit_boot(struct j813_rtkit *rt, const struct j813_rtkit_ops *ops, void *ctx);
int j813_rtkit_poll(struct j813_rtkit *rt, const struct j813_rtkit_ops *ops, void *ctx,
                   unsigned budget);

#endif
