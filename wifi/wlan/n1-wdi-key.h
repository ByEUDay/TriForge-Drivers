/* SPDX-License-Identifier: MIT */
#pragma once
#include <stddef.h>
#include <stdint.h>

enum n1_key_operation { N1_KEY_ADD, N1_KEY_DELETE };
enum n1_key_status { N1_KEY_OK, N1_KEY_INVALID, N1_KEY_UNSUPPORTED, N1_KEY_WRONG_PEER };
enum n1_key_type { N1_KEY_PAIRWISE = 1, N1_KEY_GROUP = 2 };
enum n1_key_direction { N1_KEY_RECEIVE = 1, N1_KEY_TRANSMIT = 2, N1_KEY_BOTH = 3 };

struct n1_ccmp_key {
    uint8_t type, direction, is_static, id;
    const uint8_t *key, *receive_sequence;
};

struct n1_key_batch {
    size_t count;
    struct n1_ccmp_key keys[5]; /* One pairwise and four group slots in WPA2-PSK/CCMP. */
};

/* Input starts after WDI_MESSAGE_HEADER. Add views borrow the request's
 * 16-byte CCMP temporal key and 6-byte initial receive PN until completion.
 * Delete views contain no private material. Errors clear the entire output. */
enum n1_key_status n1_wdi_keys(enum n1_key_operation operation, const void *tlvs, size_t bytes,
                                const uint8_t bssid[6], struct n1_key_batch *out);

enum n1_exemption_action { N1_EXEMPT_NONE, N1_EXEMPT_ALWAYS, N1_EXEMPT_WITHOUT_PAIRWISE_KEY };
struct n1_eapol_exemption { uint8_t unicast, multicast; };

/* A successful empty list clears exemptions. Exemptions control encryption
 * of EAPOL traffic only; installing them does not authorize the data port. */
enum n1_key_status n1_wdi_eapol_exemptions(const void *tlvs, size_t bytes,
                                            struct n1_eapol_exemption *out);
