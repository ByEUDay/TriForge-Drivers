/* SPDX-License-Identifier: MIT */
#pragma once
#include "n1-alpha.h"
#include "n1-runtime.h"

struct n1_data_mailbox {
    uint32_t generation;
    uint8_t station_mac[6], rx[N1_DATA_FRAME_MAX], tx[N1_DATA_FRAME_MAX];
    uint16_t rx_length, tx_length, written;
    uint8_t tx_status;
};

/* Serialized by the Alpha BAR owner. LEAVE writes use n1_data_leave so the
 * owner can drive the resulting asynchronous station command through RESULT. */
uint32_t n1_data_access(struct n1_data_mailbox *, struct n1_station *, struct n1_alpha *,
                        unsigned word, uint32_t value, int write);
enum n1_station_result n1_data_leave(struct n1_data_mailbox *, struct n1_station *,
                                     struct n1_alpha *, uint32_t generation, uint32_t now_ms);
