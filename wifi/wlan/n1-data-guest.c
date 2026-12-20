/* SPDX-License-Identifier: MIT */
#include "n1-data-guest.h"
#include "n1-data.h"
#include "n1-glass-frame.h"

static uint32_t session_for_peer(const struct n1_bss_io *io, const uint8_t peer[6])
{
    uint32_t token = io->read(io->context, N1_DATA_LEAVE);
    if (!token) return 0;
    uint32_t low = io->read(io->context, N1_DATA_BSSID_LOW);
    uint32_t high = io->read(io->context, N1_DATA_BSSID_HIGH);
    for (unsigned i = 0; i < 4; i++)
        if ((uint8_t)(low >> (8 * i)) != peer[i]) return 0;
    if ((uint8_t)high != peer[4] || (high >> 8) != peer[5]) return 0;
    return token == io->read(io->context, N1_DATA_LEAVE) ? token : 0;
}

uint32_t n1_data_guest_link(const struct n1_bss_io *io, const uint8_t peer[6])
{
    if (io->read(io->context, N1_DATA_POLL) != 1) return 0;
    return session_for_peer(io, peer);
}

/* Keep EAPOL on the authentication port, including tagged EAPOL. */
static int ordinary(const uint8_t *type, size_t bytes)
{
    while (bytes >= 2) {
        unsigned protocol = (unsigned)type[0] << 8 | type[1];
        if (protocol != 0x8100 && protocol != 0x88a8)
            return protocol >= 1536 && protocol != 0x888e;
        if (bytes < 6) return 0;
        type += 4;
        bytes -= 4;
    }
    return 0;
}

size_t n1_data_guest_receive(const struct n1_bss_io *io, uint32_t token, const uint8_t station[6],
                             const uint8_t peer[6], uint16_t sequence, uint8_t *native, size_t capacity)
{
    if (!token) return 0;
    /* An empty mailbox needs no further MMIO reads. Verify the session
     * before touching the first payload word, and again before ACK. */
    uint32_t bytes = io->read(io->context, N1_DATA_RX_LENGTH);
    if (bytes < 14 || bytes > N1_DATA_FRAME_MAX || bytes + 18 > capacity) return 0;
    if (session_for_peer(io, peer) != token) return 0;
    /* The Ethernet payload ends up exactly where the 802.11 payload belongs. */
    uint8_t *eth = native + 18;
    for (unsigned pos = 0; pos < bytes; pos += 4) {
        uint32_t word = io->read(io->context, N1_DATA_WINDOW + pos / 4);
        for (unsigned i = 0; i < 4 && pos + i < bytes; i++)
            eth[pos + i] = (uint8_t)(word >> (8 * i));
    }
    if (io->read(io->context, N1_DATA_LEAVE) != token) return 0;
    io->write(io->context, N1_DATA_RX_ACK, 1);
    if ((!(*eth & 1) && memcmp(eth, station, 6)) || !ordinary(eth + 12, bytes - 12)) return 0;
    n1_glass_rx_header(native, peer, sequence);
    return bytes + 18;
}

int n1_data_guest_send(const struct n1_bss_io *io, uint32_t token, const uint8_t station[6],
                       const uint8_t peer[6], const uint8_t *native, size_t length)
{
    struct n1_glass_tx view;
    if (!token || !n1_glass_tx_view(native, length, station, peer, &view) ||
        view.type_and_payload > N1_DATA_FRAME_MAX - 12 ||
        !ordinary(view.type, view.type_and_payload)) return -1;
    size_t bytes = 12 + view.type_and_payload;
    if (session_for_peer(io, peer) != token) return -1;
    if (io->read(io->context, N1_DATA_TX_STATUS) == N1_MAIL_TX_QUEUED) return 0;
    io->write(io->context, N1_DATA_TX_LENGTH, (uint32_t)bytes);
    for (unsigned pos = 0; pos < bytes; pos += 4) {
        uint32_t word = 0;
        for (unsigned i = 0; i < 4 && pos + i < bytes; i++) {
            unsigned n = pos + i;
            uint8_t b = n < 6 ? view.destination[n] : n < 12 ? station[n - 6] : view.type[n - 12];
            word |= (uint32_t)b << (8 * i);
        }
        io->write(io->context, N1_DATA_WINDOW + pos / 4, word);
    }
    if (io->read(io->context, N1_DATA_LEAVE) != token) return -1;
    io->write(io->context, N1_DATA_TX_COMMIT, 1);
    return io->read(io->context, N1_DATA_TX_STATUS) == N1_MAIL_TX_QUEUED ? 1 : -1;
}


/* Direct-mapped host_data mailbox path.  The EL2 maps the same mailbox
 * memory; no N1_DATA_WINDOW reads or writes happen here.  Keep the token and
 * frame validation identical to the old per-word path. */
size_t n1_data_guest_receive_shared(struct n1_data_mailbox *mail, uint32_t token,
                                    const uint8_t station[6], const uint8_t peer[6],
                                    uint16_t sequence, uint8_t *native, size_t capacity)
{
    uint32_t bytes;

    __sync_synchronize();
    if (!token || mail == NULL ||
        *(volatile uint32_t *)&mail->generation != token)
        return 0;
    bytes = *(volatile uint16_t *)&mail->rx_length;
    if (bytes == 0)
        return 0;
    if (bytes < 14 || bytes > N1_DATA_FRAME_MAX || bytes + 18 > capacity) {
        memset(mail->rx, 0, N1_DATA_FRAME_MAX);
        *(volatile uint16_t *)&mail->rx_length = 0;
        __sync_synchronize();
        return 0;
    }
    memcpy(native + 18, mail->rx, bytes);
    memset(mail->rx, 0, bytes);
    *(volatile uint16_t *)&mail->rx_length = 0;
    __sync_synchronize();
    if (((!(native[18] & 1)) && memcmp(native + 18, station, 6)) ||
        !ordinary(native + 30, bytes - 12))
        return 0;
    n1_glass_rx_header(native, peer, sequence);
    return bytes + 18;
}

int n1_data_guest_send_shared(struct n1_data_mailbox *mail, uint32_t token,
                              const uint8_t station[6], const uint8_t peer[6],
                              const uint8_t *native, size_t length)
{
    struct n1_glass_tx view;
    size_t bytes;

    __sync_synchronize();
    if (mail == NULL || !token || !n1_glass_tx_view(native, length, station, peer, &view) ||
        view.type_and_payload > N1_DATA_FRAME_MAX - 12 ||
        !ordinary(view.type, view.type_and_payload))
        return -1;
    bytes = 12 + view.type_and_payload;
    if (*(volatile uint32_t *)&mail->generation != token)
        return -1;
    if (*(volatile uint8_t *)&mail->tx_status == N1_MAIL_TX_QUEUED)
        return 0;
    memcpy(mail->tx, view.destination, 6);
    memcpy(mail->tx + 6, station, 6);
    memcpy(mail->tx + 12, view.type, view.type_and_payload);
    mail->tx_length = (uint16_t)bytes;
    mail->written = (uint16_t)bytes;
    __sync_synchronize();
    *(volatile uint8_t *)&mail->tx_status = N1_MAIL_TX_QUEUED;
    __sync_synchronize();
    return 1;
}
