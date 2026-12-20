// SPDX-License-Identifier: MIT
#include "j813-vhf.h"

enum {
    tx_word = 0x10 / sizeof(ULONG),
    tx_space = 0x14 / sizeof(ULONG),
    rx_word = 0x28 / sizeof(ULONG),
    rx_count = 0x2c / sizeof(ULONG),
    FIFO_BYTES = 0x800,
    TICKS_PER_MS = 10000,
};

NTSTATUS j813_vhf_start(struct j813_vhf *input, PDEVICE_OBJECT device)
{
    if (input->handle)
        return STATUS_INVALID_DEVICE_STATE;
    VHF_CONFIG config;
    VHF_CONFIG_INIT(&config, device, (USHORT)j813_hid_descriptor_size,
                    (PUCHAR)j813_hid_descriptor);
    VHFHANDLE handle;
    NTSTATUS status = VhfCreate(&config, &handle);
    if (!NT_SUCCESS(status))
        return status;
    status = VhfStart(handle);
    if (!NT_SUCCESS(status)) {
        VhfDelete(handle, TRUE);
        return status;
    }
    input->handle = handle;
    return STATUS_SUCCESS;
}

NTSTATUS j813_vhf_receive(struct j813_vhf *input, const uint8_t *frame, size_t length)
{
    if (!input->handle && !input->device)
        return STATUS_DEVICE_NOT_READY;
    struct mtp_packet packet;
    if (!mtp_decode_frame(frame, length, &packet))
        return STATUS_SUCCESS;
    struct j813_hid *hid = &input->interfaces;
    if (packet.kind == MTP_EVENT) {
        if (packet.length >= 2 && packet.payload[0] == 0xf1 && packet.payload[1] < 16)
            input->ready_interfaces |= 1u << packet.payload[1];
        if (packet.length >= 5 && packet.payload[0] == 0xa0)
            input->gpio_request = 0xa0000000u | (ULONG)packet.payload[1] << 16 |
                                  (ULONG)packet.payload[2] << 8 | packet.payload[4];
    } else if (packet.kind == MTP_INPUT) {
        input->wire_inputs |= 1u << packet.interface_id;
        if (packet.interface_id == hid->keyboard && !input->keyboard_wire_length)
            input->keyboard_wire_length = (ULONG)packet.length;
        if (packet.interface_id == hid->trackpad && packet.length && !input->touch_wire)
            input->touch_wire = (ULONG)packet.length << 8 | packet.payload[0];
    }
#ifdef TRIFORGE_J616C
    j813_touch_receive_after_power_on(&input->touch, &packet);
#endif
    if (j813_touch_receive(&input->touch, KeQueryInterruptTime() / TICKS_PER_MS, &packet)) {
        ++hid->sequence;
        return STATUS_SUCCESS;
    }
    if (packet.kind == MTP_INPUT && packet.interface_id == hid->trackpad &&
        input->touch_prepare && input->touch_set_reset && input->touch.phase != J813_TOUCH_READY)
        return STATUS_SUCCESS;
    struct j813_report report;
    if (!j813_hid_receive_packet(hid, &packet, &report))
        return STATUS_SUCCESS;
    if (!input->handle) {
        NTSTATUS status = j813_vhf_start(input, input->device);
        if (!NT_SUCCESS(status))
            return status;
    }
    // Default VHF buffering permits reuse of this report once Submit returns.
    HID_XFER_PACKET transfer = {report.bytes, report.length, report.bytes[0]};
    return VhfReadReportSubmit(input->handle, &transfer);
}

void j813_vhf_stop(struct j813_vhf *input)
{
    if (input->handle)
        VhfDelete(input->handle, TRUE);
    RtlZeroMemory(input, sizeof(*input));
}

static void write_words(volatile ULONG *data, const uint32_t *words, size_t count)
{
    for (size_t i = 0; i < count; ++i)
        WRITE_REGISTER_ULONG(data + tx_word, words[i]);
}

