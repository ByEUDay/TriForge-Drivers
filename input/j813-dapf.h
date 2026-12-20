// SPDX-License-Identifier: MIT
#ifndef TRIFORGE_J813_DAPF_H
#define TRIFORGE_J813_DAPF_H
#include <ntddk.h>

enum j813_dapf_phase {
    J813_DAPF_FIRMWARE = 1, J813_DAPF_CONFLICT, J813_DAPF_LOCKED,
    J813_DAPF_READBACK, J813_DAPF_READY, J813_DAPF_GEOMETRY, J813_DAPF_IN_USE
};

#ifdef TRIFORGE_J616C
enum { J813_MTP_DAPF_RULES = 19 };
#else
enum { J813_MTP_DAPF_RULES = 9 };
#endif
struct dapf_slice {
    ULONG control, r4, r20;
    ULONG64 start, end;
};

struct j813_dapf_result {
    // Raw hardware values for the first failing slot, or MAXULONG if no slot applies.
    ULONG phase, lock, slot, control, r4, r20;
    ULONG capacity, streams, rules;
    ULONG64 start, end;
    ULONG conflicts, changed;
    struct dapf_slice original[J813_MTP_DAPF_RULES], installed[J813_MTP_DAPF_RULES];
};

// The caller owns the halted J813 MTP device and mapped its DART and DAPF
// apertures from the matching ACPI-assigned resources.
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS j813_mtp_prepare_dapf(volatile ULONG *dart, volatile ULONG *dapf,
                               struct j813_dapf_result *result);
// The caller has stopped the ASC, detached the driver's DART translation
// root and confirmed all streams are idle. Preserve slots owned by others.
BOOLEAN j813_mtp_restore_dapf(volatile ULONG *dart, volatile ULONG *dapf,
                              struct j813_dapf_result *result);
#endif
