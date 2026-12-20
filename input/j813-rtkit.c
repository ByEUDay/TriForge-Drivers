// SPDX-License-Identifier: MIT
#include "j813-rtkit.h"

// T8142 starts the system endpoints and acknowledges AP ON before the
// coprocessor finishes coming online. DockChannel reports travel separately.
enum {
    EP_MGMT = 0, EP_CRASHLOG = 1, EP_SYSLOG = 2, EP_DEBUG = 3, EP_IOREPORT = 4,
    EP_OSLOG = 8, EP_TRACEKIT = 10,
    MGMT_HELLO = 1, MGMT_HELLO_REPLY = 2, MGMT_START_EP = 5, MGMT_IOP_POWER = 6,
    MGMT_IOP_ACK = 7, MGMT_EPMAP = 8, MGMT_AP_POWER = 11,
    POWER_ON = 0x20, POWER_INIT = 0x220,
    SYS_BUFFER = 1, SYSLOG_LOG = 5, IOREPORT_ACK1 = 8, IOREPORT_ACK2 = 12,
    OSLOG_BUFFER = 1,
    MIN_VERSION = 11, MAX_VERSION = 12,
    WAIT_US = 1000,
    TX_TIMEOUT_US = 20000,
    BOOT_TIMEOUT_US = 4000000,
    BOOT_MAX_MESSAGES = 1024,
};

#define TYPE_SHIFT 52
#define TYPE(t) ((uint64_t)(t) << TYPE_SHIFT)
#define EPMAP_LAST (1ULL << 51)
#define IOVA_MASK ((1ULL << 44) - 1)
#define OSLOG_IOVA_MASK ((1ULL << 36) - 1)
#define OSLOG_SIZE_MASK ((1ULL << 20) - 1)

static int send_word(const struct j813_rtkit_ops *ops, void *ctx,
                     uint64_t word, uint32_t endpoint, uint64_t deadline)
{
    uint64_t tx_deadline = ops->now_us(ctx) + TX_TIMEOUT_US;
    if (tx_deadline > deadline)
        tx_deadline = deadline;
    for (uint64_t now = ops->now_us(ctx); now < tx_deadline; now = ops->now_us(ctx)) {
        int result = ops->send(ctx, word, endpoint);
        if (result > 0)
            return 0;
        if (result < 0)
            break;
        uint64_t remain = tx_deadline - now;
        ops->wait(ctx, remain < WAIT_US ? (unsigned)remain : WAIT_US);
    }
    return J813_RTKIT_ERR_TX;
}

static int buffer_request(struct j813_rtkit *rt, const struct j813_rtkit_ops *ops, void *ctx,
                          struct j813_rtkit_buffer *buffer, uint64_t word, uint32_t endpoint,
                          uint64_t deadline)
{
    int oslog = endpoint == EP_OSLOG;
    uint64_t requested = oslog ? (word & OSLOG_IOVA_MASK) << 12 : word & IOVA_MASK;
    size_t size = oslog ? (word >> 36) & OSLOG_SIZE_MASK : ((word >> 44) & 0xff) << 12;
    rt->buffer_endpoint = endpoint;
    rt->requested_iova = requested;
    rt->requested_size = size;
    if (!size)
        return J813_RTKIT_ERR_BUFFER;

    if (buffer->size) {
        if (buffer->size != size || buffer->fixed != (requested != 0) ||
            (requested && requested != buffer->iova))
            return J813_RTKIT_ERR_BUFFER;
    } else {
        uint64_t iova = 0;
        if (ops->dma(ctx, endpoint, requested, size, &iova) <= 0 ||
            !iova || iova > IOVA_MASK || size - 1 > IOVA_MASK - iova ||
            (requested && requested != iova) || (oslog && (iova & 0xfff)))
            return J813_RTKIT_ERR_BUFFER;
        buffer->iova = iova;
        buffer->size = size;
        buffer->fixed = requested != 0;
    }

    // A buffer supplied by the IOP stays in place, with no host reply.
    if (buffer->fixed)
        return 0;
    uint64_t reply = oslog
        ? ((uint64_t)OSLOG_BUFFER << 56) | ((uint64_t)size << 36) | (buffer->iova >> 12)
        : TYPE(SYS_BUFFER) | ((uint64_t)(size >> 12) << 44) | buffer->iova;
    return send_word(ops, ctx, reply, endpoint, deadline);
}

static int system_message(struct j813_rtkit *rt, const struct j813_rtkit_ops *ops, void *ctx,
                          uint64_t word, uint32_t endpoint, uint64_t deadline)
{
    unsigned type = (word >> TYPE_SHIFT) & 0xff;
    struct j813_rtkit_buffer *buffer;
    switch (endpoint) {
    case EP_CRASHLOG:
        if (type != SYS_BUFFER)
            return 0;
        if (!(rt->system_endpoints & (1u << EP_CRASHLOG)) || rt->crashlog.size)
            return J813_RTKIT_ERR_CRASH;
        buffer = &rt->crashlog;
        break;
    case EP_SYSLOG:
        if (type == SYSLOG_LOG)
            return send_word(ops, ctx, word, endpoint, deadline);
        buffer = &rt->syslog;
        break;
    case EP_IOREPORT:
        if (type == IOREPORT_ACK1 || type == IOREPORT_ACK2)
            return send_word(ops, ctx, word, endpoint, deadline);
        buffer = &rt->ioreport;
        break;
    case EP_OSLOG:
        // T8142 cold RTKit sessions do not echo OSLOG counters.
        type = word >> 56;
        buffer = &rt->oslog;
        break;
    default:
        return 0;
    }
    return type == SYS_BUFFER ? buffer_request(rt, ops, ctx, buffer, word, endpoint, deadline) : 0;
}

