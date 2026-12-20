// SPDX-License-Identifier: MIT
#ifndef TRIFORGE_J813_DART_H
#define TRIFORGE_J813_DART_H

#include <ntddk.h>

struct j813_dart {
    volatile ULONG *regs;
    volatile ULONG *sid;
    void *allocation;
    ULONG ttbr;
    BOOLEAN published;
    BOOLEAN enabled;
    ULONG64 *leaf;
    UCHAR *data;
    ULONG64 data_pa;
    SIZE_T used;
};

// Own only the empty translation context of the MTP DART's stream zero.
NTSTATUS j813_dart_check_idle(const struct j813_dart *dart, ULONG *pa_bits);
NTSTATUS j813_dart_start(struct j813_dart *dart);
BOOLEAN j813_dart_stop(struct j813_dart *dart);
void *j813_dart_alloc(struct j813_dart *dart, SIZE_T size, ULONG64 *iova);

#endif
