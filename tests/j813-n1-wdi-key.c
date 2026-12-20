/* SPDX-License-Identifier: MIT */
#include "n1-wdi-key.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static const uint8_t peer[6] = {2, 3, 4, 5, 6, 7};
static const uint8_t ptk[] = {
    0x52, 0, 57, 0,
    0x4c, 0, 6, 0, 2, 3, 4, 5, 6, 7,
    0x4e, 0, 13, 0, 4, 0, 0, 0, 3, 0, 0, 0, 0, 1, 0, 0, 0,
    0x4f, 0, 6, 0, 1, 2, 3, 4, 5, 6,
    0x50, 0, 16, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15
};
static const uint8_t gtk[] = {
    0x52, 0, 55, 0,
    0x50, 0, 16, 0, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0,
    0x4f, 0, 6, 0, 6, 5, 4, 3, 2, 1,
    0x4e, 0, 13, 0, 4, 0, 0, 0, 1, 0, 0, 0, 1, 2, 0, 0, 0,
    0x4d, 0, 4, 0, 2, 0, 0, 0
};
static const uint8_t delgtk[] = {
    0x53, 0, 25, 0,
    0x4e, 0, 13, 0, 4, 0, 0, 0, 1, 0, 0, 0, 1, 2, 0, 0, 0,
    0x4d, 0, 4, 0, 2, 0, 0, 0
};

static void failed(enum n1_key_operation op, const uint8_t *bytes, size_t count,
                   enum n1_key_status expected)
{
    struct n1_key_batch batch;
    memset(&batch, 0x77, sizeof batch);
    assert(n1_wdi_keys(op, bytes, count, peer, &batch) == expected);
    assert(batch.count == 0);
    for (size_t i = 0; i < 5; i++)
        assert(!batch.keys[i].key && !batch.keys[i].receive_sequence);
}

static void check_keys(void)
{
    uint8_t data[320];
    struct n1_key_batch batch;
    memcpy(data + 1, ptk, sizeof ptk); /* Intentionally unaligned buffers. */
    memcpy(data + 1 + sizeof ptk, gtk, sizeof gtk);
    assert(n1_wdi_keys(N1_KEY_ADD, data + 1, sizeof ptk + sizeof gtk, peer, &batch) == N1_KEY_OK);
    assert(batch.count == 2 && batch.keys[0].type == N1_KEY_PAIRWISE && batch.keys[0].id == 0);
    assert(!batch.keys[0].is_static && batch.keys[0].direction == N1_KEY_BOTH);
    assert(batch.keys[0].key == data + 1 + sizeof ptk - 16);
    assert(memcmp(batch.keys[0].receive_sequence, "\1\2\3\4\5\6", 6) == 0);
    assert(batch.keys[1].type == N1_KEY_GROUP && batch.keys[1].id == 2 && batch.keys[1].is_static);
    assert(batch.keys[1].direction == N1_KEY_RECEIVE && batch.keys[1].key[0] == 15);

    assert(n1_wdi_keys(N1_KEY_DELETE, delgtk, sizeof delgtk, peer, &batch) == N1_KEY_OK);
    assert(batch.count == 1 && !batch.keys[0].key && !batch.keys[0].receive_sequence);
    failed(N1_KEY_DELETE, gtk, sizeof gtk, N1_KEY_INVALID);
    memcpy(data, gtk, sizeof gtk);
    data[0] = 0x53;
    failed(N1_KEY_DELETE, data, sizeof gtk, N1_KEY_INVALID);
    for (size_t n = 0; n < sizeof ptk; n++)
        failed(N1_KEY_ADD, ptk, n, N1_KEY_INVALID);

    memcpy(data, ptk, sizeof ptk);
    data[8] ^= 2;
    failed(N1_KEY_ADD, data, sizeof ptk, N1_KEY_WRONG_PEER);
    data[8] ^= 2;
    data[19] = 1; /* The whole LE32 cipher enum must match CCMP. */
    failed(N1_KEY_ADD, data, sizeof ptk, N1_KEY_UNSUPPORTED);
    data[19] = 0;
    data[23] = 1;
    failed(N1_KEY_ADD, data, sizeof ptk, N1_KEY_INVALID);
    data[23] = 0;
    data[26] = 2;
    failed(N1_KEY_ADD, data, sizeof ptk, N1_KEY_INVALID);
    data[26] = 0;
    data[31] = 0x51; /* A different cipher's private TLV. */
    failed(N1_KEY_ADD, data, sizeof ptk, N1_KEY_UNSUPPORTED);
    data[31] = 0x4c; /* Duplicate peer; also drops receive PN. */
    failed(N1_KEY_ADD, data, sizeof ptk, N1_KEY_INVALID);
    memcpy(data, ptk, 31);
    memcpy(data + 31, ptk + 41, sizeof ptk - 41);
    data[2] -= 10;
    failed(N1_KEY_ADD, data, sizeof ptk - 10, N1_KEY_INVALID);
    memcpy(data, ptk, sizeof ptk);
    memcpy(data + sizeof ptk, ptk, sizeof ptk);
    failed(N1_KEY_ADD, data, 2 * sizeof ptk, N1_KEY_INVALID);

    size_t n = sizeof ptk;
    for (unsigned i = 0; i < 4; i++) {
        memcpy(data + n, gtk, sizeof gtk);
        data[n + sizeof gtk - 4] = (uint8_t)i;
        n += sizeof gtk;
    }
    assert(n1_wdi_keys(N1_KEY_ADD, data, n, peer, &batch) == N1_KEY_OK && batch.count == 5);
    data[n - 4] = 4;
    failed(N1_KEY_ADD, data, n, N1_KEY_UNSUPPORTED);
    const uint8_t zero_peer[6] = {0};
    assert(n1_wdi_keys(N1_KEY_ADD, data, n, zero_peer, &batch) == N1_KEY_WRONG_PEER);
    assert(batch.count == 0);
}

