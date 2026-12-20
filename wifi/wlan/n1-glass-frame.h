/* SPDX-License-Identifier: MIT
 * Adapted from Aurora Silicon Glass, CentauriWifiRadio's Windows companion
 * AppleCentauriWifi.c (WifiEthToDot11 / WifiDot11ToEth), for the J813 BAR.
 */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

struct n1_glass_tx {
    const uint8_t *destination;
    const uint8_t *type;
    size_t type_and_payload;
};

/* The caller placed the received Ethernet frame at out+18: its EtherType
 * and payload are already in their final positions in the SNAP frame. */
static inline void n1_glass_rx_header(uint8_t *out, const uint8_t bssid[6], uint16_t seq)
{
    uint8_t addresses[12];
    memcpy(addresses, out + 18, sizeof(addresses));
    memset(out, 0, 24);
    out[0] = 8;
    out[1] = 2;
    memcpy(out + 4, addresses, 6);
    memcpy(out + 10, bssid, 6);
    memcpy(out + 16, addresses + 6, 6);
    out[22] = (uint8_t)(seq << 4);
    out[23] = (uint8_t)(seq >> 4);
    const unsigned type = (unsigned)out[30] << 8 | out[31];
    const uint8_t snap[6] = {0xaa, 0xaa, 3, 0, 0,
                              (type == 0x8137 || type == 0x80f3) ? 0xf8 : 0};
    memcpy(out + 24, snap, sizeof(snap));
}

/* Only an outbound, unfragmented MSDU for the current station and BSSID
 * can enter this STA mailbox. Do not forward four-address or A-MSDU data. */
static inline int n1_glass_tx_view(const uint8_t *frame, size_t length,
                                   const uint8_t station[6], const uint8_t bssid[6],
                                   struct n1_glass_tx *view)
{
    if (length < 32 || (frame[0] != 8 && frame[0] != 0x88) ||
        (frame[1] & 0x06) || (frame[22] & 15) || memcmp(frame + 10, station, 6))
        return 0;
    /* The Protected bit (0x40) is expected on post-handshake data.  Glass's
     * WifiDot11ToEth ignores it too: the 802.11 payload is the plaintext
     * Ethernet/SNAP payload and the firmware owns CCMP TX encryption.  Do not
     * drop all protected data frames here (the old 0x46 mask did). */
    const int to_ds = frame[1] & 1;
    if (memcmp(frame + (to_ds ? 4 : 16), bssid, 6)) return 0;
    unsigned header = 24;
    if (frame[0] == 0x88) {
        if (frame[24] & 0x80) return 0;
        header = (frame[1] & 0x80) ? 30 : 26;
    } else if (frame[1] & 0x80) return 0;
    if (length < header + 8) return 0;
    const uint8_t *snap = frame + header;
    const uint8_t prefix[] = {0xaa, 0xaa, 3, 0, 0};
    if (memcmp(snap, prefix, sizeof(prefix)) || (snap[5] != 0 && snap[5] != 0xf8)) return 0;
    view->destination = frame + (to_ds ? 16 : 4);
    view->type = snap + 6;
    view->type_and_payload = length - header - 6;
    return 1;
}