static void poll_touch(struct j813_vhf *input, volatile ULONG *data, uint64_t now_ms)
{
    struct j813_hid *hid = &input->interfaces;
    struct j813_touch_init *touch = &input->touch;
    if (touch->phase == J813_TOUCH_INACTIVE) {
        if (!input->touch_prepare || !input->touch_set_reset ||
            !hid->trackpad || !(hid->enabled & (1u << hid->trackpad)))
            return;
        uint64_t dva = 0;
        uint32_t length = 0;
        if (!input->touch_prepare(input->touch_context, hid->trackpad, &dva, &length) ||
            !j813_touch_begin(touch, hid->trackpad, input->touch_retained, dva, length)) {
            touch->phase = J813_TOUCH_FAILED;
            touch->error = J813_TOUCH_PREPARE_FAILED;
            return;
        }
        now_ms = KeQueryInterruptTime() / TICKS_PER_MS;
    }
#ifdef TRIFORGE_J616C
    j616c_touch_retry_reset_upload(touch, now_ms);
#endif
    if (touch->phase == J813_TOUCH_READY || touch->phase == J813_TOUCH_FAILED)
        return;

    struct j813_touch_action action;
    if (touch->pending || touch->phase == J813_TOUCH_WAIT_READY) {
        bool pending = touch->pending;
        (void)j813_touch_next(touch, now_ms, hid->sequence, &action);
        if (pending && !touch->pending)
            ++hid->sequence; // Retire a timed-out command before sending another.
        return;
    }
    if (now_ms < touch->not_before_ms)
        return;
    ULONG space = READ_REGISTER_ULONG(data + tx_space);
    if (space > FIFO_BYTES) {
        touch->phase = J813_TOUCH_FAILED;
        touch->error = J813_TOUCH_TRANSPORT_FAILED;
        return;
    }
    if (space < sizeof(action.words) || !j813_touch_next(touch, now_ms, hid->sequence, &action))
        return;
    if (action.type == J813_TOUCH_SEND) {
        write_words(data, action.words, action.word_count);
    } else {
        bool ok = input->touch_set_reset(input->touch_context, action.type == J813_TOUCH_ASSERT_AFE);
        j813_touch_afe_complete(touch, KeQueryInterruptTime() / TICKS_PER_MS, ok);
    }
}

NTSTATUS j813_vhf_drain(struct j813_vhf *input, volatile ULONG *data)
{
    if ((!input->handle && !input->device) || !data)
        return STATUS_DEVICE_NOT_READY;
    ULONG avail = READ_REGISTER_ULONG(data + rx_count);
    // At most one J813 FIFO's worth per invocation. All wire frames end on
    // word boundaries. Leave an incomplete word in the hardware FIFO.
    if (avail > FIFO_BYTES)
        return STATUS_DEVICE_DATA_ERROR;
    for (; avail >= 4; avail -= 4) {
        if (input->received && !input->expected)
            return STATUS_DEVICE_DATA_ERROR;
        ULONG word = READ_REGISTER_ULONG(data + rx_word);
        RtlCopyMemory(input->frame + input->received, &word, sizeof(word));
        input->received += sizeof(word);
        if (input->received == 4) {
            size_t body = word >> 16;
            if (input->frame[0] != 8 || (body & 3))
                return STATUS_DEVICE_DATA_ERROR;
            input->expected = body + 12;
        }
        if (input->received == input->expected) {
            size_t length = input->received;
            input->received = input->expected = 0;
            NTSTATUS status = j813_vhf_receive(input, input->frame, length);
            if (!NT_SUCCESS(status))
                return status;
        }
    }
    struct j813_hid *hid = &input->interfaces;
    if (!input->handle && hid->keyboard && (hid->enabled & (1u << hid->keyboard))) {
        NTSTATUS status = j813_vhf_start(input, input->device);
        if (!NT_SUCCESS(status))
            return status;
    }
    uint64_t now = KeQueryInterruptTime();
    uint64_t now_ms = now / TICKS_PER_MS;
    j813_hid_tick(hid, now_ms);
    if (hid->in_flight && now >= input->command_deadline)
        j813_command_timeout(hid);
    if (hid->in_flight)
        return STATUS_SUCCESS;
    if (!input->touch.pending && (hid->pending || !j813_hid_startup_done(hid))) {
        ULONG available = READ_REGISTER_ULONG(data + tx_space);
        if (available > FIFO_BYTES)
            return STATUS_DEVICE_DATA_ERROR;
        uint32_t words[6];
        if (available >= sizeof(words) && j813_command_next(hid, words)) {
            write_words(data, words, sizeof(words) / sizeof(*words));
            input->command_deadline = now + 1000 * TICKS_PER_MS;
            return STATUS_SUCCESS;
        }
    }
    if (j813_hid_startup_done(hid))
        poll_touch(input, data, now_ms);
    return STATUS_SUCCESS;
}