static int endpoint_map(struct j813_rtkit *rt, const struct j813_rtkit_ops *ops, void *ctx,
                        uint64_t word, uint64_t deadline)
{
    if (rt->phase != J813_RTKIT_WAIT_MAP)
        return J813_RTKIT_ERR_MESSAGE;
    uint64_t part = word & (7ULL << 32);
    int last = (word & EPMAP_LAST) != 0;
    if (!part)
        rt->system_endpoints |= (uint32_t)word;

    int result = send_word(ops, ctx, TYPE(MGMT_EPMAP) | part | (last ? EPMAP_LAST : 1),
                           EP_MGMT, deadline);
    if (result || !last)
        return result;

    static const uint32_t endpoints[] = {
        EP_CRASHLOG, EP_SYSLOG, EP_DEBUG, EP_IOREPORT, EP_OSLOG, EP_TRACEKIT
    };
    for (unsigned i = 0; i < sizeof(endpoints) / sizeof(endpoints[0]); i++) {
        uint32_t endpoint = endpoints[i];
        if (!(rt->system_endpoints & (1u << endpoint)))
            continue;
        result = send_word(ops, ctx, TYPE(MGMT_START_EP) | ((uint64_t)endpoint << 32) | 2,
                           EP_MGMT, deadline);
        if (result)
            return result;
    }

    rt->phase = J813_RTKIT_WAIT_AP;
    return send_word(ops, ctx, TYPE(MGMT_AP_POWER) | POWER_ON, EP_MGMT, deadline);
}

static int management(struct j813_rtkit *rt, const struct j813_rtkit_ops *ops, void *ctx,
                      uint64_t word, uint64_t deadline)
{
    switch ((word >> TYPE_SHIFT) & 0xff) {
    case MGMT_HELLO: {
        if (rt->phase != J813_RTKIT_WAIT_HELLO)
            return J813_RTKIT_ERR_MESSAGE;
        unsigned min = word & 0xffff, max = (word >> 16) & 0xffff;
        if (min > max || min > MAX_VERSION || max < MIN_VERSION)
            return J813_RTKIT_ERR_VERSION;
        rt->version = max < MAX_VERSION ? max : MAX_VERSION;
        rt->phase = J813_RTKIT_WAIT_MAP;
        return send_word(ops, ctx, TYPE(MGMT_HELLO_REPLY) |
                         ((uint64_t)rt->version << 16) | rt->version, EP_MGMT, deadline);
    }
    case MGMT_EPMAP:
        return endpoint_map(rt, ops, ctx, word, deadline);
    case MGMT_IOP_ACK:
        rt->iop_state = word & 0xffff;
        break;
    case MGMT_AP_POWER:
        if ((word & 0xffff) != POWER_ON)
            return J813_RTKIT_ERR_MESSAGE;
        if (rt->phase == J813_RTKIT_WAIT_AP)
            rt->phase = J813_RTKIT_WAIT_IOP;
        break;
    default:
        break;
    }
    if (rt->phase == J813_RTKIT_WAIT_IOP && (rt->iop_state & 0xff) == POWER_ON)
        rt->phase = J813_RTKIT_READY;
    return 0;
}

// Return whether a message arrived, or a negative handshake/transport error.
static int receive(struct j813_rtkit *rt, const struct j813_rtkit_ops *ops, void *ctx,
                   uint64_t deadline)
{
    uint64_t word;
    uint32_t endpoint;
    int result = ops->recv(ctx, &word, &endpoint);
    if (result <= 0)
        return result ? J813_RTKIT_ERR_RX : 0;
    rt->last_word = word;
    rt->last_endpoint = endpoint;
    if (endpoint == EP_MGMT)
        result = management(rt, ops, ctx, word, deadline);
    else
        result = system_message(rt, ops, ctx, word, endpoint, deadline);
    return result ? result : 1;
}

int j813_rtkit_boot(struct j813_rtkit *rt, const struct j813_rtkit_ops *ops, void *ctx)
{
    if (rt->phase != J813_RTKIT_STOPPED)
        return J813_RTKIT_ERR_STATE;
    uint64_t deadline = ops->now_us(ctx) + BOOT_TIMEOUT_US;
    unsigned messages = 0;
    rt->phase = J813_RTKIT_WAIT_HELLO;
    int result = send_word(ops, ctx, TYPE(MGMT_IOP_POWER) | POWER_INIT, EP_MGMT, deadline);
    while (!result && rt->phase != J813_RTKIT_READY) {
        uint64_t now = ops->now_us(ctx);
        if (now >= deadline || messages >= BOOT_MAX_MESSAGES) {
            result = J813_RTKIT_ERR_TIMEOUT;
            break;
        }
        int received = receive(rt, ops, ctx, deadline);
        if (received < 0)
            result = received;
        else if (received)
            messages++;
        else {
            uint64_t remain = deadline - now;
            ops->wait(ctx, remain < WAIT_US ? (unsigned)remain : WAIT_US);
        }
    }
    rt->error = result;
    return result;
}

int j813_rtkit_poll(struct j813_rtkit *rt, const struct j813_rtkit_ops *ops, void *ctx,
                   unsigned budget)
{
    if (rt->error)
        return rt->error;
    if (rt->phase != J813_RTKIT_READY)
        return J813_RTKIT_ERR_STATE;
    uint64_t deadline = ops->now_us(ctx) + TX_TIMEOUT_US;
    while (budget-- && ops->now_us(ctx) < deadline) {
        int result = receive(rt, ops, ctx, deadline);
        if (result <= 0) {
            rt->error = result;
            return result;
        }
    }
    return 0;
}
