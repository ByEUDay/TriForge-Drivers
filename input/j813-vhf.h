// SPDX-License-Identifier: MIT
#ifndef TRIFORGE_J813_VHF_H
#define TRIFORGE_J813_VHF_H
#include <wdm.h>
#include <vhf.h>
#include "j813-hid.h"
#include "j813-touch-init.h"

struct j813_vhf {
    struct j813_hid interfaces;
    struct j813_touch_init touch;
    // Optional trackpad backend called from the serialized passive worker,
    // only after the trackpad B4 command succeeds. Keep the DMA buffer mapped
    // for the whole session. Stop clears these callbacks along with its state.
    bool (*touch_prepare)(void *context, uint8_t interface_id,
                          uint64_t *dva, uint32_t *length);
    bool (*touch_set_reset)(void *context, bool asserted);
    void *touch_context;
    bool touch_retained;
    VHFHANDLE handle;
    PDEVICE_OBJECT device;
    ULONGLONG command_deadline;
    ULONG ready_interfaces, wire_inputs, keyboard_wire_length, gpio_request;
    ULONG touch_wire;
    // DockChannel's 16-bit body length excludes the header and checksum.
    // Allocate the context in nonpaged pool, never on a kernel stack.
    uint8_t frame[8 + 65532 + 4];
    size_t received, expected;
};

// Caller owns a zeroed, nonpaged instance per SLNT0002 device. Start after
// the transport is ready; quiesce and drain its receive worker before stop.
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS j813_vhf_start(struct j813_vhf *input, PDEVICE_OBJECT device);
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS j813_vhf_receive(struct j813_vhf *input, const uint8_t *frame, size_t length);
// Poll from a single serialized worker after the MTP transport is operational.
// data is the mapped DockChannel DATA bank. A framing error requires a
// transport restart. The FIFO may contain only part of a frame on each call.
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS j813_vhf_drain(struct j813_vhf *input, volatile ULONG *data);
_IRQL_requires_(PASSIVE_LEVEL)
void j813_vhf_stop(struct j813_vhf *input);
#endif
