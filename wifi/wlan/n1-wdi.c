/* SPDX-License-Identifier: MIT */
#include "n1-wdi.h"
#include "n1-bss.h"

enum {
    WDI_HEADER_BYTES = 16, WDI_TLV_BYTES = 4, IEEE80211_HEADER = 24, BEACON_FIXED = 12,
    BSS_ENTRY = 0x08, BSSID = 0x02, BEACON_FRAME = 0x0a, PROBE_RESPONSE_FRAME = 0x09,
    SIGNAL_INFO = 0x0b, CHANNEL_INFO = 0x3a,
    PHY_TYPE_LIST = 0x19, ASSOC_RESULT_PARAMS = 0x2d, ASSOC_REQUEST_FRAME = 0x2e, BEACON_PROBE_RESPONSE = 0x30, ASSOC_RESULT = 0x35,
    CONNECT_PARAMS = 0x33, CONNECT_BSS = 0x34, AUTH = 0x3c, GROUP = 0x3d, PAIRWISE = 0x3e,
    CONNECT_SETTINGS = 0x3f, EXTRA_IES = 0x40, PMKID = 0x9f, ALLOWED = 0xc2, DISALLOWED = 0xc3,
    FT_INITIAL = 0x105, FT_REASSOC = 0x106, UNAVAILABLE_BANDS = 0x200,
};

struct wdi_value { const uint8_t *data; size_t bytes; };
struct connect_params {
    struct wdi_value ssid, auth, group, pairwise, settings, allowed, disallowed, extra, unavailable;
};

static unsigned le16(const uint8_t *p)
{
    return p[0] | (unsigned)p[1] << 8;
}

static uint32_t le32(const uint8_t *p)
{
    return le16(p) | (uint32_t)le16(p + 2) << 16;
}

static int next_value(struct wdi_value *list, unsigned *tag, struct wdi_value *value)
{
    if (list->bytes < WDI_TLV_BYTES)
        return 0;
    size_t bytes = le16(list->data + 2);
    if (bytes > list->bytes - WDI_TLV_BYTES)
        return 0;
    *tag = le16(list->data);
    *value = (struct wdi_value){list->data + WDI_TLV_BYTES, bytes};
    list->data = value->data + bytes;
    list->bytes -= WDI_TLV_BYTES + bytes;
    return 1;
}

static int same_bytes(const uint8_t *a, const uint8_t *b, size_t bytes)
{
    for (size_t i = 0; i < bytes; i++)
        if (a[i] != b[i])
            return 0;
    return 1;
}

static int address_in(struct wdi_value list, const uint8_t *address)
{
    for (; list.bytes >= 6; list.data += 6, list.bytes -= 6)
        if (same_bytes(list.data, address, 6))
            return 1;
    return 0;
}

static int contains_u32(struct wdi_value list, uint32_t value)
{
    for (; list.bytes >= 4; list.data += 4, list.bytes -= 4)
        if (le32(list.data) == value)
            return 1;
    return 0;
}

static int parse_params(struct wdi_value list, struct connect_params *params)
{
    while (list.bytes) {
        unsigned tag;
        struct wdi_value value;
        if (!next_value(&list, &tag, &value))
            return 0;
        struct wdi_value *field;
        switch (tag) {
        case N1_WDI_TLV_SSID: field = &params->ssid; break;
        case AUTH: field = &params->auth; break;
        case GROUP: field = &params->group; break;
        case PAIRWISE: field = &params->pairwise; break;
        case CONNECT_SETTINGS: field = &params->settings; break;
        case ALLOWED: field = &params->allowed; break;
        case DISALLOWED: field = &params->disallowed; break;
        case EXTRA_IES: field = &params->extra; break;
        case UNAVAILABLE_BANDS: field = &params->unavailable; break;
        default: continue;
        }
        if (field->data)
            return 0;
        *field = value;
    }
    return params->ssid.bytes && params->ssid.bytes <= 32 &&
           params->auth.bytes && !(params->auth.bytes % 4) &&
           params->group.bytes && !(params->group.bytes % 4) &&
           params->pairwise.bytes && !(params->pairwise.bytes % 4) &&
           params->settings.bytes >= 5 &&
           !(params->allowed.bytes % 6) && !(params->disallowed.bytes % 6) &&
           !(params->unavailable.bytes % 4);
}

