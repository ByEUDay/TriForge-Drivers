/* SPDX-License-Identifier: MIT */
#pragma once
#include "n1-scan.h"
#include "n1-runtime.h"

struct n1_bss_entry {
    uint16_t length;
    int16_t rssi;
    uint8_t channel;
    uint8_t frame[N1_RUNTIME_BSS_FRAME_MAX];
};

struct n1_bss_cache {
    uint32_t generation, count, dropped, selected;
    struct n1_bss_entry entries[N1_RUNTIME_BSS_MAX];
};

void n1_bss_reset(struct n1_bss_cache *);
void n1_bss_record(struct n1_bss_cache *, const struct n1_scan_result *);
int n1_bss_access(struct n1_bss_cache *, int ready, unsigned word, uint32_t *value, int write);
struct n1_wpa2_network;
int n1_bss_wpa2(const struct n1_bss_entry *, struct n1_wpa2_network *);
int n1_bss_join_target(const struct n1_bss_entry *, int open, struct n1_wpa2_network *);

struct n1_bss_io {
    void *context;
    uint32_t (*read)(void *, unsigned);
    void (*write)(void *, unsigned, uint32_t);
};

/* The caller must serialize the select and read sequence on this device. */
int n1_bss_read(const struct n1_bss_io *, uint32_t generation, unsigned index,
                struct n1_bss_entry *);
