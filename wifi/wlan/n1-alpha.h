/* SPDX-License-Identifier: MIT */
#pragma once
#include "n1-ipc.h"
#include "n1-station.h"

struct n1_alpha_io {
    void *context;
    int (*read)(void *, uint32_t, uint32_t *);
    int (*write)(void *, uint32_t, uint32_t);
    void (*clean)(void *, void *, size_t);
    void (*invalidate)(void *, void *, size_t);
    void (*delay_ms)(void *, unsigned);
    int (*cancelled)(void *);
};

struct n1_alpha {
    struct n1_alpha_io io;
    struct n1_ipc_layout ipc;
    uint8_t *context, *window;
    uint8_t station_mac[6];
    uint64_t window_iova;
    uint32_t cr207[N1_CR207_END - N1_CR207_POLLS];
    uint32_t m1_trace[N1_M1_END - N1_M1_RX];
    uint32_t auth_progress;
    uint16_t management_head, command_head, command_cleaned;
    uint32_t management_started_at, ring_settle_started;
    uint8_t ring_settling, rx_publication_pending;
    uint16_t rx_next[5], rx_post[5], data_rx_post, data_rx_tail, data_tx_post, data_tx_tail;
    uint16_t eapol_tx_post, rx_issued;
    uint8_t pending_tx[N1_DATA_TX_SLOTS], pending_eapol[N1_DATA_TX_SLOTS];
    uint8_t control_packet[N1_COMMAND_BUFFER_BYTES];
    uint8_t usable, failed, data_prepared, data_online;
    uint8_t management_pending, data_rings_open, eapol_enabled;
};

typedef void (*n1_alpha_rx)(void *, const uint8_t *, size_t);
typedef void (*n1_alpha_tx_complete)(void *, unsigned slot, int success);

/* Adopt a fresh Alpha IPC context and its zeroed, pinned 16 MiB window. The
 * caller owns the entire device and serializes these calls at passive level.
 * Index and descriptor memory must be DMA-coherent or mapped uncached, since
 * CPU- and device-owned fields can occupy the same cache line. The clean and
 * invalidate callbacks also order memory and doorbell accesses.
 * Keep mappings live until the transport's DMA has been stopped and drained. */
int n1_alpha_start(struct n1_alpha *, const struct n1_alpha_io *, const struct n1_ipc_job *,
                   uint8_t *context, uint8_t *window, uint64_t window_iova,
                   const uint8_t mac[6], struct n1_station *station);
/* Verify a live, unused IPC context handed off by the boot code before
 * opening rings. The owner supplies both mapped ranges and their DMA bases. */
int n1_alpha_adopt(struct n1_alpha *, const struct n1_alpha_io *, uint8_t *context,
                   uint64_t context_iova, uint8_t *window, uint64_t window_iova,
                   const uint8_t mac[6], struct n1_station *station);
/* Return 1 for submitted, 0 for backpressure, -1 for invalid or offline. */
int n1_alpha_send(struct n1_alpha *, const uint8_t *frame, size_t bytes, unsigned *slot);
/* The owner opens this path after confirming host-managed association. STOP
 * closes it with the data path. EAPOL always uses its own TX ring and RX sink. */
int n1_alpha_publish_associated(struct n1_alpha *);
int n1_alpha_set_eapol(struct n1_alpha *, int enabled);
int n1_alpha_send_eapol(struct n1_alpha *, const uint8_t *frame, size_t bytes, unsigned *slot);
/* Frame callbacks must consume their bytes before returning. */
int n1_alpha_service(struct n1_alpha *, n1_alpha_rx rx, n1_alpha_rx eapol_rx,
                     n1_alpha_tx_complete tx, n1_alpha_tx_complete eapol_tx, void *context);
int n1_alpha_service_rx_budget(struct n1_alpha *alpha, n1_alpha_rx rx, n1_alpha_rx eapol_rx,
                               n1_alpha_tx_complete tx, n1_alpha_tx_complete eapol_tx,
                               void *context, unsigned rx_budget);
/* Called by the owner only after DMA has been stopped and drained. */
void n1_alpha_quiesced(struct n1_alpha *);