static int parse_peer(struct wdi_value list, struct wdi_value unavailable_bands, struct n1_wdi_peer *peer)
{
    struct wdi_value bssid = {0}, channel = {0}, pmkid = {0};
    int required_extra = 0;
    while (list.bytes) {
        unsigned tag;
        struct wdi_value value;
        if (!next_value(&list, &tag, &value))
            return -1;
        if (tag == BSSID) {
            if (bssid.data || value.bytes != 6)
                return -1;
            bssid = value;
        }
        if (tag == CHANNEL_INFO) {
            if (channel.data || value.bytes != 8)
                return -1;
            channel = value;
        }
        if (tag == PMKID) {
            if (pmkid.data || value.bytes != N1_PMKID_BYTES)
                return -1;
            pmkid = value;
        }
        if ((tag == EXTRA_IES || tag == FT_INITIAL || tag == FT_REASSOC) && value.bytes)
            required_extra = 1;
    }
    if (!bssid.data || !channel.data)
        return -1;
    uint32_t number = le32(channel.data), band = le32(channel.data + 4);
    if (required_extra || !number || number > 165 ||
        band != (number <= 14 ? 1u : 2u) || contains_u32(unavailable_bands, band) || (bssid.data[0] & 1))
        return 0;
    for (unsigned i = 0; i < 6; i++)
        peer->bssid[i] = bssid.data[i];
    peer->channel = number;
    if (pmkid.data) {
        peer->has_pmkid = 1;
        for (unsigned i = 0; i < N1_PMKID_BYTES; i++)
            peer->pmkid[i] = pmkid.data[i];
    }
    return 1;
}

enum n1_wdi_connect_result n1_wdi_connect_candidates(const void *tlvs, size_t bytes, struct n1_wdi_candidates *peers)
{
    peers->count = 0;
    struct wdi_value list = {tlvs, bytes}, fields = {0};
    while (list.bytes) {
        unsigned tag;
        struct wdi_value value;
        if (!next_value(&list, &tag, &value))
            return N1_WDI_CONNECT_INVALID;
        if (tag == CONNECT_PARAMS) {
            if (fields.data)
                return N1_WDI_CONNECT_INVALID;
            fields = value;
        }
    }
    struct connect_params params = {0};
    if (!parse_params(fields, &params))
        return N1_WDI_CONNECT_INVALID;
    const uint8_t *settings = params.settings.data;
    int open = params.auth.bytes == 4 && le32(params.auth.data) == 1 &&
               params.group.bytes == 4 && le32(params.group.data) == 0 &&
               params.pairwise.bytes == 4 && le32(params.pairwise.data) == 0;
    if (settings[0] || settings[1] || settings[3] || settings[4] || params.extra.bytes ||
        contains_u32(params.unavailable, UINT32_MAX) ||
        (!open && (!contains_u32(params.auth, 7) || !contains_u32(params.group, 4) ||
                   !contains_u32(params.pairwise, 4))))
        return N1_WDI_CONNECT_UNSUPPORTED;

    const uint8_t any[] = {255, 255, 255, 255, 255, 255};
    peers->ssid_length = (uint8_t)params.ssid.bytes;
    for (unsigned i = 0; i < peers->ssid_length; i++)
        peers->ssid[i] = params.ssid.data[i];
    list = (struct wdi_value){tlvs, bytes};
    while (list.bytes) {
        unsigned tag;
        struct wdi_value value;
        if (!next_value(&list, &tag, &value))
            return N1_WDI_CONNECT_INVALID;
        if (tag != CONNECT_BSS)
            continue;
        struct n1_wdi_peer peer = {.open = open};
        int parsed = parse_peer(value, params.unavailable, &peer);
        if (parsed < 0)
            return N1_WDI_CONNECT_INVALID;
        if (!parsed || (open && peer.has_pmkid) || address_in(params.disallowed, peer.bssid) ||
            (params.allowed.bytes && !address_in(params.allowed, any) &&
             !address_in(params.allowed, peer.bssid)))
            continue;
        unsigned i = 0;
        while (i < peers->count && !(peers->entries[i].channel == peer.channel &&
               same_bytes(peers->entries[i].bssid, peer.bssid, 6)))
            i++;
        if (i == peers->count && peers->count < N1_RUNTIME_BSS_MAX)
            peers->entries[peers->count++] = peer;
    }
    return peers->count ? N1_WDI_CONNECT_OK : N1_WDI_CONNECT_UNSUPPORTED;
}

