/* SPDX-License-Identifier: MIT */
#pragma once
#include <stdint.h>
#include "n1-runtime.h"
#include "n1-wdi-key.h"

/* The EL2 mailbox side of WDI_SET_ADD_CIPHER_KEYS.  It owns only the
 * AciSetMasterKey (0x30000) register exchange; WDI parsing stays in
 * n1-wdi-key.c and the two key commands in n1-auth.c.  The ABI uses one
 * register array so the same code is replayable without the Windows WDK. */
struct n1_host_key_io {
    void *context;
    uint32_t (*read)(void *, unsigned word);
    void (*write)(void *, unsigned word, uint32_t value);
};

enum n1_host_key_result {
    N1_HOST_KEY_RESULT_FAILED = -1,
    N1_HOST_KEY_RESULT_PENDING = 0,
    N1_HOST_KEY_RESULT_DONE = 1
};

/* The caller has mapped N1_HOST_KEY_CAPS..N1_HOST_KEY_END. */
int n1_host_key_available(const struct n1_host_key_io *io);

/* Submit a batch accepted by n1_wdi_keys(): one pairwise key or one group
 * key, or both in that order.  The slot base ABI (pair=1/group=2, key
 * selector 5, 16-byte key) is the one proven against the J813 firmware in
 * the reference Glass driver.  On success *mask is 1 for pairwise, 2 for
 * group, and 3 for a combined batch.  The caller keeps the mask while the
 * firmware completes the 0x30000 commands. */
int n1_host_key_submit(const struct n1_host_key_io *io, const struct n1_key_batch *batch,
                       unsigned *mask);

/* Poll 0x30000 replies for the submitted mask.  A non-zero reply is a
 * firmware failure and is returned in *failed.  A failure wins over a
 * still-pending sibling so a mixed batch cannot lose the error on a later
 * poll. */
int n1_host_key_result(const struct n1_host_key_io *io, unsigned mask, uint32_t *failed);
