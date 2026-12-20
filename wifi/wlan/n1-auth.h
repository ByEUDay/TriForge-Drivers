/* SPDX-License-Identifier: MIT */
#pragma once
#include "n1-alpha.h"
#include "n1-runtime.h"

struct n1_auth_exchange {
    struct n1_alpha *alpha;
    uint8_t peer[6], rx[N1_AUTH_FRAME_MAX], tx[N1_AUTH_FRAME_MAX];
    uint8_t rx_armed, saw_key, start_posted, start_pending, start_slot;
    uint8_t m4_pending, m4_completed, m4_slot;
    uint8_t key_tx_pending, key_tx_slot, key_tx_failed, m2_pending;
    uint8_t held_mask, held_slot[2], held_key[2][16];
    uint16_t rx_length, tx_length, written;
    uint8_t tx_status, install_key[16], install_next, install_type, install_slot;
};

void n1_auth_close(struct n1_auth_exchange *);
int n1_auth_receive_mpdu(void *context, const uint8_t *frame, size_t bytes);
int n1_auth_service(struct n1_auth_exchange *, struct n1_alpha *, const uint8_t peer[6]);
uint32_t n1_auth_access(struct n1_auth_exchange *, unsigned word, uint32_t value, int write);
uint32_t n1_auth_live_access(struct n1_auth_exchange *, unsigned word, uint32_t value, int write);

int n1_auth_service_link(struct n1_auth_exchange *, struct n1_alpha *, const uint8_t peer[6], struct n1_station *);

void n1_auth_install(struct n1_auth_exchange *, struct n1_station *, unsigned type,
                     unsigned slot, const uint8_t key[16]);
