/* SPDX-License-Identifier: MIT */
#pragma once
#include <stdbool.h>
#include "n1-scan.h"
#include "n1-runtime.h"

#define N1_JOIN_RSN_MAX (22u + N1_PMKID_BYTES)
static inline unsigned n1_join_rsn(uint8_t rsn[N1_JOIN_RSN_MAX], uint16_t capabilities, const uint8_t *pmkid, bool host_auth)
{
    static const uint8_t base[] = {
        1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 2, 0, 0
    };
    for (unsigned i = 0; i < sizeof(base); i++) rsn[i] = base[i];
    /* Rev 92 host-auth JOIN includes replay capabilities and a PMKID count
     * even on first association. Windows uses this same RSNE in M2. */
    /* The host CCMP path installs data keys only. Match JOIN TLV 316
     * and do not advertise management frame protection on optional-PMF APs. */
    if (host_auth) capabilities = 0x0c;
    rsn[18] = (uint8_t)capabilities;
    rsn[19] = (uint8_t)(capabilities >> 8);
    if (!pmkid) {
        if (!host_auth)
            return sizeof(base);
        rsn[20] = rsn[21] = 0;
        return sizeof(base) + 2;
    }
    rsn[20] = 1;
    rsn[21] = 0;
    for (unsigned i = 0; i < N1_PMKID_BYTES; i++) rsn[22 + i] = pmkid[i];
    return N1_JOIN_RSN_MAX;
}

#define N1_JOIN_PAYLOAD_BYTES 263u

enum n1_station_result {
    N1_STATION_OK, N1_STATION_INVALID, N1_STATION_NOT_READY, N1_STATION_BUSY,
    N1_STATION_CANCELLED, N1_STATION_REJECTED, N1_STATION_TIMEOUT, N1_STATION_TRANSPORT,
    N1_STATION_PENDING, N1_STATION_PROBE_ASSOCIATED,
    N1_STATION_BUSY_AFTER_SCAN_STOP, N1_STATION_BUSY_WITH_SCAN_IDLE, N1_STATION_SCAN_STOP_REFUSED,
    N1_STATION_PROBE_M1_RECEIVED
};

enum n1_station_data { N1_DATA_STOP, N1_DATA_PREPARE_RX, N1_DATA_ENABLE_TX };
enum n1_station_data_result { N1_DATA_FAILED = -1, N1_DATA_READY, N1_DATA_PENDING };

/* Serial, passive-level callers only. submit copies the packet to its own
 * transport buffer. If it contains keys, the transport clears that copy
 * after firmware consumption or after quiescing on reset. receive returns
 * 1 for a packet, 0 for an empty queue, and -1 for a transport failure. The
 * returned packet remains valid until the next receive. */
struct n1_station_io {
    void *context;
    int (*submit)(void *, const uint8_t *, size_t);
    int (*receive)(void *, unsigned *ring, const uint8_t **, size_t *);
    /* Poll queue setup with monotonic time. STOP is immediate and idempotent. */
    enum n1_station_data_result (*data)(void *, enum n1_station_data, uint32_t now_ms);
    void (*delay_ms)(void *, unsigned);
    int (*cancelled)(void *);
    /* Poll for the selected AP's first WPA2 key message. No user data is authorized. */
    int (*poll_m1)(void *, const uint8_t bssid[6]);
};

/* Called with the verified peer while the controlled data port is closed.
 * Return zero while servicing the exchange, or negative on transport failure. */
#define N1_AUTH_TX_REJECTED (-2) /* link failure, leave without resetting transport */
typedef int (*n1_station_auth_poll)(void *, const uint8_t bssid[6]);

typedef void (*n1_station_bss)(void *, const struct n1_scan_result *);

struct n1_station_request {
    uint32_t command, notification;
    uint16_t sequence, status, event_status;
    unsigned ack, notified, disconnected, reply_bit30;
    n1_station_bss report;
    void *report_context;
};

struct n1_station_association {
    uint8_t bssid[6], center_channel, band;
};

