/* SPDX-License-Identifier: MIT */
#include "n1-host-key.h"

_Static_assert(N1_KEY_PAIRWISE == 1 && N1_KEY_GROUP == 2,
               "host key mask bits follow the ABI key types");

int n1_host_key_available(const struct n1_host_key_io *io)
{
    return io && io->read && io->read(io->context, N1_HOST_KEY_CAPS) == N1_HOST_KEY_MAGIC;
}

static unsigned mask_for(const struct n1_key_batch *batch)
{
    unsigned mask = 0;
    if (!batch || !batch->count || batch->count > 2)
        return 0;
    for (size_t i = 0; i < batch->count; i++) {
        const struct n1_ccmp_key *key = &batch->keys[i];
        unsigned bit;
        if (!key->key)
            return 0;
        if (key->type == N1_KEY_PAIRWISE) {
            if (key->id)
                return 0;
            bit = 1u;
        } else if (key->type == N1_KEY_GROUP) {
            if (key->id > 3)
                return 0;
            bit = 2u;
        } else {
            return 0;
        }
        if (mask & bit)
            return 0;
        mask |= bit;
    }
    return batch->count == (unsigned)((mask & 1u) + ((mask >> 1) & 1u)) ? mask : 0;
}

int n1_host_key_submit(const struct n1_host_key_io *io, const struct n1_key_batch *batch,
                       unsigned *mask)
{
    unsigned submitted;
    if (!io || !io->write || !mask)
        return -1;
    *mask = 0;
    submitted = mask_for(batch);
    if (!submitted)
        return -1;
    for (size_t i = 0; i < batch->count; i++) {
        const struct n1_ccmp_key *key = &batch->keys[i];
        io->write(io->context, N1_HOST_KEY_BEGIN, key->type | ((uint32_t)key->id << 8));
        for (unsigned j = 0; j < 16; j += 4) {
            uint32_t word = (uint32_t)key->key[j] |
                            ((uint32_t)key->key[j + 1] << 8) |
                            ((uint32_t)key->key[j + 2] << 16) |
                            ((uint32_t)key->key[j + 3] << 24);
            io->write(io->context, N1_HOST_KEY_WORD0 + j / 4, word);
        }
        io->write(io->context, N1_HOST_KEY_COMMIT, 1);
    }
    *mask = submitted;
    return 0;
}

int n1_host_key_result(const struct n1_host_key_io *io, unsigned mask, uint32_t *failed)
{
    unsigned done = 0;
    if (!io || !io->read || !failed || !mask || (mask & ~3u))
        return N1_HOST_KEY_RESULT_FAILED;
    *failed = 0;
    for (unsigned bit = 0; bit < 2; bit++) {
        uint32_t reply;
        if (!(mask & (1u << bit)))
            continue;
        reply = io->read(io->context, bit ? N1_HOST_KEY_GROUP : N1_HOST_KEY_PAIR);
        if (reply == N1_HOST_KEY_PENDING)
            continue;
        if (reply) {
            *failed = reply;
            return N1_HOST_KEY_RESULT_FAILED;
        }
        done |= 1u << bit;
    }
    return done == mask ? N1_HOST_KEY_RESULT_DONE : N1_HOST_KEY_RESULT_PENDING;
}
