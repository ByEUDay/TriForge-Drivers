/* SPDX-License-Identifier: MIT */
#include "n1-auth-guest.h"
#include "n1-glass-frame.h"

static int valid_key(const uint8_t *key, size_t length)
{
    if (length < 99 || key[0] < 1 || key[0] > 3 || key[1] != 3 || key[4] != 2)
        return 0;
    size_t body = (unsigned)key[2] << 8 | key[3];
    size_t data = (unsigned)key[97] << 8 | key[98];
    return body + 4 == length && body == 95 + data;
}

size_t n1_auth_guest_receive(const struct n1_bss_io *io, const uint8_t station[6], const uint8_t peer[6],
                             uint16_t sequence, uint8_t *native, size_t capacity)
{
    if (io->read(io->context, N1_AUTH_OPEN) != 1)
        return 0;
    unsigned length = io->read(io->context, N1_AUTH_RX_LENGTH);
    if (length < 113 || length > N1_AUTH_FRAME_MAX || capacity < length + 18)
        return 0;
    /* Reuse the output space for the Ethernet frame until its addresses and
     * EAPOL header have been verified. The payload stays at offset 32. */
    uint8_t *eth = native + 18;
    for (unsigned pos = 0; pos < length; pos += 4) {
        uint32_t word = io->read(io->context, N1_AUTH_RX_DATA + pos / 4);
        for (unsigned i = 0; i < 4 && pos + i < length; i++)
            eth[pos + i] = (uint8_t)(word >> (8 * i));
    }
    if (io->read(io->context, N1_AUTH_OPEN) != 1 ||
        memcmp(eth, station, 6) || memcmp(eth + 6, peer, 6) ||
        eth[12] != 0x88 || eth[13] != 0x8e || !valid_key(eth + 14, length - 14))
        return 0;
    n1_glass_rx_header(native, peer, sequence);
    io->write(io->context, N1_AUTH_RX_ACK, 1);
    return length + 18;
}

int n1_auth_guest_send(const struct n1_bss_io *io, const uint8_t station[6], const uint8_t peer[6],
                       const uint8_t *native, size_t length)
{
    struct n1_glass_tx view;
    if (!n1_glass_tx_view(native, length, station, peer, &view) ||
        memcmp(view.destination, peer, 6) || view.type[0] != 0x88 || view.type[1] != 0x8e)
        return -1;
    const uint8_t *key = view.type + 2;
    size_t key_bytes = view.type_and_payload - 2, bytes = key_bytes + 14;
    if (bytes > N1_AUTH_FRAME_MAX || !valid_key(key, key_bytes) || io->read(io->context, N1_AUTH_OPEN) != 1)
        return -1;
    if (io->read(io->context, N1_AUTH_TX_STATUS) == N1_AUTH_TX_QUEUED)
        return 0;
    io->write(io->context, N1_AUTH_TX_LENGTH, (uint32_t)bytes);
    for (unsigned pos = 0; pos < bytes; pos += 4) {
        uint32_t word = 0;
        for (unsigned i = 0; i < 4 && pos + i < bytes; i++) {
            unsigned n = pos + i;
            uint8_t byte = n < 6 ? peer[n] : n < 12 ? station[n - 6] :
                           view.type[n - 12];
            word |= (uint32_t)byte << (8 * i);
        }
        io->write(io->context, N1_AUTH_TX_DATA + pos / 4, word);
    }
    io->write(io->context, N1_AUTH_TX_COMMIT, 1);
    return io->read(io->context, N1_AUTH_TX_STATUS) == N1_AUTH_TX_QUEUED ? 1 : -1;
}