struct n1_station {
    struct n1_station_io io;
    struct {
        struct n1_station_request request;
        uint32_t started_at;
        enum n1_station_result stop_reason;
        unsigned phase, chunk;
    } scan;
    struct {
        struct n1_station_request request;
        uint32_t started_at;
        enum n1_station_result result;
        unsigned phase;
        uint32_t rx_post_event;
        n1_station_auth_poll auth_poll;
        int (*auth_mpdu)(void *, const uint8_t *, size_t);
        void *auth_context;
        size_t join_bytes;
        uint8_t target_bssid[6], target_band;
        uint8_t target_ssid[32], target_ssid_length;
        uint8_t probe_only, busy_retries;
        enum n1_station_result after_scan_stop;
        uint16_t probe_reply, probe_event;
        uint8_t join_payload[N1_JOIN_PAYLOAD_BYTES];
    } connection;
    /* Confirmed peer, retained while linked. Band 0 is 2.4 GHz, band 1 is 5 GHz. */
    struct n1_station_association association;
    uint32_t link_generation;
    uint32_t trace_total, trace[N1_JOIN_TRACE_ROWS][3];
    uint16_t key_sequence[2];
    uint32_t key_reply[2];
    uint16_t sequence;
    uint8_t ready, busy, linked, reset_required, host_setup_steps;
};

struct n1_wpa2_network {
    uint8_t bssid[6], channel, ssid_length;
    uint8_t ssid[32];
    const uint8_t *pmk; /* Exactly N1_PMK_BYTES bytes, retained by the caller. */
    uint16_t rsn_capabilities; /* From the AP's beacon or probe response. */
    uint8_t open, has_pmkid, pmkid[N1_PMKID_BYTES];
};

void n1_station_install_key(struct n1_station *, unsigned type, unsigned slot, const uint8_t key[16]);
int n1_station_awaiting_host_peer(const struct n1_station *);
int n1_station_init(struct n1_station *station, const struct n1_station_io *io);
enum n1_station_result n1_station_set_power_save(struct n1_station *, bool enabled);
enum n1_station_result n1_station_start_interface(struct n1_station *, const uint8_t mac[6]);
/* Begin/poll are serialized and do not sleep. Poll with monotonic milliseconds
 * (32-bit wrap is supported). Keep the report context alive until completion. */
enum n1_station_result n1_station_scan_begin(struct n1_station *, n1_station_bss report, void *context);
enum n1_station_result n1_station_scan_poll(struct n1_station *, uint32_t now_ms);
enum n1_station_result n1_station_scan(struct n1_station *, n1_station_bss report, void *context);
/* Begin copies the join parameters. Poll never sleeps and must be driven to
 * completion, including after cancellation, before starting another task. */
enum n1_station_result n1_station_connect_begin(struct n1_station *, const struct n1_wpa2_network *);
/* Probe association and the first WPA2 key message, then leave with the data port closed. */
enum n1_station_result n1_station_probe_begin(struct n1_station *, const struct n1_wpa2_network *);
#define N1_STATION_HOST_AUTH_MS 15000u
enum n1_station_result n1_station_host_begin(struct n1_station *, const struct n1_wpa2_network *,
                                              n1_station_auth_poll, void *context);
enum n1_station_result n1_station_disconnect_begin(struct n1_station *, uint16_t reason, uint32_t now_ms);
enum n1_station_result n1_station_connection_poll(struct n1_station *, uint32_t now_ms);
enum n1_station_result n1_station_connect(struct n1_station *, const struct n1_wpa2_network *);
enum n1_station_result n1_station_disconnect(struct n1_station *, uint16_t reason);
/* Service unsolicited link changes when there is no active command. */
enum n1_station_result n1_station_poll(struct n1_station *);

#define N1_DATA_DESCRIPTOR_BYTES 32u
#define N1_DATA_TX_SLOTS 128u
#define N1_DATA_RX_RING_COUNT 512u
#define N1_DATA_RX_SLOTS (N1_DATA_RX_RING_COUNT - 1u)
#define N1_DATA_TX_BUFFER_BYTES 2048u
#define N1_DATA_RX_BUFFER_BYTES 4096u

struct n1_rx_completion {
    uint16_t cookie, length;
    uint8_t padding, has_offset, frame_valid;
};
struct n1_tx_completion {
    uint8_t first_slot, count, succeeded;
};

/* IOVAs must be inside the caller's pinned Alpha DMA window. */
int n1_tx_descriptor(uint8_t descriptor[N1_DATA_DESCRIPTOR_BYTES], uint64_t iova,
                     size_t length, unsigned slot);
int n1_tx_complete(const uint8_t completion[N1_DATA_DESCRIPTOR_BYTES],
                   unsigned ring, const uint8_t pending[N1_DATA_TX_SLOTS], struct n1_tx_completion *out);
int n1_rx_complete(const uint8_t completion[N1_DATA_DESCRIPTOR_BYTES], struct n1_rx_completion *out);
size_t n1_rx_ethernet(const struct n1_rx_completion *, const uint8_t *buffer, size_t capacity,
                       const uint8_t **frame);
size_t n1_rx_eapol_only(const struct n1_rx_completion *, const uint8_t *buffer, size_t capacity,
                        const uint8_t **frame);
