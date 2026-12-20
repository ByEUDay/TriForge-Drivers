/* SPDX-License-Identifier: MIT */
#pragma once
#include "n1-station.h"
#include "n1-runtime.h"

#define N1_WDI_TLV_SSID 0x3bu

struct n1_wdi_peer {
    uint8_t bssid[6], channel, open, has_pmkid, pmkid[N1_PMKID_BYTES];
};
enum n1_wdi_connect_result { N1_WDI_CONNECT_OK, N1_WDI_CONNECT_INVALID, N1_WDI_CONNECT_UNSUPPORTED };
/* Select an open or WPA2-PSK/CCMP peer from the candidates supplied by Windows. */
struct n1_wdi_candidates {
    uint8_t ssid[32], ssid_length;
    unsigned count;
    struct n1_wdi_peer entries[N1_RUNTIME_BSS_MAX];
};
enum n1_wdi_connect_result n1_wdi_connect_candidates(const void *tlvs, size_t bytes, struct n1_wdi_candidates *);
struct n1_bss_io;
/* One cache index per Windows preference rank, or UINT8_MAX for an absent peer.
 * Use these indices only while the scan generation is unchanged. */
int n1_wdi_match_cached_peers(const struct n1_wdi_candidates *, const struct n1_bss_io *,
                              uint32_t generation, unsigned count, uint8_t indices[N1_RUNTIME_BSS_MAX],
                              int (*cancelled)(void *), void *context);


/* A failed association has no negotiated PHY or authorized data port. */
#define N1_WDI_FAILED_ASSOC_BYTES 90u
struct n1_bss_entry;
#define N1_WDI_REQUEST_MAX (8u + 32u + N1_JOIN_RSN_MAX)
unsigned n1_wdi_assoc_request(const struct n1_wpa2_network *, const uint8_t *pmkid,
                              uint8_t body[N1_WDI_REQUEST_MAX]);
/* A matching captured beacon/probe response supplies the AP's actual RSN IE.
 * Pass NULL when the selected scan generation is no longer available. */
size_t n1_wdi_associated(const struct n1_wdi_peer *, const struct n1_bss_entry *, int port_authorized, uint16_t port,
                         uint8_t *message, size_t capacity);
size_t n1_wdi_failed_association(const struct n1_wdi_peer *, uint16_t port,
                                 enum n1_station_result result, uint32_t join_detail,
                                 uint8_t *message, size_t capacity);

enum n1_wdi_scan_indication { N1_WDI_BSS_ENTRY_LIST, N1_WDI_SCAN_COMPLETE };
typedef void (*n1_wdi_indicate)(void *, enum n1_wdi_scan_indication, const void *, size_t);

#define N1_WDI_BSS_BUFFER_BYTES (N1_COMMAND_BUFFER_BYTES + 160u)
size_t n1_wdi_encode_bss(const struct n1_scan_result *, uint16_t port, uint8_t *, size_t capacity);
