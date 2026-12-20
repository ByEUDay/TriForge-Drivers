/* SPDX-License-Identifier: MIT */
#include "n1-wdi-key.h"

/* WiFiCxModel.xml wire types. Enums occupy four LE bytes regardless of C
 * ABI alignment. EtherType in a privacy exemption is in network order. */
enum {
    PRIVACY_EXEMPTION = 0x48, PEER = 0x4c, KEY_ID = 0x4d, TYPE_INFO = 0x4e,
    RECEIVE_SEQUENCE = 0x4f, CCMP_KEY = 0x50, ADD_KEY = 0x52, DELETE_KEY = 0x53
};

struct span { const uint8_t *data; size_t bytes; };

static uint32_t read_le32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static int read_tlv(struct span *stream, unsigned *tag, struct span *value)
{
    if (stream->bytes < 4)
        return 0;
    const uint8_t *header = stream->data;
    size_t length = header[2] | (size_t)header[3] << 8;
    if (length > stream->bytes - 4)
        return 0;
    *tag = header[0] | (unsigned)header[1] << 8;
    *value = (struct span){header + 4, length};
    stream->data = value->data + length;
    stream->bytes -= 4 + length;
    return 1;
}

static int same_mac(const uint8_t *a, const uint8_t *b)
{
    for (size_t n = 0; n < 6; n++)
        if (a[n] != b[n])
            return 0;
    return 1;
}

static enum n1_key_status read_key(enum n1_key_operation op, struct span fields,
                                    const uint8_t *bssid, struct n1_ccmp_key *out)
{
    static const uint8_t sizes[] = {6, 4, 13, 6, 16};
    const uint8_t *values[sizeof sizes] = {0};
    while (fields.bytes) {
        unsigned tag;
        struct span value;
        if (!read_tlv(&fields, &tag, &value))
            return N1_KEY_INVALID;
        if (tag < PEER || tag > CCMP_KEY)
            return N1_KEY_UNSUPPORTED;
        size_t index = tag - PEER;
        if (values[index] || value.bytes != sizes[index])
            return N1_KEY_INVALID;
        values[index] = value.data;
    }

    const uint8_t *type = values[TYPE_INFO - PEER];
    const uint8_t *peer = values[PEER - PEER], *slot = values[KEY_ID - PEER];
    const uint8_t *key = values[CCMP_KEY - PEER], *sequence = values[RECEIVE_SEQUENCE - PEER];
    if (!type || (!peer && !slot))
        return N1_KEY_INVALID;
    uint32_t algorithm = read_le32(type), direction = read_le32(type + 4);
    uint32_t kind = read_le32(type + 9), id = slot ? read_le32(slot) : 0;
    if (direction < N1_KEY_RECEIVE || direction > N1_KEY_BOTH || type[8] > 1)
        return N1_KEY_INVALID;
    if (algorithm != 4 || (kind != N1_KEY_PAIRWISE && kind != N1_KEY_GROUP))
        return N1_KEY_UNSUPPORTED;
    if ((kind == N1_KEY_PAIRWISE && !peer) || (kind == N1_KEY_GROUP && !slot))
        return N1_KEY_UNSUPPORTED;
    if ((kind == N1_KEY_PAIRWISE && id != 0) || id > 3)
        return N1_KEY_UNSUPPORTED;
    if (peer && !same_mac(peer, bssid))
        return N1_KEY_WRONG_PEER;
    if (op == N1_KEY_ADD ? (!key || !sequence) : (key || sequence))
        return N1_KEY_INVALID;
    *out = (struct n1_ccmp_key){(uint8_t)kind, (uint8_t)direction, type[8], (uint8_t)id, key, sequence};
    return N1_KEY_OK;
}

enum n1_key_status n1_wdi_keys(enum n1_key_operation operation, const void *tlvs, size_t bytes,
                                const uint8_t bssid[6], struct n1_key_batch *out)
{
    static const uint8_t zero_mac[6] = {0};
    struct n1_key_batch batch = {0};
    if (!out)
        return N1_KEY_INVALID;
    *out = batch;
    if (!tlvs || !bytes || (operation != N1_KEY_ADD && operation != N1_KEY_DELETE))
        return N1_KEY_INVALID;
    if (!bssid || (bssid[0] & 1) || same_mac(bssid, zero_mac))
        return N1_KEY_WRONG_PEER;

    unsigned occupied = 0;
    struct span stream = {tlvs, bytes};
    while (stream.bytes) {
        unsigned tag;
        struct span fields;
        if (!read_tlv(&stream, &tag, &fields) || tag != (operation == N1_KEY_ADD ? ADD_KEY : DELETE_KEY))
            return N1_KEY_INVALID;
        struct n1_ccmp_key key;
        enum n1_key_status status = read_key(operation, fields, bssid, &key);
        if (status != N1_KEY_OK)
            return status;
        unsigned bit = key.type == N1_KEY_PAIRWISE ? 16u : 1u << key.id;
        if (occupied & bit)
            return N1_KEY_INVALID;
        occupied |= bit;
        batch.keys[batch.count++] = key;
    }
    *out = batch;
    return N1_KEY_OK;
}

enum n1_key_status n1_wdi_eapol_exemptions(const void *tlvs, size_t bytes,
                                            struct n1_eapol_exemption *out)
{
    struct n1_eapol_exemption rules = {0};
    if (!out)
        return N1_KEY_INVALID;
    *out = rules;
    if (!tlvs && bytes)
        return N1_KEY_INVALID;

    unsigned seen = 0;
    struct span stream = {tlvs, bytes};
    while (stream.bytes) {
        unsigned tag;
        struct span value;
        if (!read_tlv(&stream, &tag, &value) || tag != PRIVACY_EXEMPTION || value.bytes != 10)
            return N1_KEY_INVALID;
        uint32_t action = read_le32(value.data + 2), packets = read_le32(value.data + 6);
        if (action > N1_EXEMPT_WITHOUT_PAIRWISE_KEY || packets < 1 || packets > 3)
            return N1_KEY_INVALID;
        if (value.data[0] != 0x88 || value.data[1] != 0x8e) {
            if (action != N1_EXEMPT_NONE)
                return N1_KEY_UNSUPPORTED;
            continue;
        }
        if (((seen & packets & 1u) && rules.unicast != action) ||
            ((seen & packets & 2u) && rules.multicast != action))
            return N1_KEY_INVALID;
        if (packets & 1u)
            rules.unicast = (uint8_t)action;
        if (packets & 2u)
            rules.multicast = (uint8_t)action;
        seen |= packets;
    }
    *out = rules;
    return N1_KEY_OK;
}
