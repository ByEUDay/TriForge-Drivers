/* SPDX-License-Identifier: MIT */
#pragma once
#include "n1-bss.h"

/* Windows uses native 802.11 frames. The N1 mailbox carries Ethernet. */
#define N1_AUTH_NATIVE_MAX (N1_AUTH_FRAME_MAX + 24u)
size_t n1_auth_guest_receive(const struct n1_bss_io *, const uint8_t station[6], const uint8_t peer[6],
                             uint16_t sequence, uint8_t *native, size_t capacity);
/* 1 submitted, 0 mailbox busy, -1 invalid or port closed. */
int n1_auth_guest_send(const struct n1_bss_io *, const uint8_t station[6], const uint8_t peer[6],
                       const uint8_t *native, size_t length);
