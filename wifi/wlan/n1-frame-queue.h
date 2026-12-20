/* SPDX-License-Identifier: MIT */
#pragma once
#include "n1-auth-guest.h"
#include "n1-data-guest.h"

/* Queue access is serialized by the Windows adapter lock. Only the passive
 * worker may consume TX or publish RX. No NET_FRAGMENT survives advance. */
#define N1_FRAME_DEPTH 8u
struct n1_frame {
    uint16_t length;
    uint8_t data[N1_AUTH_NATIVE_MAX];
};
struct n1_frame_queue {
    unsigned head, count;
    struct n1_frame slots[N1_FRAME_DEPTH];
};

static inline struct n1_frame *n1_frame_head(struct n1_frame_queue *q)
{
    return q->count ? &q->slots[q->head] : NULL;
}

static inline struct n1_frame *n1_frame_tail(struct n1_frame_queue *q, int authorized)
{
    if (q->count >= (authorized ? N1_FRAME_DEPTH : 1u)) return NULL;
    return &q->slots[(q->head + q->count) % N1_FRAME_DEPTH];
}

/* Commit only a validated nonempty tail, with the lock held since reserve. */
static inline void n1_frame_commit(struct n1_frame_queue *q, struct n1_frame *tail, uint16_t bytes)
{
    tail->length = bytes;
    q->count++;
}

static inline void n1_frame_pop(struct n1_frame_queue *q)
{
    struct n1_frame *slot = n1_frame_head(q);
    if (!slot) return;
#ifdef _KERNEL_MODE
    RtlSecureZeroMemory(slot->data, slot->length);
#else
    volatile uint8_t *p = slot->data;
    for (unsigned i = 0; i < slot->length; i++) p[i] = 0;
#endif
    slot->length = 0;
    q->head = (q->head + 1) % N1_FRAME_DEPTH;
    q->count--;
}

enum n1_frame_result { N1_FRAME_TX = 1, N1_FRAME_RX = 2 };
enum n1_batch_result { N1_BATCH_STOP, N1_BATCH_IDLE, N1_BATCH_YIELD };

/* The EL2 data mailbox is one frame deep. Only POLL runs its RX and TX
 * engines. Recheck the peer and generation before every transfer, and
 * flush a final TX on a full or time-limited batch before sleeping. */
static inline enum n1_batch_result n1_frame_batch(
    const struct n1_bss_io *io, const uint8_t peer[6], uint32_t token, void *ctx,
    int (*cancelled)(void *), uint64_t (*now)(void *),
    unsigned (*transfer)(void *, const uint8_t[6], uint32_t))
{
    const uint64_t start = now(ctx);
    unsigned moved = 0;
    for (unsigned i = 0; i < N1_FRAME_DEPTH; ++i) {
        if (!token || cancelled(ctx) || n1_data_guest_link(io, peer) != token)
            return N1_BATCH_STOP;
        moved = transfer(ctx, peer, token);
        if (!moved) return i ? N1_BATCH_YIELD : N1_BATCH_IDLE;
        if (now(ctx) - start >= 20000u) break; /* 2 ms in 100 ns units */
    }
    if ((moved & N1_FRAME_TX) && (cancelled(ctx) || n1_data_guest_link(io, peer) != token))
        return N1_BATCH_STOP;
    return N1_BATCH_YIELD;
}
