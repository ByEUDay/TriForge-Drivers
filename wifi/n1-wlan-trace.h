/* SPDX-License-Identifier: MIT */
#pragma once
#include <stdint.h>

#define N1_WLAN_TRACE_VERSION 2
#define N1_WLAN_TRACE_ROWS 32

enum n1_wlan_trace_stage {
    N1_WLAN_REQUEST = 1, N1_WLAN_START, N1_WLAN_UNSUPPORTED, N1_WLAN_COMPLETE,
    N1_WLAN_BUFFER_TOO_SMALL, N1_WLAN_HOST_AUTH, N1_WLAN_KEY_REQUEST, N1_WLAN_HOST_DATA
};

struct n1_wlan_trace_row {
    uint32_t stage, message, status, detail1, detail2;
};

struct n1_wlan_trace {
    uint32_t version, total, scans, connects;
    uint32_t scan[4], connect[7];
    uint32_t scan_result, scan_reports, scan_cache, scan_skipped;
    struct n1_wlan_trace_row rows[N1_WLAN_TRACE_ROWS];
};
