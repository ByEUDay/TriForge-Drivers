/* SPDX-License-Identifier: MIT */
#include "../wifi/wlan/n1-host-key.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

struct regs {
    uint32_t word[4096];
    unsigned writes;
};

static uint32_t read_reg(void *context, unsigned word)
{
    return ((struct regs *)context)->word[word];
}

static void write_reg(void *context, unsigned word, uint32_t value)
{
    struct regs *r = context;
    assert(word < sizeof(r->word) / sizeof(r->word[0]));
    r->word[word] = value;
    r->writes++;
}

int main(void)
{
    struct regs r = {0};
    struct n1_host_key_io io = {&r, read_reg, write_reg};
    uint8_t pair[16], group[16], bad[16] = {0};
    for (unsigned i = 0; i < 16; i++) {
        pair[i] = (uint8_t)(0x20 + i);
        group[i] = (uint8_t)(0x80 + i);
    }
    struct n1_key_batch batch = {0};
    batch.count = 2;
    batch.keys[0] = (struct n1_ccmp_key){N1_KEY_PAIRWISE, N1_KEY_BOTH, 0, 0, pair, bad};
    batch.keys[1] = (struct n1_ccmp_key){N1_KEY_GROUP, N1_KEY_RECEIVE, 0, 2, group, bad};

    assert(!n1_host_key_available(&io));
    r.word[N1_HOST_KEY_CAPS] = N1_HOST_KEY_MAGIC;
    assert(n1_host_key_available(&io));

    unsigned mask = 0;
    assert(n1_host_key_submit(&io, &batch, &mask) == 0 && mask == 3);
    assert(r.writes == 2 * 6);
    /* The group key is the second command and therefore leaves the last
     * begin/word writes visible in the simulated register file. */
    assert(r.word[N1_HOST_KEY_BEGIN] == (2u | (2u << 8)));
    assert(r.word[N1_HOST_KEY_WORD0] == 0x83828180u);
    assert(r.word[N1_HOST_KEY_COMMIT] == 1);
    assert(r.word[N1_HOST_KEY_PAIR] == 0 && r.word[N1_HOST_KEY_GROUP] == 0);

    r.word[N1_HOST_KEY_PAIR] = N1_HOST_KEY_PENDING;
    r.word[N1_HOST_KEY_GROUP] = N1_HOST_KEY_PENDING;
    uint32_t failed = 99;
    assert(n1_host_key_result(&io, mask, &failed) == N1_HOST_KEY_RESULT_PENDING && failed == 0);
    r.word[N1_HOST_KEY_PAIR] = 0;
    assert(n1_host_key_result(&io, mask, &failed) == N1_HOST_KEY_RESULT_PENDING);
    r.word[N1_HOST_KEY_GROUP] = 0;
    assert(n1_host_key_result(&io, mask, &failed) == N1_HOST_KEY_RESULT_DONE);

    /* A final negative reply must not be hidden by a still-pending sibling. */
    r.word[N1_HOST_KEY_PAIR] = N1_HOST_KEY_PENDING;
    r.word[N1_HOST_KEY_GROUP] = 0x1234;
    assert(n1_host_key_result(&io, mask, &failed) == N1_HOST_KEY_RESULT_FAILED && failed == 0x1234);

    struct n1_key_batch one = batch;
    one.count = 1;
    assert(n1_host_key_submit(&io, &one, &mask) == 0 && mask == 1);
    assert(r.word[N1_HOST_KEY_BEGIN] == 1);
    assert(r.word[N1_HOST_KEY_WORD0] == 0x23222120u);
    r.word[N1_HOST_KEY_PAIR] = N1_HOST_KEY_PENDING;
    r.word[N1_HOST_KEY_GROUP] = 0;
    assert(n1_host_key_result(&io, mask, &failed) == N1_HOST_KEY_RESULT_PENDING);
    r.word[N1_HOST_KEY_PAIR] = 0;
    assert(n1_host_key_result(&io, mask, &failed) == N1_HOST_KEY_RESULT_DONE);

    /* Duplicate selects, an unknown key type and an empty batch are invalid. */
    unsigned before = r.writes;
    assert(n1_host_key_submit(&io, &(struct n1_key_batch){0}, &mask) != 0);
    struct n1_key_batch duplicate = batch;
    duplicate.keys[1] = duplicate.keys[0];
    assert(n1_host_key_submit(&io, &duplicate, &mask) != 0);
    struct n1_key_batch unknown = one;
    unknown.keys[0].type = 3;
    assert(n1_host_key_submit(&io, &unknown, &mask) != 0);
    struct n1_key_batch slot = one;
    slot.keys[0].type = N1_KEY_GROUP;
    slot.keys[0].id = 4;
    assert(n1_host_key_submit(&io, &slot, &mask) != 0);
    assert(r.writes == before && mask == 0);

    puts("J813 host key mailbox: capability, batch shape, submit order and completion passed");
    return 0;
}
