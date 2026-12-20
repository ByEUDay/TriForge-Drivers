/* SPDX-License-Identifier: MIT */
#pragma once
#include "n1-bss.h"
struct n1_data_mailbox;

/* The passive queue owner polls before each TX/RX pair.
 * Tokens bind transfers and disconnects to a single authorized association. */
uint32_t n1_data_guest_link(const struct n1_bss_io *, const uint8_t peer[6]);
size_t n1_data_guest_receive(const struct n1_bss_io *, uint32_t token, const uint8_t station[6],
                             const uint8_t peer[6], uint16_t sequence, uint8_t *native, size_t capacity);
int n1_data_guest_send(const struct n1_bss_io *, uint32_t token, const uint8_t station[6],
                       const uint8_t peer[6], const uint8_t *native, size_t bytes);

/* Direct-mapped host_data mailbox variants. The caller must have mapped the
 * N1_DATA_SHARED arena and verified its magic; token is the same generation
 * returned by n1_data_guest_link. These avoid the four-byte N1_DATA_WINDOW
 * MMIO loop. */
size_t n1_data_guest_receive_shared(struct n1_data_mailbox *, uint32_t token,
                                    const uint8_t station[6], const uint8_t peer[6],
                                    uint16_t sequence, uint8_t *native, size_t capacity);
int n1_data_guest_send_shared(struct n1_data_mailbox *, uint32_t token,
                              const uint8_t station[6], const uint8_t peer[6],
                              const uint8_t *native, size_t length);