int n1_wdi_match_cached_peers(const struct n1_wdi_candidates *peers, const struct n1_bss_io *io,
                              uint32_t generation, unsigned count, uint8_t indices[N1_RUNTIME_BSS_MAX],
                              int (*cancelled)(void *), void *context)
{
    _Static_assert(N1_RUNTIME_BSS_MAX <= UINT8_MAX, "cache index must fit in one byte");
    if (count > N1_RUNTIME_BSS_MAX || peers->count > N1_RUNTIME_BSS_MAX)
        return 0;
    for (unsigned rank = 0; rank < peers->count; rank++)
        indices[rank] = UINT8_MAX;
    unsigned matched = 0;
    for (unsigned index = 0; index < count && matched < peers->count; index++) {
        if (cancelled && cancelled(context))
            return 0;
        io->write(io->context, N1_RUNTIME_BSS_SELECT, index);
        uint32_t low = io->read(io->context, N1_RUNTIME_BSS_DATA + 4);
        uint32_t high = io->read(io->context, N1_RUNTIME_BSS_DATA + 5) & 0xffff;
        for (unsigned rank = 0; rank < peers->count; rank++) {
            const struct n1_wdi_peer *candidate = &peers->entries[rank];
            if (indices[rank] != UINT8_MAX || le32(candidate->bssid) != low ||
                le16(candidate->bssid + 4) != high)
                continue;
            struct n1_bss_entry entry;
            struct n1_wpa2_network network;
            if (!n1_bss_read(io, generation, index, &entry) || !n1_bss_join_target(&entry, candidate->open, &network) ||
                !same_bytes(network.bssid, candidate->bssid, 6) || network.channel != candidate->channel ||
                network.ssid_length != peers->ssid_length || !same_bytes(network.ssid, peers->ssid, peers->ssid_length))
                continue;
            indices[rank] = (uint8_t)index;
            matched++;
            break;
        }
    }
    return matched && io->read(io->context, N1_RUNTIME_BSS_GENERATION) == generation;
}

static void put(uint8_t *p, unsigned bytes, uint32_t value)
{
    for (unsigned i = 0; i < bytes; i++)
        p[i] = (uint8_t)(value >> (8 * i));
}

static void header(uint8_t *p, uint16_t port, uint32_t transaction, uint32_t status)
{
    put(p, 4, port);
    put(p + 4, 4, status);
    put(p + 8, 4, transaction);
    put(p + 12, 4, 0);
}

static uint8_t *tlv(uint8_t *p, unsigned tag, unsigned length)
{
    put(p, 2, tag);
    put(p + 2, 2, length);
    return p + WDI_TLV_BYTES;
}

/* Encode the association request body for the same host-auth JOIN recipe. */
unsigned n1_wdi_assoc_request(const struct n1_wpa2_network *network,
                              const uint8_t *pmkid, uint8_t body[N1_WDI_REQUEST_MAX])
{
    put(body, 2, 0x11);
    put(body + 2, 2, 1);
    body[4] = 0;
    body[5] = network->ssid_length;
    for (unsigned i = 0; i < network->ssid_length; i++)
        body[6 + i] = network->ssid[i];
    uint8_t *ie = body + 6 + network->ssid_length;
    ie[0] = 48;
    ie[1] = (uint8_t)n1_join_rsn(ie + 2, network->rsn_capabilities, pmkid, true);
    return 8 + network->ssid_length + ie[1];
}