static void check_exemptions(void)
{
    uint8_t rules[] = {
        0x48, 0, 10, 0, 0x88, 0x8e, 2, 0, 0, 0, 1, 0, 0, 0,
        0x48, 0, 10, 0, 0x88, 0x8e, 1, 0, 0, 0, 2, 0, 0, 0
    };
    struct n1_eapol_exemption out;
    assert(n1_wdi_eapol_exemptions(rules, sizeof rules, &out) == N1_KEY_OK);
    assert(out.unicast == N1_EXEMPT_WITHOUT_PAIRWISE_KEY && out.multicast == N1_EXEMPT_ALWAYS);
    rules[24] = 3; /* Overlapping unicast with a different exemption action. */
    assert(n1_wdi_eapol_exemptions(rules, sizeof rules, &out) == N1_KEY_INVALID);
    assert(!out.unicast && !out.multicast);
    rules[20] = 2;
    assert(n1_wdi_eapol_exemptions(rules, sizeof rules, &out) == N1_KEY_OK);
    assert(out.unicast == N1_EXEMPT_WITHOUT_PAIRWISE_KEY && out.multicast == out.unicast);
    rules[18] = 0x08; rules[19] = 0x00;
    assert(n1_wdi_eapol_exemptions(rules, sizeof rules, &out) == N1_KEY_UNSUPPORTED);
    assert(!out.unicast && !out.multicast);
    rules[20] = 0; /* Non-EAPOL explicit no exemption is representable. */
    assert(n1_wdi_eapol_exemptions(rules, sizeof rules, &out) == N1_KEY_OK);
    assert(out.unicast == N1_EXEMPT_WITHOUT_PAIRWISE_KEY && !out.multicast);
    for (size_t n = 1; n < 14; n++)
        assert(n1_wdi_eapol_exemptions(rules, n, &out) == N1_KEY_INVALID);
    assert(n1_wdi_eapol_exemptions(NULL, 0, &out) == N1_KEY_OK && !out.unicast && !out.multicast);
}

int main(void)
{
    check_keys();
    check_exemptions();
    puts("WiFiCx WPA2 CCMP key and privacy-exemption replay passed");
    return 0;
}
