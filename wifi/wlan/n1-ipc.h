/* SPDX-License-Identifier: MIT */
#pragma once
#include <stddef.h>
#include <stdint.h>

#define N1_IPC_CONTEXT_BYTES 0x8000u
#define N1_IPC_ALPHA_WINDOW_BYTES 0x1000000u
#define N1_IPC_WAIT_MS 2000u
#define N1_CCHI_WORK_BYTES 0x18000u

enum n1_ipc_personality { N1_IPC_CONTROL, N1_IPC_ALPHA };
enum n1_ipc_status {
    N1_IPC_IDLE, N1_IPC_WAIT_READY, N1_IPC_WAIT_ACK, N1_IPC_ONLINE,
    N1_IPC_BAD_BUFFER, N1_IPC_BAD_STAGE, N1_IPC_BAD_STATUS, N1_IPC_IO_ERROR, N1_IPC_TIMEOUT
};

struct n1_ipc_layout {
    uint16_t indices[4];
    uint16_t management_tx, management_rx;
};

struct n1_ipc_io {
    void *context;
    int (*read)(void *context, uint32_t reg, uint32_t *value);
    int (*write)(void *context, uint32_t reg, uint32_t value);
    void (*publish)(void *context);
};

struct n1_ipc_job {
    enum n1_ipc_status status;
    enum n1_ipc_personality personality;
    struct n1_ipc_layout layout;
    const struct n1_ipc_io *io;
    uint64_t context_iova, phase_start;
};

/* The serialized owner of the physical function calls this with an idle job
 * after the firmware reaches OS stage 2. Alpha's zeroed 16 MiB window and the
 * context must already be writable device mappings in that function's DMA
 * domain. The caller keeps them pinned even on error, until DMA is stopped.
 * publish drains CPU writes to the coherent context before the doorbell. */
enum n1_ipc_status n1_ipc_begin(struct n1_ipc_job *job, enum n1_ipc_personality personality,
                               const struct n1_ipc_io *io, uint8_t *context, size_t capacity,
                               uint64_t context_iova, uint64_t alpha_window_iova, uint64_t now_ms);

/* Call from a passive timer or worker with a monotonic millisecond clock. */
enum n1_ipc_status n1_ipc_poll(struct n1_ipc_job *job, uint64_t now_ms);

/* Validate a handed-off Alpha context without writing any registers or shared
 * memory. The new owner must already own the live, isolated DMA window and
 * make the context visible to the CPU. Adopt before opening any Alpha rings. */
enum n1_ipc_status n1_ipc_adopt_alpha(struct n1_ipc_job *job, const struct n1_ipc_io *io,
                                     const volatile uint8_t *context, size_t capacity,
                                     uint64_t context_iova, uint64_t window_iova);

struct n1_cchi_io {
    void *context;
    int (*write)(void *context, uint32_t reg, uint32_t value);
    void (*clean)(void *context, void *address, size_t bytes);
    void (*invalidate)(void *context, void *address, size_t bytes);
    void (*delay)(void *context, unsigned milliseconds);
};

/* Start the Control CCHI queues once after Control IPC. Work is a separate
 * zeroed DMA allocation, kept pinned alongside the IPC context until stop. */
enum n1_ipc_status n1_cchi_start(const struct n1_ipc_job *control, const struct n1_cchi_io *io,
                                 uint8_t *context, uint8_t *work, uint64_t work_iova);