static size_t association_result(int associated, const struct n1_wdi_peer *peer,
                                 const struct n1_bss_entry *beacon, int port_authorized, uint16_t port,
                                 enum n1_station_result result, uint32_t join_detail,
                                 uint8_t *message, size_t capacity)
{
    const unsigned params_bytes = 48, phy_bytes = 4;
    unsigned beacon_bytes = 0, request_bytes = 0;
    struct n1_wpa2_network network;
    uint8_t request[N1_WDI_REQUEST_MAX];
    if (beacon) {
        if (!peer || !n1_bss_join_target(beacon, peer->open, &network) || network.channel != peer->channel ||
            !same_bytes(network.bssid, peer->bssid, 6))
            return 0;
        beacon_bytes = beacon->length - IEEE80211_HEADER;
        if (associated && !peer->open && !port_authorized) {
            request_bytes = n1_wdi_assoc_request(&network, peer->has_pmkid ? peer->pmkid : NULL, request);
        }
    }
    const unsigned payload_bytes = 3 * WDI_TLV_BYTES + 6 + params_bytes + phy_bytes +
                                   (beacon_bytes ? WDI_TLV_BYTES + beacon_bytes : 0) +
                                   (request_bytes ? WDI_TLV_BYTES + request_bytes : 0);
    const unsigned total = WDI_HEADER_BYTES + WDI_TLV_BYTES + payload_bytes;
    if (!peer || !message || capacity < total || port == UINT16_MAX)
        return 0;
    header(message, port, 0, 0);
    uint8_t *entry = tlv(message + WDI_HEADER_BYTES, ASSOC_RESULT, payload_bytes);
    uint8_t *address = tlv(entry, BSSID, 6);
    for (unsigned i = 0; i < 6; i++)
        address[i] = peer->bssid[i];
    uint8_t *params = tlv(address + 6, ASSOC_RESULT_PARAMS, params_bytes);
    for (unsigned i = 0; i < params_bytes; i++)
        params[i] = 0;
    /* The probe leaves even when association succeeds. Never authorize a
     * disconnected port, or report the firmware command status as an AP reply. */
    if (associated) {
        put(params + 9, 4, peer->open ? 1 : 7);  /* Open system / RSNA-PSK */
        put(params + 13, 4, peer->open ? 0 : 4);
        put(params + 17, 4, peer->open ? 0 : 4);
        params[26] = !!port_authorized;
    } else {
        put(params, 4, (result == N1_STATION_PROBE_ASSOCIATED || result == N1_STATION_PROBE_M1_RECEIVED) ? 7u : 1u);
        /* In a rejected JOIN completion, firmware encodes the AP's
         * authentication/association status as 100 + the 802.11 status. */
        const unsigned event = join_detail >> 16;
        if (result == N1_STATION_REJECTED && (uint16_t)join_detail == 0 && event > 100 && event < 300)
            put(params + 4, 4, event - 100);
    }
    put(params + 28, 4, 3); /* WDI_DS_UNKNOWN */
    put(params + 36, 4, peer->channel <= 14 ? 1u : 2u);
    put(params + 40, 4, ((uint32_t)result << 16) | (uint16_t)join_detail); /* IHV status */
    uint8_t *next = params + params_bytes;
    if (beacon_bytes) {
        uint8_t *body = tlv(next, BEACON_PROBE_RESPONSE, beacon_bytes);
        for (unsigned i = 0; i < beacon_bytes; i++)
            body[i] = beacon->frame[IEEE80211_HEADER + i];
        next = body + beacon_bytes;
    }
    if (request_bytes) {
        uint8_t *body = tlv(next, ASSOC_REQUEST_FRAME, request_bytes);
        for (unsigned i = 0; i < request_bytes; i++) body[i] = request[i];
        next = body + request_bytes;
    }
    put(tlv(next, PHY_TYPE_LIST, phy_bytes), phy_bytes, 0); /* PHY unknown */
    return total;
}

size_t n1_wdi_failed_association(const struct n1_wdi_peer *peer, uint16_t port,
                                 enum n1_station_result result, uint32_t join_detail,
                                 uint8_t *message, size_t capacity)
{
    return association_result(0, peer, NULL, 0, port, result, join_detail, message, capacity);
}

size_t n1_wdi_associated(const struct n1_wdi_peer *peer, const struct n1_bss_entry *beacon,
                         int port_authorized, uint16_t port, uint8_t *message, size_t capacity)
{
    return association_result(1, peer, beacon, port_authorized, port, N1_STATION_OK, 0, message, capacity);
}

size_t n1_wdi_encode_bss(const struct n1_scan_result *result, uint16_t port,
                          uint8_t *indication, size_t capacity)
{
    if (!result || !result->frame || !indication || port == UINT16_MAX ||
        result->frame_length < IEEE80211_HEADER + BEACON_FIXED || result->frame_length > N1_COMMAND_BUFFER_BYTES)
        return 0;
    unsigned type = result->frame[0] & 0xfc;
    if (type != 0x80 && type != 0x50)
        return 0;
    unsigned body_bytes = (unsigned)result->frame_length - IEEE80211_HEADER;
    unsigned entry_bytes = (4 * WDI_TLV_BYTES) + 6 + 8 + 8 + body_bytes;
    unsigned total = WDI_HEADER_BYTES + WDI_TLV_BYTES + entry_bytes;
    if (capacity < total)
        return 0;
    header(indication, port, 0, 0);
    uint8_t *p = tlv(indication + WDI_HEADER_BYTES, BSS_ENTRY, entry_bytes);
    p = tlv(p, BSSID, 6);
    for (unsigned i = 0; i < 6; i++) p[i] = result->bssid[i];
    p = tlv(p + 6, type == 0x80 ? BEACON_FRAME : PROBE_RESPONSE_FRAME, body_bytes);
    for (unsigned i = 0; i < body_bytes; i++) p[i] = result->frame[IEEE80211_HEADER + i];
    p = tlv(p + body_bytes, SIGNAL_INFO, 8);
    int quality = (result->rssi_dbm + 100) * 2;
    quality = quality < 0 ? 0 : quality > 100 ? 100 : quality;
    put(p, 4, (uint32_t)(int32_t)result->rssi_dbm);
    put(p + 4, 4, (unsigned)quality);
    p = tlv(p + 8, CHANNEL_INFO, 8);
    put(p, 4, result->channel);
    put(p + 4, 4, result->channel <= 14 ? 1 : 2); /* WDI_BAND_ID_2400 / WDI_BAND_ID_5000 */
    return total;
}
