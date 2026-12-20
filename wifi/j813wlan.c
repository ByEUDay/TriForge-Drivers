/* SPDX-License-Identifier: MIT */
#include <ntddk.h>
#include <wdf.h>
#include <netadaptercx.h>
#include <wificx.h>
#include <net/virtualaddress.h>
#include <net/wifi/exemptionaction.h>
#include "wlan/n1-auth-guest.h"
#include "wlan/n1-data-guest.h"
#include "wlan/n1-data.h"
#include "wlan/n1-frame-queue.h"
#include "wlan/n1-bss.h"
#include "wlan/n1-host-key.h"
#include "wlan/n1-wdi.h"
#include "wlan/n1-wdi-key.h"
#include "n1-wlan-trace.h"
#include "reference/Glass/drivers/AppleCentauriWifi/CentauriWifiWdi.h"

#define N1_WLAN_BYTES (N1_RUNTIME_PROBE_END * sizeof(ULONG))
#define N1_LINK_MAX_BPS 5760000000ULL

struct n1_pmk_input {
    UCHAR Length, Ssid[32], Pmk[N1_PMK_BYTES];
};
_Static_assert(sizeof(struct n1_pmk_input) == 65, "PMK service is shared with the Windows helper");
_Static_assert(N1_WDI_TLV_SSID == WDI_TLV_SSID, "WDI SSID tag must match the WDK");

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD N1AddWlan;
EVT_WDF_DEVICE_PREPARE_HARDWARE N1PrepareWlan;
EVT_WDF_DEVICE_RELEASE_HARDWARE N1ReleaseWlan;
EVT_WDF_DEVICE_D0_ENTRY N1StartWlan;
EVT_WDF_DEVICE_D0_EXIT N1StopWlan;
EVT_WIFI_DEVICE_CREATE_ADAPTER N1CreateAdapter;
EVT_WIFI_DEVICE_SEND_COMMAND N1SendCommand;
EVT_WDF_WORKITEM N1RunTask;
EVT_WDF_TIMER N1FlushTrace;
EVT_NET_ADAPTER_CREATE_TXQUEUE N1CreateTx;
EVT_NET_ADAPTER_CREATE_RXQUEUE N1CreateRx;

typedef struct n1_adapter {
    PULONG Registers;
    SIZE_T RegisterBytes;
    SIZE_T ResourceBytes;
    NETADAPTER Adapter;
    NETPACKETQUEUE RxQueue, TxQueue;
    BOOLEAN RxNotify, TxNotify, TxBlocked, AuthActive, DataActive, HostAuth, HostData, HostKey;
    BOOLEAN HasExemptions, PmkidJoin, OpenJoin, PmkJoin;
    struct n1_pmk_input StagedPmk;
    ULONGLONG PmkExpires;
    ULONG PmkTicket, StagedTicket;
    BOOLEAN PmkWaiting;
    struct n1_eapol_exemption Exemptions;
    UCHAR Peer[6];
    USHORT RxSequence;
    ULONG HostRxDelivered, HostTxSubmitted;
    ULONG DataRxDelivered, DataTxSubmitted;
    BOOLEAN DisconnectPending;
    WDI_MESSAGE_HEADER Disconnect;
    struct n1_frame_queue Rx, Tx;
    KEVENT TxReady;
    UCHAR Transfer[N1_AUTH_NATIVE_MAX]; /* Only the passive connect worker accesses this. */
    PVOID SharedMapping;
    struct n1_data_mailbox *SharedMailbox;
    ULONG SharedFirstWord;
    BOOLEAN BootShared;
    WDFSPINLOCK Lock;
    WDFWORKITEM Work;
    WDFTIMER TraceTimer;
    WDFKEY TraceKey;
    ULONG TraceSaved;
    struct n1_wlan_trace Trace;
    BOOLEAN Ready, Radio;
    UINT16 TaskId;
    WIFIREQUEST PendingKeyRequest;
    ULONG PendingKeyMask, SubmittedKeyMask;
    LONG Cancel, KeyInstallFailed;
    WDI_MESSAGE_HEADER Task;
    enum n1_wdi_connect_result PeerStatus;
    struct n1_wdi_candidates Candidates;
    UCHAR Address[6];
} N1_ADAPTER;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(N1_ADAPTER, N1Adapter)


/* Call under the adapter lock. */
static void clear_staged_pmk(struct n1_adapter *state)
{
    RtlSecureZeroMemory(&state->StagedPmk, sizeof(state->StagedPmk));
    state->PmkExpires = 0;
    state->StagedTicket = 0;
}

static void trace_event(struct n1_adapter *state, enum n1_wlan_trace_stage stage, UINT16 id,
                        ULONG status, ULONG detail1, ULONG detail2)
{
    WdfSpinLockAcquire(state->Lock);
    struct n1_wlan_trace *trace = &state->Trace;
    trace->rows[trace->total++ % N1_WLAN_TRACE_ROWS] =
        (struct n1_wlan_trace_row){stage, id, status, detail1, detail2};
    if (stage == N1_WLAN_REQUEST) {
        if (id == WDI_TASK_SCAN) trace->scans++;
        if (id == WDI_TASK_CONNECT) trace->connects++;
    }
    WdfSpinLockRelease(state->Lock);
}

VOID N1FlushTrace(WDFTIMER timer)
{
    WDFDEVICE device = (WDFDEVICE)WdfTimerGetParentObject(timer);
    struct n1_adapter *state = N1Adapter(device);
    struct n1_wlan_trace snapshot;
    WdfSpinLockAcquire(state->Lock);
    if (state->PmkExpires && KeQueryInterruptTime() >= state->PmkExpires)
        clear_staged_pmk(state);
    BOOLEAN changed = state->Trace.total != state->TraceSaved;
    if (changed) snapshot = state->Trace;
    WdfSpinLockRelease(state->Lock);
    if (changed && state->TraceKey) {
        DECLARE_CONST_UNICODE_STRING(name, L"N1WlanTrace");
        if (NT_SUCCESS(WdfRegistryAssignValue(state->TraceKey, &name, REG_BINARY, sizeof(snapshot), &snapshot)))
            state->TraceSaved = snapshot.total;
    }
    WdfSpinLockAcquire(state->Lock);
    if (state->Ready)
        WdfTimerStart(timer, WDF_REL_TIMEOUT_IN_MS(500));
    WdfSpinLockRelease(state->Lock);
}

static uint32_t read_word(void *base, unsigned word)
{
    return READ_REGISTER_ULONG((PULONG)base + word);
}

static void write_word(void *base, unsigned word, uint32_t value)
{
    WRITE_REGISTER_ULONG((PULONG)base + word, value);
}

static uint32_t host_key_read(void *context, unsigned word)
{
    return read_word(context, word);
}

static void host_key_write(void *context, unsigned word, uint32_t value)
{
    write_word(context, word, value);
}

static struct n1_host_key_io host_key_io(void *registers)
{
    return (struct n1_host_key_io){registers, host_key_read, host_key_write};
}

static NTSTATUS indicate(WDFDEVICE device, UINT16 id, const void *data, size_t bytes)
{
    WDFMEMORY memory;
    void *buffer;
    NTSTATUS status = WdfMemoryCreate(WDF_NO_OBJECT_ATTRIBUTES, NonPagedPoolNx, 'fW1N', bytes, &memory, &buffer);
    if (!NT_SUCCESS(status)) return status;
    RtlCopyMemory(buffer, data, bytes);
    WifiDeviceReceiveIndication(device, id, memory);
    WdfObjectDelete(memory);
    return STATUS_SUCCESS;
}

static ULONG glass_wdi_version(WDFDEVICE device)
{
    ULONG version = WifiDeviceGetOsWdiVersion(device);
    return min(version, WDI_VERSION_2_0_0);
}

/* Glass selects the encoder by indication ID. WiFiCx routes a task completion
 * by the original command ID and transaction, as required by WifiDeviceReceiveIndication. */
static NTSTATUS glass_connect_complete(WDFDEVICE device, const WDI_MESSAGE_HEADER *task)
{
    UCHAR *message = NULL;
    ULONG bytes = 0;
    NTSTATUS status = WifiWdiEncodeCompletion(WDI_INDICATION_CONNECT_COMPLETE, task->PortId,
        task->TransactionId, task->Status, glass_wdi_version(device), &message, &bytes);
    if (NT_SUCCESS(status)) status = indicate(device, WDI_TASK_CONNECT, message, bytes);
    WifiWdiFree(message);
    return status;
}

/* Match Glass's adapter link state: a connected link needs a real LinkSpeed,
 * not a connected MediaConnectState with a zero rate.  The mailbox driver
 * does not yet query station rates, so use Glass's band fallback values. */
static void n1_set_link_state(struct n1_adapter *state, BOOLEAN connected, UCHAR band)
{
    NET_ADAPTER_LINK_STATE link;
    if (!state->Adapter) return;
    if (connected) {
        ULONG64 speed = band ? 866700000ULL : 144400000ULL;
        NET_ADAPTER_LINK_STATE_INIT(&link, speed, MediaConnectStateConnected,
                                    MediaDuplexStateFull, NetAdapterPauseFunctionTypeUnsupported,
                                    NetAdapterAutoNegotiationFlagNone);
        link.RxLinkSpeed = speed;
    } else {
        NET_ADAPTER_LINK_STATE_INIT_DISCONNECTED(&link);
    }
    NetAdapterSetLinkState(state->Adapter, &link);
}

/* Glass sends this indication after its host handshake completes.  Send the
 * same WDK-generated link-state TLV once n1_station_connection_poll() reaches
 * N1_STATION_OK; without it WLAN AutoConfig had an association but no
 * authorized/link-up indication and TCP/IP never began DHCP. */
static NTSTATUS n1_indicate_link_state(WDFDEVICE device, const struct n1_wdi_peer *peer, USHORT port)
{
    struct n1_adapter *state = N1Adapter(device);
    CEN_WDI_LINK_STATE link = {0};
    UCHAR *message = NULL;
    ULONG length = 0;
    RtlCopyMemory(link.LocalAddress, state->Address, 6);
    RtlCopyMemory(link.Peer, peer->bssid, 6);
    link.Channel = peer->channel;
    link.Band = peer->channel > 14;
    link.Rssi = -50;
    link.Quality = 60;
    link.TxKbps = link.RxKbps = link.Band ? 866700 : 144400;
    link.BandwidthMhz = link.Band ? 80 : 20;
    link.TxMcs = link.RxMcs = link.Band ? 9 : 7;
    NTSTATUS status = WifiWdiEncodeLinkState(&link, port, glass_wdi_version(device), &message, &length);
    if (NT_SUCCESS(status))
        status = indicate(device, WDI_INDICATION_LINK_STATE_CHANGE, message, length);
    WifiWdiFree(message);
    return status;
}

static void complete(WIFIREQUEST request, WDI_MESSAGE_HEADER *header, NDIS_STATUS status)
{
    header->Status = status;
    WifiRequestComplete(request, STATUS_SUCCESS, sizeof(*header));
}

static void complete_task_start(WIFIREQUEST request, WDI_MESSAGE_HEADER *header, NDIS_STATUS status)
{
    struct { USHORT Tag, Length; UINT32 Status; } tlv = {WDI_TLV_STATUS, 4, status};
    header->Status = status;
    RtlCopyMemory(header + 1, &tlv, sizeof(tlv));
    WifiRequestComplete(request, STATUS_SUCCESS, sizeof(*header) + sizeof(tlv));
}

/* Return the single TLV with this tag, after validating the whole envelope. */
static const UCHAR *find_tlv(const void *message, size_t bytes, USHORT tag, USHORT length)
{
    const UCHAR *p = (const UCHAR *)message + sizeof(WDI_MESSAGE_HEADER);
    bytes -= sizeof(WDI_MESSAGE_HEADER);
    const UCHAR *found = NULL;
    while (bytes) {
        if (bytes < 4) return NULL;
        USHORT type = (USHORT)(p[0] | p[1] << 8), size = (USHORT)(p[2] | p[3] << 8);
        if (size > bytes - 4) return NULL;
        if (type == tag) {
            if (found || size != length) return NULL;
            found = p + 4;
        }
        p += size + 4;
        bytes -= size + 4;
    }
    return found;
}


VOID N1SendCommand(WDFDEVICE device, WIFIREQUEST request)
{
    UINT in = 0, out = 0;
    struct n1_adapter *state = N1Adapter(device);
    UINT16 id = WifiRequestGetMessageId(request);
    WDI_MESSAGE_HEADER *header = WifiRequestGetInOutBuffer(request, &in, &out);
    trace_event(state, N1_WLAN_REQUEST, id, 0, in, out);
    if (!header || in < sizeof(*header) || out < sizeof(*header)) {
        trace_event(state, N1_WLAN_BUFFER_TOO_SMALL, id, STATUS_BUFFER_OVERFLOW, sizeof(*header), 0);
        WifiRequestSetBytesNeeded(request, sizeof(*header));
        WifiRequestComplete(request, STATUS_BUFFER_OVERFLOW, 0);
        return;
    }
    switch (id) {
    case WDI_GET_SUPPORTED_DEVICE_SERVICES:
            complete(request, header, NDIS_STATUS_NOT_SUPPORTED);
        return;
    case WDI_DEVICE_SERVICE_COMMAND:
        complete(request, header, NDIS_STATUS_NOT_SUPPORTED);
        return;
    case WDI_TASK_SCAN:
    case WDI_TASK_CONNECT: {
        if (out < sizeof(*header) + 8) {
            trace_event(state, N1_WLAN_BUFFER_TOO_SMALL, id, STATUS_BUFFER_OVERFLOW, sizeof(*header) + 8, 0);
            WifiRequestSetBytesNeeded(request, sizeof(*header) + 8);
            WifiRequestComplete(request, STATUS_BUFFER_OVERFLOW, 0);
            return;
        }
        struct n1_wdi_candidates candidates = {0};
        enum n1_wdi_connect_result parsed = N1_WDI_CONNECT_OK;
        if (id == WDI_TASK_CONNECT)
            parsed = n1_wdi_connect_candidates(header + 1, in - sizeof(*header), &candidates);
        WDI_MESSAGE_HEADER cancelled = *header;
        WdfSpinLockAcquire(state->Lock);
        NDIS_STATUS status = !state->Ready || !state->Radio ? NDIS_STATUS_ADAPTER_NOT_READY :
                             state->TaskId ? STATUS_DEVICE_BUSY : NDIS_STATUS_SUCCESS;
        if (!status) {
            state->TaskId = id;
            state->Task = *header;
            state->PeerStatus = parsed;
            if (id == WDI_TASK_CONNECT) state->Candidates = candidates;
            InterlockedExchange(&state->Cancel, 0);
        }
        WdfSpinLockRelease(state->Lock);
        trace_event(state, N1_WLAN_START, id, status, cancelled.TransactionId, parsed);
        complete_task_start(request, header, status);
        if (!status) {
            WdfSpinLockAcquire(state->Lock);
            BOOLEAN queued = state->Ready && state->TaskId == id &&
                state->Task.TransactionId == cancelled.TransactionId && state->Task.PortId == cancelled.PortId;
            if (queued) WdfWorkItemEnqueue(state->Work);
            WdfSpinLockRelease(state->Lock);
            if (!queued) {
                cancelled.Status = NDIS_STATUS_REQUEST_ABORTED;
                indicate(device, id, &cancelled, sizeof(cancelled));
            }
        }
        return;
    }
    case WDI_ABORT_TASK: {
        const UCHAR *tlv = find_tlv(header, in, WDI_TLV_CANCEL_PARAMETERS, 10);
        if (!tlv) { complete(request, header, NDIS_STATUS_INVALID_DATA); return; }
        ULONG oid, transaction;
        USHORT port;
        RtlCopyMemory(&oid, tlv, sizeof(oid));
        RtlCopyMemory(&port, tlv + 4, sizeof(port));
        RtlCopyMemory(&transaction, tlv + 6, sizeof(transaction));
        WdfSpinLockAcquire(state->Lock);
        if (((oid == OID_WDI_TASK_SCAN && state->TaskId == WDI_TASK_SCAN) ||
             (oid == OID_WDI_TASK_CONNECT && state->TaskId == WDI_TASK_CONNECT)) &&
            state->Task.PortId == port && state->Task.TransactionId == transaction)
            InterlockedExchange(&state->Cancel, 1);
        WdfSpinLockRelease(state->Lock);
        complete(request, header, NDIS_STATUS_SUCCESS);
        return;
    }
    case WDI_TASK_SET_RADIO_STATE: {
        const UCHAR *requested = find_tlv(header, in, WDI_TLV_RADIO_STATE_PARAMETERS, 1);
        if (!requested || *requested > 1) { complete(request, header, NDIS_STATUS_INVALID_DATA); return; }
        UCHAR radio = *requested;
        WDI_MESSAGE_HEADER done = *header;
        done.Status = NDIS_STATUS_SUCCESS;
        UCHAR announcement[sizeof(WDI_MESSAGE_HEADER) + 6];
        WDI_MESSAGE_HEADER report = {.PortId = WDI_PORT_ID_ADAPTER};
        const UCHAR tlv[] = {WDI_TLV_RADIO_STATE, 0, 2, 0, 1, radio};
        RtlCopyMemory(announcement, &report, sizeof(report));
        RtlCopyMemory(announcement + sizeof(report), tlv, sizeof(tlv));
        WdfSpinLockAcquire(state->Lock);
        state->Radio = radio;
        if (!radio) InterlockedExchange(&state->Cancel, 1);
        WdfSpinLockRelease(state->Lock);
        complete(request, header, NDIS_STATUS_SUCCESS);
        indicate(device, id, &done, sizeof(done));
        indicate(device, WDI_INDICATION_RADIO_STATUS, announcement, sizeof(announcement));
        return;
    }
    case WDI_TASK_DISCONNECT: {
        WDI_MESSAGE_HEADER done = *header;
        WdfSpinLockAcquire(state->Lock);
        BOOLEAN pending = state->TaskId == WDI_TASK_CONNECT;
        NDIS_STATUS status = state->DisconnectPending ? STATUS_DEVICE_BUSY : NDIS_STATUS_SUCCESS;
        if (pending && !status) {
            state->DisconnectPending = TRUE;
            state->Disconnect = done;
            InterlockedExchange(&state->Cancel, 1);
        }
        WdfSpinLockRelease(state->Lock);
        complete(request, header, status);
        if (!pending && !status) {
            done.Status = NDIS_STATUS_SUCCESS;
            indicate(device, id, &done, sizeof(done));
        }
        return;
    }
    case WDI_TASK_DOT11_RESET: {
        WDI_MESSAGE_HEADER done = *header;
        done.Status = NDIS_STATUS_SUCCESS;
        InterlockedExchange(&state->Cancel, 1);
        complete(request, header, NDIS_STATUS_SUCCESS);
        indicate(device, id, &done, sizeof(done));
        return;
    }
    case WDI_SET_LOCATION_PRIVACY: {
        const UCHAR *consent = find_tlv(header, in, WDI_TLV_LOCATION_PRIVACY, 1);
        // No ranging or precise location operations are exposed by this adapter.
        complete(request, header, consent && *consent <= 1 ? NDIS_STATUS_SUCCESS : NDIS_STATUS_INVALID_DATA);
        return;
    }
    case WDI_SET_PRIVACY_EXEMPTION_LIST: {
        struct n1_eapol_exemption rules;
        enum n1_key_status parsed = n1_wdi_eapol_exemptions(header + 1, in - sizeof(*header), &rules);
        if (parsed == N1_KEY_OK) {
            WdfSpinLockAcquire(state->Lock);
            state->Exemptions = rules;
            state->HasExemptions = TRUE;
            WdfSpinLockRelease(state->Lock);
        }
        NDIS_STATUS status = parsed == N1_KEY_OK ? NDIS_STATUS_SUCCESS :
                             parsed == N1_KEY_UNSUPPORTED ? NDIS_STATUS_NOT_SUPPORTED : NDIS_STATUS_INVALID_DATA;
        complete(request, header, status);
        return;
    }
    case WDI_SET_ADD_CIPHER_KEYS:
    case WDI_SET_DELETE_CIPHER_KEYS: {
        struct n1_key_batch batch;
        UCHAR peer[6] = {0};
        WdfSpinLockAcquire(state->Lock);
        ULONG attempt = state->Task.TransactionId;
        if (state->Ready && state->AuthActive && header->PortId == state->Task.PortId)
            RtlCopyMemory(peer, state->Peer, sizeof(peer));
        WdfSpinLockRelease(state->Lock);
        enum n1_key_status parsed = n1_wdi_keys(id == WDI_SET_ADD_CIPHER_KEYS ? N1_KEY_ADD : N1_KEY_DELETE,
                                                header + 1, in - sizeof(*header), peer, &batch);
        /* Windows owns the WPA2 handshake.  Its CCMP temporal keys arrive as
         * WDI_SET_ADD_CIPHER_KEYS, become AciSetMasterKey (0x30000) in the
         * host key mailbox, and only a completed firmware reply completes
         * this request.  The controlled port stays closed until then. */
        NDIS_STATUS status = parsed == N1_KEY_INVALID ? NDIS_STATUS_INVALID_DATA :
                             parsed == N1_KEY_WRONG_PEER ? NDIS_STATUS_NOT_ACCEPTED : NDIS_STATUS_NOT_SUPPORTED;
        BOOLEAN deferred = FALSE;
        if (id == WDI_SET_ADD_CIPHER_KEYS && parsed == N1_KEY_OK) {
            WdfSpinLockAcquire(state->Lock);
            if (state->AuthActive && state->Task.TransactionId == attempt &&
                RtlCompareMemory(peer, state->Peer, 6) == 6) {
                if (state->HostKey) {
                    ULONG mask = 0;
                    for (size_t k = 0; k < batch.count; k++)
                        mask |= 1u << (batch.keys[k].type - 1);
                    if (!state->PendingKeyRequest && !state->DataActive &&
                        !(state->SubmittedKeyMask & mask) && mask && batch.count == ((mask == 3) ? 2u : 1u)) {
                        struct n1_host_key_io io = host_key_io(state->Registers);
                        unsigned submitted = 0;
                        if (n1_host_key_submit(&io, &batch, &submitted) == 0) {
                            state->PendingKeyRequest = request;
                            state->PendingKeyMask = submitted;
                            state->SubmittedKeyMask |= submitted;
                            deferred = TRUE;
                        }
                    }
                }
                if (!deferred) InterlockedExchange(&state->KeyInstallFailed, 1);
            }
            WdfSpinLockRelease(state->Lock);
        }
        /* WDI owns the request buffer that these views point into.  Scrub
         * every CCMP key after the mailbox copy, including rejected ones. */
        for (size_t k = 0; k < batch.count; k++)
            if (batch.keys[k].key)
                RtlSecureZeroMemory((PVOID)batch.keys[k].key, 16);
        if (deferred) return;
        if (id == WDI_SET_DELETE_CIPHER_KEYS && parsed == N1_KEY_OK)
            InterlockedExchange(&state->KeyInstallFailed, 1);
        trace_event(state, N1_WLAN_KEY_REQUEST, id, status, parsed, (ULONG)batch.count);
        complete(request, header, status);
        return;
    }
    case WDI_SET_ADAPTER_CONFIGURATION:
    case WDI_SET_FLUSH_BSS_ENTRY:
    case WDI_GET_STATISTICS:
    case WDI_SET_RECEIVE_PACKET_FILTER:
    case WDI_SET_CONNECTION_QUALITY:
    case WDI_SET_POWER_STATE:
    case WDI_SET_AUTO_POWER_SAVE:
    case WDI_SET_MULTICAST_LIST:
    case WDI_SET_RECEIVE_COALESCING:
    case WDI_SET_CLEAR_RECEIVE_COALESCING:
        complete(request, header, NDIS_STATUS_SUCCESS);
        return;
    default:
        trace_event(state, N1_WLAN_UNSUPPORTED, id, NDIS_STATUS_NOT_SUPPORTED, header->TransactionId, 0);
        complete(request, header, NDIS_STATUS_NOT_SUPPORTED);
        return;
    }
}

static ULONG cancel_pending(struct n1_adapter *state)
{
    /* Allow the LEAVE acknowledgement and its separate five-second completion. */
    const ULONGLONG deadline = KeQueryInterruptTime() + 70000000ULL;
    LARGE_INTEGER delay = {.QuadPart = -200000};
    ULONG value;
    do {
        value = read_word(state->Registers, N1_RUNTIME_RESULT);
        if (value != N1_RUNTIME_PENDING) return value;
        write_word(state->Registers, N1_RUNTIME_COMMAND, N1_RUNTIME_CANCEL);
        KeDelayExecutionThread(KernelMode, FALSE, &delay);
    } while (KeQueryInterruptTime() < deadline);
    return N1_RUNTIME_PENDING;
}

struct scan_delivery {
    struct n1_bss_entry entry;
    uint8_t message[N1_WDI_BSS_BUFFER_BYTES];
    UINT32 Generation, Next, Sent, Skipped, Result, Reports, Cached;
};

static NDIS_STATUS publish_bss(WDFDEVICE device, USHORT port, struct scan_delivery *sample, UINT32 count)
{
    struct n1_adapter *state = N1Adapter(device);
    const struct n1_bss_io io = {state->Registers, read_word, write_word};
    if (count > N1_RUNTIME_BSS_MAX) return NDIS_STATUS_FAILURE;
    for (; sample->Next < count; sample->Next++) {
        if (InterlockedCompareExchange(&state->Cancel, 0, 0)) return NDIS_STATUS_REQUEST_ABORTED;
        if (!n1_bss_read(&io, sample->Generation, sample->Next, &sample->entry)) {
            if (read_word(state->Registers, N1_RUNTIME_BSS_GENERATION) != sample->Generation)
                return NDIS_STATUS_FAILURE;
            sample->Skipped++;
            continue;
        }
        struct n1_scan_result bss = {.channel = sample->entry.channel, .rssi_dbm = sample->entry.rssi,
                                     .frame = sample->entry.frame, .frame_length = sample->entry.length};
        RtlCopyMemory(bss.bssid, bss.frame + 16, sizeof(bss.bssid));
        size_t bytes = n1_wdi_encode_bss(&bss, port, sample->message, sizeof(sample->message));
        if (!bytes) {
            sample->Skipped++;
            continue;
        }
        if (!NT_SUCCESS(indicate(device, WDI_INDICATION_BSS_ENTRY_LIST, sample->message, bytes)))
            return NDIS_STATUS_FAILURE;
        sample->Sent++;
    }
    return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS scan_radio(WDFDEVICE device, USHORT port, struct scan_delivery *sample)
{
    struct n1_adapter *state = N1Adapter(device);
    PULONG registers = state->Registers;
    sample->Result = cancel_pending(state);
    if (sample->Result == N1_RUNTIME_PENDING) return STATUS_IO_TIMEOUT;
    if (InterlockedCompareExchange(&state->Cancel, 0, 0)) return NDIS_STATUS_REQUEST_ABORTED;
    write_word(registers, N1_RUNTIME_COMMAND, N1_RUNTIME_SCAN);
    sample->Generation = read_word(registers, N1_RUNTIME_BSS_GENERATION);
    ULONGLONG delivered = KeQueryInterruptTime();
    const ULONGLONG deadline = delivered + 320000000ULL;
    LARGE_INTEGER delay = {.QuadPart = -200000};
    while (!InterlockedCompareExchange(&state->Cancel, 0, 0) && KeQueryInterruptTime() < deadline) {
        ULONG result = read_word(registers, N1_RUNTIME_RESULT);
        sample->Result = result;
        sample->Reports = read_word(registers, N1_RUNTIME_REPORTS);
        ULONG count = read_word(registers, N1_RUNTIME_BSS_COUNT);
        sample->Cached = count;
        if (result != N1_STATION_OK && result != N1_RUNTIME_PENDING) return NDIS_STATUS_FAILURE;
        ULONGLONG now = KeQueryInterruptTime();
        if (result == N1_STATION_OK || count >= sample->Next + 3 || now - delivered >= 5000000ULL) {
            NDIS_STATUS status = publish_bss(device, port, sample, count);
            if (result == N1_STATION_OK || status != NDIS_STATUS_SUCCESS) {
                if (result == N1_RUNTIME_PENDING) cancel_pending(state);
                if (status == NDIS_STATUS_SUCCESS && sample->Skipped && !sample->Sent)
                    return NDIS_STATUS_FAILURE;
                return status;
            }
            delivered = now;
        }
        KeDelayExecutionThread(KernelMode, FALSE, &delay);
    }
    sample->Result = cancel_pending(state);
    return InterlockedCompareExchange(&state->Cancel, 0, 0) ? NDIS_STATUS_REQUEST_ABORTED : STATUS_IO_TIMEOUT;
}

static void save_report(WDFDEVICE device, PCUNICODE_STRING name, ULONG size, const ULONG *values)
{
    WDFKEY key;
    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(device, PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE,
                                            WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        WdfRegistryAssignValue(key, name, REG_BINARY, size, (PVOID)values);
        WdfRegistryClose(key);
    }
}

static int peer_selection_cancelled(void *context)
{
    struct n1_adapter *state = context;
    return InterlockedCompareExchange(&state->Cancel, 0, 0) != 0;
}

static void notify_locked(struct n1_adapter *state);

/* The passive worker is the only mailbox owner. The queue callbacks touch
 * only the private native frame queues under Lock. */
static unsigned service_frames(void *context, const UCHAR peer[6], uint32_t data_token)
{
    struct n1_adapter *state = context;
    const struct n1_bss_io io = {state->Registers, read_word, write_word};
    WdfSpinLockAcquire(state->Lock);
    struct n1_frame *tx = n1_frame_head(&state->Tx);
    USHORT pending = tx ? tx->length : 0;
    if (pending) RtlCopyMemory(state->Transfer, tx->data, pending);
    BOOLEAN accept = n1_frame_tail(&state->Rx, state->DataActive) != NULL;
    BOOLEAN receive_exempt = !state->HasExemptions || state->Exemptions.unicast != N1_EXEMPT_NONE;
    WdfSpinLockRelease(state->Lock);
    int sent = 0;
    size_t bytes = 0;
    if (data_token) {
        if (state->SharedMailbox != NULL) {
            if (pending) sent = n1_data_guest_send_shared(state->SharedMailbox, data_token, state->Address,
                                                           peer, state->Transfer, pending);
            if (accept) bytes = n1_data_guest_receive_shared(state->SharedMailbox, data_token, state->Address,
                                                              peer, state->RxSequence,
                                                              state->Transfer, sizeof(state->Transfer));
        } else {
            if (pending) sent = n1_data_guest_send(&io, data_token, state->Address, peer, state->Transfer, pending);
            if (accept) bytes = n1_data_guest_receive(&io, data_token, state->Address, peer, state->RxSequence,
                                                      state->Transfer, sizeof(state->Transfer));
        }
    } else {
        /* WiFiCx attaches the TX exemption to the packet. Its receive
         * exemption list does not override that decision. */
        if (pending) sent = n1_auth_guest_send(&io, state->Address, peer, state->Transfer, pending);
        if (accept && receive_exempt)
            bytes = n1_auth_guest_receive(&io, state->Address, peer, state->RxSequence,
                                          state->Transfer, sizeof(state->Transfer));
    }
    WdfSpinLockAcquire(state->Lock);
    if (sent) {
        n1_frame_pop(&state->Tx);
        if (sent > 0) {
            if (data_token) state->DataTxSubmitted++;
            else state->HostTxSubmitted++;
        }
    }
    if (bytes) {
        /* Only the consumer could run while unlocked, freeing more space. */
        struct n1_frame *tail = n1_frame_tail(&state->Rx, state->DataActive);
        if (tail) {
            RtlCopyMemory(tail->data, state->Transfer, bytes);
            n1_frame_commit(&state->Rx, tail, (USHORT)bytes);
            state->RxSequence++;
        }
    }
    if (bytes || sent) notify_locked(state);
    WdfSpinLockRelease(state->Lock);
    if (pending || accept) RtlSecureZeroMemory(state->Transfer, sizeof(state->Transfer));
    return (sent > 0 ? N1_FRAME_TX : 0) | (bytes ? N1_FRAME_RX : 0);
}

/* Only a terminal success from this JOIN and the matching authorized BSSID
 * can reach this loop. A closed or replaced link ends the session. */
static void finish_keys(struct n1_adapter *state, BOOLEAN aborting)
{
    WdfSpinLockAcquire(state->Lock);
    WIFIREQUEST request = state->PendingKeyRequest;
    NDIS_STATUS status = aborting ? NDIS_STATUS_REQUEST_ABORTED : NDIS_STATUS_SUCCESS;
    if (request && !aborting) {
        struct n1_host_key_io io = host_key_io(state->Registers);
        uint32_t failed = 0;
        int result = n1_host_key_result(&io, state->PendingKeyMask, &failed);
        if (result == N1_HOST_KEY_RESULT_PENDING) {
            WdfSpinLockRelease(state->Lock);
            return;
        }
        if (result == N1_HOST_KEY_RESULT_FAILED)
            status = NDIS_STATUS_FAILURE;
    }
    state->PendingKeyRequest = NULL;
    ULONG mask = state->PendingKeyMask;
    state->PendingKeyMask = 0;
    if (request && status != NDIS_STATUS_SUCCESS)
        InterlockedExchange(&state->KeyInstallFailed, 1);
    WdfSpinLockRelease(state->Lock);
    if (request) {
        UINT in, out;
        WDI_MESSAGE_HEADER *header = WifiRequestGetInOutBuffer(request, &in, &out);
        trace_event(state, N1_WLAN_KEY_REQUEST, WDI_SET_ADD_CIPHER_KEYS, status, mask, 0);
        complete(request, header, status);
    }
}

static int data_cancelled(void *context)
{
    struct n1_adapter *state = context;
    return peer_selection_cancelled(state) || InterlockedCompareExchange(&state->KeyInstallFailed, 0, 0);
}

static uint64_t data_clock(void *context)
{
    ULONGLONG counter;
    UNREFERENCED_PARAMETER(context);
    return KeQueryInterruptTimePrecise(&counter);
}

static void service_link(struct n1_adapter *state, const UCHAR peer[6], ULONG token)
{
    const struct n1_bss_io io = {state->Registers, read_word, write_word};
    LARGE_INTEGER delay = {.QuadPart = -10000};
    PEX_TIMER service_timer = ExAllocateTimer(NULL, NULL, EX_TIMER_HIGH_RESOLUTION);
    PVOID wake[] = {service_timer, &state->TxReady};
    WdfSpinLockAcquire(state->Lock);
    if (!state->DataActive) {
        /* The final EAPOL exchange has finished. Do not move an old
         * exemption into the ordinary data queue. */
        n1_frame_pop(&state->Tx);
        n1_frame_pop(&state->Rx);
        state->DataActive = TRUE;
        notify_locked(state);
    }
    WdfSpinLockRelease(state->Lock);
    for (;;) {
        KeClearEvent(&state->TxReady);
        enum n1_batch_result result = n1_frame_batch(&io, peer, token, state,
                                                      data_cancelled, data_clock, service_frames);
        if (result == N1_BATCH_STOP) break;
        /* Only an idle worker can wake early on TX. Always yield after a
         * productive batch, even if NetAdapterCx already refilled the FIFO.
         * ExSetTimer returns whether it cancelled a previous expiration. */
        if (service_timer) {
            (VOID)ExSetTimer(service_timer, delay.QuadPart, 0, NULL);
            if (result == N1_BATCH_IDLE)
                (VOID)KeWaitForMultipleObjects(2, wake, WaitAny, Executive, KernelMode, FALSE, NULL, NULL);
            else
                (VOID)KeWaitForSingleObject(service_timer, Executive, KernelMode, FALSE, NULL);
        } else if (result == N1_BATCH_IDLE) {
            (VOID)KeWaitForSingleObject(&state->TxReady, Executive, KernelMode, FALSE, &delay);
        } else {
            KeDelayExecutionThread(KernelMode, FALSE, &delay);
        }
    }
    if (service_timer != NULL)
        (VOID)ExDeleteTimer(service_timer, TRUE, TRUE, NULL);
    write_word(state->Registers, N1_DATA_LEAVE, token);
    /* Complete the firmware's leave before permitting a new association. */
    cancel_pending(state);
}

static NTSTATUS report_association(WDFDEVICE device, const struct n1_wdi_peer *peer, BOOLEAN authorized, USHORT port,
                                   const struct n1_bss_io *io, ULONG generation, ULONG index)
{
    struct scan_delivery *sample = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*sample), 'aW1N');
    if (!sample) return STATUS_INSUFFICIENT_RESOURCES;
    int cached = n1_bss_read(io, generation, index, &sample->entry);
    if (!cached && !authorized && !peer->open) {
        ExFreePoolWithTag(sample, 'aW1N');
        return STATUS_DEVICE_NOT_READY;
    }
    /* The WDI association result and request-body encoder live in Glass's
     * CentauriWifiWdi.cpp.  Using its WDK-generated TLVs is the default path;
     * the hand-written encoder below remains only for open networks/failed
     * candidates whose retained scan frame is unavailable. */
    if (!peer->open && cached) {
        struct n1_wpa2_network network;
        if (!n1_bss_wpa2(&sample->entry, &network) || network.channel != peer->channel ||
            RtlCompareMemory(network.bssid, peer->bssid, 6) != 6) {
            ExFreePoolWithTag(sample, 'aW1N');
            return STATUS_DEVICE_DATA_ERROR;
        }
        CEN_WDI_ASSOCIATION association = {0};
        RtlCopyMemory(association.Bssid, peer->bssid, 6);
        association.Success = TRUE;
        association.PortAuthorized = authorized;
        association.Band = peer->channel > 14;
        association.Phy = association.Band ? WDI_PHY_TYPE_OFDM : WDI_PHY_TYPE_ERP;
        association.Frame = sample->entry.frame;
        association.FrameLength = sample->entry.length;
        association.ProbeResponse = sample->entry.frame[0] == 0x50;
        UCHAR request[N1_WDI_REQUEST_MAX];
        if (!authorized) {
            association.RequestLength = n1_wdi_assoc_request(&network, peer->has_pmkid ? peer->pmkid : NULL, request);
            association.Request = request;
        }
        ULONG version = glass_wdi_version(device);
        UCHAR *message = NULL;
        ULONG length = 0;
        NTSTATUS status = WifiWdiEncodeAssociation(&association, port, version, &message, &length);
        if (NT_SUCCESS(status)) status = indicate(device, WDI_INDICATION_ASSOCIATION_RESULT, message, length);
        WifiWdiFree(message);
        ExFreePoolWithTag(sample, 'aW1N');
        return status;
    }
    size_t bytes = n1_wdi_associated(peer, cached ? &sample->entry : NULL, authorized, port,
                                      sample->message, sizeof(sample->message));
    NTSTATUS status = bytes ? indicate(device, WDI_INDICATION_ASSOCIATION_RESULT, sample->message, bytes) :
                              STATUS_DEVICE_DATA_ERROR;
    ExFreePoolWithTag(sample, 'aW1N');
    return status;
}

static NTSTATUS announce_association(WDFDEVICE device, const struct n1_wdi_peer *peer,
                                     const struct n1_bss_io *io, ULONG generation, ULONG index,
                                     BOOLEAN authorized, BOOLEAN *association_reported)
{
    struct n1_adapter *state = N1Adapter(device);
    WDI_MESSAGE_HEADER done = state->Task;
    /* WiFiCx can submit peer requests while handling the indication. */
    WdfSpinLockAcquire(state->Lock);
    RtlCopyMemory(state->Peer, peer->bssid, sizeof(state->Peer));
    state->AuthActive = TRUE;
    state->DataActive = authorized;
    WdfSpinLockRelease(state->Lock);
    NTSTATUS status = report_association(device, peer, authorized, done.PortId, io, generation, index);
    if (!NT_SUCCESS(status)) return status;
    *association_reported = TRUE;
    n1_set_link_state(state, TRUE, peer->channel > 14);
    done.Status = NDIS_STATUS_SUCCESS;
    return glass_connect_complete(device, &done);
}

static NDIS_STATUS probe_peer(WDFDEVICE device, const struct n1_wdi_peer *peer, BOOLEAN *announced,
                              UCHAR *pmk, ULONG index, ULONG generation,
                              ULONGLONG deadline, ULONG *result, ULONG *detail)
{
    struct n1_adapter *state = N1Adapter(device);
    const struct n1_bss_io io = {state->Registers, read_word, write_word};
    *result = N1_RUNTIME_IDLE;
    *detail = UINT32_MAX;
    if (state->HostData && read_word(state->Registers, N1_DATA_POLL) == 1)
        return STATUS_DEVICE_BUSY;
    write_word(state->Registers, N1_RUNTIME_BSS_SELECT, (ULONG)index);
    write_word(state->Registers, N1_RUNTIME_PROBE_GENERATION, generation);
    ULONG command = state->HostAuth ? N1_RUNTIME_HOST_ASSOCIATE : N1_RUNTIME_PROBE;
    BOOLEAN firmware_join = peer->open || pmk != NULL;
    if (peer->has_pmkid) {
        for (unsigned i = 0; i < N1_PMKID_WORDS; i++) {
            ULONG word;
            RtlCopyMemory(&word, peer->pmkid + i * sizeof(word), sizeof(word));
            write_word(state->Registers, N1_PMKID_DATA + i, word);
        }
        command = N1_RUNTIME_ASSOCIATE_PMKID;
    }
    if (peer->open) {
        command = N1_RUNTIME_ASSOCIATE_OPEN;
    } else if (pmk) {
        for (unsigned i = 0; i < N1_PMK_WORDS; i++) {
            ULONG word;
            RtlCopyMemory(&word, pmk + i * sizeof(word), sizeof(word));
            write_word(state->Registers, N1_PMK_DATA + i, word);
            RtlSecureZeroMemory(&word, sizeof(word));
        }
        RtlSecureZeroMemory(pmk, N1_PMK_BYTES);
        command = N1_RUNTIME_ASSOCIATE_PMK;
    }
    write_word(state->Registers, N1_RUNTIME_COMMAND, command);

    LARGE_INTEGER delay = {.QuadPart = -200000};
    /* The v18 firmware can stop a scan and retry JOIN before its association
     * and LEAVE timers run. The host can still abort at any poll. */
    BOOLEAN timed_out = FALSE, peer_active = FALSE, association_reported = FALSE;
    do {
        *result = read_word(state->Registers, N1_RUNTIME_RESULT);
        finish_keys(state, FALSE);
        if (*result != N1_RUNTIME_PENDING) {
            if (*result == N1_STATION_OK && state->HostData && (firmware_join || *announced)) {
                ULONG token = n1_data_guest_link(&io, peer->bssid);
                /* n1_station_connection_poll() returned OK only after the
                 * Windows supplicant completed M4 and installed both CCMP
                 * keys.  Mirror Glass's WDI link-state indication now so
                 * WLAN AutoConfig releases DHCP instead of leaving WLAN 2
                 * connected-but-unbound. */
                (void)n1_indicate_link_state(device, peer, state->Task.PortId);
                if (token && firmware_join && !peer_selection_cancelled(state)) {
                    peer_active = TRUE;
                    *announced = NT_SUCCESS(announce_association(device, peer, &io, generation, index,
                                                                 TRUE, &association_reported));
                }
                if (token && *announced) {
                    service_link(state, peer->bssid, token);
                } else if (token) {
                    write_word(state->Registers, N1_DATA_LEAVE, token);
                    cancel_pending(state);
                }
            }
            break;
        }
        timed_out = KeQueryInterruptTime() >= deadline;
        if (InterlockedCompareExchange(&state->Cancel, 0, 0) ||
            InterlockedCompareExchange(&state->KeyInstallFailed, 0, 0) || timed_out) {
            *result = cancel_pending(state);
            break;
        }
        if (!firmware_join && state->HostAuth && read_word(state->Registers, N1_AUTH_OPEN) == 1) {
            if (!*announced) {
                peer_active = TRUE;
                /* CONNECT completes on association. The controlled port remains closed. */
                if (!NT_SUCCESS(announce_association(device, peer, &io, generation, index,
                                                     FALSE, &association_reported))) {
                    *result = cancel_pending(state);
                    break;
                }
                *announced = TRUE;
                /* Once associated, allow a full handshake even after slow candidate selection. */
                deadline = KeQueryInterruptTime() + N1_STATION_HOST_AUTH_MS * 10000ULL;
            }
            /* Keep the handshake mailbox moving at the established data-link cadence. */
            delay.QuadPart = -10000;
            service_frames(state, peer->bssid, 0);
        }
        KeDelayExecutionThread(KernelMode, FALSE, &delay);
    } while (TRUE);
    if (peer_active) {
        WdfSpinLockAcquire(state->Lock);
        state->AuthActive = FALSE;
        state->DataActive = FALSE;
        RtlZeroMemory(state->Peer, sizeof(state->Peer));
        RtlSecureZeroMemory(&state->Rx, sizeof(state->Rx));
        RtlSecureZeroMemory(&state->Tx, sizeof(state->Tx));
        notify_locked(state);
        WdfSpinLockRelease(state->Lock);
        n1_set_link_state(state, FALSE, 0);
    }
    finish_keys(state, TRUE);
    if (association_reported) {
        UCHAR *message = NULL;
        ULONG length = 0;
        ULONG reason = InterlockedCompareExchange(&state->Cancel, 0, 0) ?
                       WDI_ASSOC_STATUS_DISASSOCIATED_BY_HOST :
                       WDI_ASSOC_STATUS_DISASSOCIATE_UNABLE_TO_MAINTAIN;
        NTSTATUS disassociated = WifiWdiEncodeDisassociation(peer->bssid, reason, state->Task.PortId,
                                                             glass_wdi_version(device), &message, &length);
        if (NT_SUCCESS(disassociated))
            (void)indicate(device, WDI_INDICATION_DISASSOCIATION, message, length);
        WifiWdiFree(message);
    }
    if (state->RegisterBytes >= N1_JT_END * sizeof(ULONG) &&
        read_word(state->Registers, N1_JT_CAPS) == N1_JOIN_TRACE_MAGIC) {
        DECLARE_CONST_UNICODE_STRING(trace_name, L"N1JoinCommands");
        ULONG rows[2 + 3 * N1_JOIN_TRACE_ROWS];
        ULONG total = read_word(state->Registers, N1_JT_TOTAL);
        ULONG count = min(total, N1_JOIN_TRACE_ROWS);
        rows[0] = state->Task.TransactionId;
        rows[1] = total;
        for (ULONG i = 0; i < count; i++) {
            write_word(state->Registers, N1_JT_SELECT, total - count + i);
            for (ULONG j = 0; j < 3; j++)
                rows[2 + i * 3 + j] = read_word(state->Registers, N1_JT_RING + j);
        }
        save_report(device, &trace_name, (2 + 3 * count) * sizeof(ULONG), rows);
    }
    if (state->RegisterBytes >= N1_M1_END * sizeof(ULONG) &&
        read_word(state->Registers, N1_M1_CAPS) == N1_M1_MAGIC) {
        DECLARE_CONST_UNICODE_STRING(rx_name, L"N1M1Receive");
        ULONG rx[1 + N1_M1_END - N1_M1_RX + 2];
        rx[0] = state->Task.TransactionId;
        for (ULONG i = N1_M1_RX; i < N1_M1_END; i++)
            rx[1 + i - N1_M1_RX] = read_word(state->Registers, i);
        rx[RTL_NUMBER_OF(rx)-2] = state->HostRxDelivered;
        rx[RTL_NUMBER_OF(rx)-1] = state->HostTxSubmitted;
        save_report(device, &rx_name, sizeof(rx), rx);
    }
    if (state->RegisterBytes >= N1_CR207_END * sizeof(ULONG) &&
        read_word(state->Registers, N1_CR207_CAPS) == N1_CR207_MAGIC) {
        DECLARE_CONST_UNICODE_STRING(cr_name, L"N1CR207");
        ULONG report[1 + N1_CR207_END - N1_CR207_POLLS];
        report[0] = state->Task.TransactionId;
        for (unsigned i = N1_CR207_POLLS; i < N1_CR207_END; i++)
            report[1 + i - N1_CR207_POLLS] = read_word(state->Registers, i);
        save_report(device, &cr_name, sizeof(report), report);
    }
    *detail = read_word(state->Registers, N1_RUNTIME_PROBE_DETAIL);
    if (InterlockedCompareExchange(&state->Cancel, 0, 0))
        return NDIS_STATUS_REQUEST_ABORTED;
    if (InterlockedCompareExchange(&state->KeyInstallFailed, 0, 0))
        return NDIS_STATUS_NOT_SUPPORTED;
    if (timed_out || *result == N1_STATION_TIMEOUT || *result == N1_RUNTIME_PENDING)
        return STATUS_IO_TIMEOUT;
    if (*result == N1_STATION_CANCELLED) return NDIS_STATUS_REQUEST_ABORTED;
    /* Association alone leaves the network unauthorized. */
    return NDIS_STATUS_FAILURE;
}


static NDIS_STATUS connect_candidates(WDFDEVICE device, USHORT port, ULONG *result, ULONG *detail, BOOLEAN *announced)
{
    struct n1_adapter *state = N1Adapter(device);
    if (state->PeerStatus != N1_WDI_CONNECT_OK)
        return state->PeerStatus == N1_WDI_CONNECT_INVALID ? NDIS_STATUS_INVALID_DATA : NDIS_STATUS_NOT_SUPPORTED;
    if (read_word(state->Registers, N1_RUNTIME_PROBE_CAPS) != N1_RUNTIME_PROBE_MAGIC)
        return NDIS_STATUS_ADAPTER_NOT_READY;
    if (read_word(state->Registers, N1_RUNTIME_RESULT) == N1_RUNTIME_PENDING)
        return STATUS_DEVICE_BUSY;
    const ULONGLONG deadline = KeQueryInterruptTime() + 250000000ULL;
    ULONG generation = read_word(state->Registers, N1_RUNTIME_BSS_GENERATION);
    ULONG count = read_word(state->Registers, N1_RUNTIME_BSS_COUNT);
    const struct n1_bss_io io = {state->Registers, read_word, write_word};
    UCHAR indices[N1_RUNTIME_BSS_MAX];
    if (!n1_wdi_match_cached_peers(&state->Candidates, &io, generation, count, indices,
                                   peer_selection_cancelled, state))
        return peer_selection_cancelled(state) ? NDIS_STATUS_REQUEST_ABORTED : NDIS_STATUS_NOT_ACCEPTED;
    NDIS_STATUS status = NDIS_STATUS_NOT_ACCEPTED;
    for (unsigned rank = 0; rank < state->Candidates.count; rank++) {
        if (indices[rank] == UINT8_MAX)
            continue;
        if (peer_selection_cancelled(state))
            return NDIS_STATUS_REQUEST_ABORTED;
        if (KeQueryInterruptTime() >= deadline)
            return STATUS_IO_TIMEOUT;
        if (read_word(state->Registers, N1_RUNTIME_BSS_GENERATION) != generation)
            return NDIS_STATUS_ADAPTER_NOT_READY;
        const struct n1_wdi_peer *peer = &state->Candidates.entries[rank];
        if ((peer->has_pmkid && !state->PmkidJoin) || (peer->open && !state->OpenJoin))
            continue;
        UCHAR pmk[N1_PMK_BYTES];
        BOOLEAN firmware_wpa2 = FALSE;
        status = probe_peer(device, peer, announced, firmware_wpa2 ? pmk : NULL,
                            indices[rank], generation, deadline, result, detail);
        if (firmware_wpa2)
            RtlSecureZeroMemory(pmk, sizeof(pmk));
        if (*announced) return status;
        if (status == NDIS_STATUS_REQUEST_ABORTED)
            return status;
        UCHAR message[N1_WDI_FAILED_ASSOC_BYTES];
        size_t bytes = n1_wdi_failed_association(peer, port, (enum n1_station_result)*result,
                                                  *detail, message, sizeof(message));
        if (bytes) {
            NTSTATUS reported = indicate(device, WDI_INDICATION_ASSOCIATION_RESULT, message, bytes);
            if (!NT_SUCCESS(reported)) return reported;
        }
        /* Try another BSSID only after the radio accepted JOIN and its
         * completion event explicitly rejected this association. */
        if (firmware_wpa2 || *result != N1_STATION_REJECTED || (*detail & 0xffff) != 0 ||
            (*detail >> 16) == UINT16_MAX || (*detail >> 16) == 0)
            break;
    }
    return status;
}

VOID N1RunTask(WDFWORKITEM work)
{
    WDFDEVICE device = (WDFDEVICE)WdfWorkItemGetParentObject(work);
    struct n1_adapter *state = N1Adapter(device);
    WDI_MESSAGE_HEADER done = state->Task;
    UINT16 id = state->TaskId;
    BOOLEAN announced = FALSE;
    if (id == WDI_TASK_CONNECT) {
        ULONG result = N1_RUNTIME_IDLE, detail = UINT32_MAX;
        state->SubmittedKeyMask = 0;
        InterlockedExchange(&state->KeyInstallFailed, 0);
        state->HostRxDelivered = state->HostTxSubmitted = 0;
        state->DataRxDelivered = state->DataTxSubmitted = 0;
        done.Status = connect_candidates(device, done.PortId, &result, &detail, &announced);
        if (state->HostAuth)
            trace_event(state, N1_WLAN_HOST_AUTH, id, done.Status, state->HostRxDelivered, state->HostTxSubmitted);
        if (state->HostData)
            trace_event(state, N1_WLAN_HOST_DATA, id, done.Status, state->DataRxDelivered, state->DataTxSubmitted);
        /* The handshake outcome was recorded separately. This record describes
         * the actual completion previously delivered for WDI_TASK_CONNECT. */
        if (announced) done.Status = NDIS_STATUS_SUCCESS;
        DECLARE_CONST_UNICODE_STRING(name, L"N1WlanConnect");
        ULONG report[] = {1, done.TransactionId, done.Status, state->PeerStatus, result,
                          detail & 0xffff, detail >> 16};
        WdfSpinLockAcquire(state->Lock);
        RtlCopyMemory(state->Trace.connect, report, sizeof(report));
        WdfSpinLockRelease(state->Lock);
        save_report(device, &name, sizeof(report), report);
    } else {
        struct scan_delivery *sample = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*sample), 'sW1N');
        done.Status = NDIS_STATUS_RESOURCES;
        ULONG published = 0, result = N1_RUNTIME_IDLE, reports = 0, cached = 0, skipped = 0;
        if (sample) {
            done.Status = scan_radio(device, done.PortId, sample);
            published = sample->Sent;
            result = sample->Result;
            reports = sample->Reports;
            cached = sample->Cached;
            skipped = sample->Skipped;
            ExFreePoolWithTag(sample, 'sW1N');
        }
        DECLARE_CONST_UNICODE_STRING(name, L"N1WlanScan");
        ULONG report[] = {1, done.TransactionId, done.Status, published};
        WdfSpinLockAcquire(state->Lock);
        RtlCopyMemory(state->Trace.scan, report, sizeof(report));
        state->Trace.scan_result = result;
        state->Trace.scan_reports = reports;
        state->Trace.scan_cache = cached;
        state->Trace.scan_skipped = skipped;
        WdfSpinLockRelease(state->Lock);
        save_report(device, &name, sizeof(report), report);
    }
    trace_event(state, N1_WLAN_COMPLETE, id, done.Status, done.TransactionId, 0);
    WdfSpinLockAcquire(state->Lock);
    WDI_MESSAGE_HEADER disconnect = state->Disconnect;
    BOOLEAN disconnect_pending = state->DisconnectPending;
    state->DisconnectPending = FALSE;
    state->TaskId = 0;
    WdfSpinLockRelease(state->Lock);
    if (disconnect_pending) {
        disconnect.Status = NDIS_STATUS_SUCCESS;
        indicate(device, WDI_TASK_DISCONNECT, &disconnect, sizeof(disconnect));
    }
    if (!announced) indicate(device, id, &done, sizeof(done));
}

static NTSTATUS set_capabilities(WDFDEVICE device)
{
    WIFI_DEVICE_CAPABILITIES radio;
    WIFI_DEVICE_CAPABILITIES_INIT(&radio);
    radio.HardwareRadioState = radio.SoftwareRadioState = TRUE;
    radio.NumRxStreams = radio.NumTxStreams = radio.NumRadios = 1;
    NTSTATUS status = WifiDeviceSetDeviceCapabilities(device, &radio);
    if (!NT_SUCCESS(status)) return status;

    WIFI_STATION_CAPABILITIES station;
    WIFI_STATION_CAPABILITIES_INIT(&station);
    DOT11_AUTH_CIPHER_PAIR algorithms[] = {
        {DOT11_AUTH_ALGO_RSNA_PSK, DOT11_CIPHER_ALGO_CCMP}, {DOT11_AUTH_ALGO_80211_OPEN, DOT11_CIPHER_ALGO_NONE}
    };
    station.ScanSSIDListSize = station.DesiredSSIDListSize = 1;
    station.PrivacyExemptionListSize = 2;
    station.UnicastAlgorithmsList = station.MulticastDataAlgorithmsList = algorithms;
    station.NumSupportedUnicastAlgorithms = station.NumSupportedMulticastDataAlgorithms =
        N1Adapter(device)->OpenJoin ? RTL_NUMBER_OF(algorithms) : 1;
    status = WifiDeviceSetStationCapabilities(device, &station);
    if (!NT_SUCCESS(status)) return status;

    WDI_PHY_TYPE erp = WDI_PHY_TYPE_ERP, ofdm = WDI_PHY_TYPE_OFDM;
    UINT32 width = 20;
    const UINT32 channels[] = {36,40,44,48,52,56,60,64,100,104,108,112,116,120,124,128,132,136,140,144,149,153,157,161,165};
    WDI_CHANNEL_MAPPING_ENTRY two[13], five[RTL_NUMBER_OF(channels)];
    for (unsigned i = 0; i < RTL_NUMBER_OF(two); i++) two[i] = (WDI_CHANNEL_MAPPING_ENTRY){i + 1, 2412 + i * 5};
    for (unsigned i = 0; i < RTL_NUMBER_OF(five); i++) five[i] = (WDI_CHANNEL_MAPPING_ENTRY){channels[i], 5000 + channels[i] * 5};
    WIFI_BAND_INFO bands[] = {
        {WDI_BAND_ID_2400, TRUE, 1, &erp, RTL_NUMBER_OF(two), two, 1, &width},
        {WDI_BAND_ID_5000, TRUE, 1, &ofdm, RTL_NUMBER_OF(five), five, 1, &width}
    };
    WIFI_BAND_CAPABILITIES config;
    WIFI_BAND_CAPABILITIES_INIT(&config);
    config.NumBands = RTL_NUMBER_OF(bands);
    config.BandInfoList = bands;
    status = WifiDeviceSetBandCapabilities(device, &config);
    if (!NT_SUCCESS(status)) return status;
    WIFI_PHY_INFO phy[] = {{.PhyType = erp}, {.PhyType = ofdm}};
    for (unsigned i = 0; i < RTL_NUMBER_OF(phy); i++) {
        const USHORT rates[] = {12,18,24,36,48,72,96,108};
        phy[i].NumberDataRateEntries = RTL_NUMBER_OF(rates);
        for (unsigned j = 0; j < RTL_NUMBER_OF(rates); j++)
            phy[i].DataRateList[j] = (WDI_DATA_RATE_ENTRY){WDI_DATA_RATE_RX_RATE | WDI_DATA_RATE_TX_RATE, rates[j]};
    }
    WIFI_PHY_CAPABILITIES phy_caps;
    WIFI_PHY_CAPABILITIES_INIT(&phy_caps);
    phy_caps.NumPhyTypes = RTL_NUMBER_OF(phy);
    phy_caps.PhyInfoList = phy;
    return WifiDeviceSetPhyCapabilities(device, &phy_caps);
}

NTSTATUS N1PrepareWlan(WDFDEVICE device, WDFCMRESLIST raw, WDFCMRESLIST resources)
{
    UNREFERENCED_PARAMETER(raw);
    struct n1_adapter *state = N1Adapter(device);
    PHYSICAL_ADDRESS bar = {0};
    state->SharedFirstWord = 0;
    for (ULONG i = 0; i < WdfCmResourceListGetCount(resources); i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR resource = WdfCmResourceListGetDescriptor(resources, i);
        if (!resource || resource->Type != CmResourceTypeMemory || resource->u.Memory.Length < N1_WLAN_BYTES)
            continue;
        if (state->Registers) return STATUS_DEVICE_CONFIGURATION_ERROR;
        bar = resource->u.Memory.Start;
        state->ResourceBytes = resource->u.Memory.Length;
        /* The mailbox is one register window.  Map everything the 15-word
         * diagnostic extension (and the host key mailbox inside it) can use;
         * every later capability read is still bounded by RegisterBytes. */
        state->RegisterBytes = min(resource->u.Memory.Length,
                                   (SIZE_T)N1_RUNTIME_END * sizeof(ULONG));
        state->Registers = MmMapIoSpaceEx(resource->u.Memory.Start, state->RegisterBytes, PAGE_READWRITE | PAGE_NOCACHE);
        if (!state->Registers) return STATUS_INSUFFICIENT_RESOURCES;
        /* A new RXC boot maps an 8 KiB normal-memory arena inside the 64 KiB Alpha BAR
         * at this offset. Its first word is a magic; an old boot has no such
         * mapping and the driver keeps using the per-word mailbox. */
        if (resource->u.Memory.Length >= (N1_DATA_SHARED_OFFSET + N1_DATA_SHARED_SIZE)) {
            PHYSICAL_ADDRESS shared_start;
            shared_start.QuadPart = resource->u.Memory.Start.QuadPart + N1_DATA_SHARED_OFFSET;
            /* Keep this one cached, unlike the MMIO register window: the
             * EL2 owns the same bytes with normal cacheable mappings. */
            state->SharedMapping = MmMapIoSpaceEx(shared_start, N1_DATA_SHARED_SIZE,
                                                  PAGE_READWRITE);
            if (state->SharedMapping != NULL) {
                state->SharedFirstWord = *(volatile ULONG *)state->SharedMapping;
                if (state->SharedFirstWord == N1_DATA_SHARED_MAGIC)
                    state->SharedMailbox = (struct n1_data_mailbox *)
                        ((PUCHAR)state->SharedMapping + N1_DATA_SHARED_MAILBOX_OFFSET);
            }
            if (state->SharedMapping != NULL && state->SharedMailbox == NULL) {
                MmUnmapIoSpace(state->SharedMapping, N1_DATA_SHARED_SIZE);
                state->SharedMapping = NULL;
            }
        }
    }
    if (!state->Registers || read_word(state->Registers, N1_RUNTIME_SIGNATURE) != N1_RUNTIME_MAGIC ||
        read_word(state->Registers, N1_RUNTIME_BSS_CAPS) != N1_RUNTIME_BSS_MAGIC)
        return STATUS_DEVICE_NOT_READY;
    state->HostAuth = state->RegisterBytes >= N1_AUTH_END * sizeof(ULONG) &&
                      read_word(state->Registers, N1_AUTH_CAPS) == N1_RUNTIME_AUTH_MAGIC;
    state->HostData = state->HostAuth && state->RegisterBytes >= N1_DATA_END * sizeof(ULONG) &&
                      read_word(state->Registers, N1_DATA_CAPS) == N1_RUNTIME_DATA_MAGIC;
    state->HostKey = state->HostData && state->RegisterBytes >= N1_HOST_KEY_END * sizeof(ULONG) &&
                     n1_host_key_available(&(struct n1_host_key_io){state->Registers, host_key_read,
                                                                         host_key_write});
    state->PmkidJoin = state->HostData && state->RegisterBytes >= N1_PMKID_END * sizeof(ULONG) &&
                       read_word(state->Registers, N1_PMKID_CAPS) == N1_RUNTIME_PMKID_MAGIC;
    state->OpenJoin = state->HostData && state->RegisterBytes >= N1_OPEN_END * sizeof(ULONG) &&
                      read_word(state->Registers, N1_OPEN_CAPS) == N1_RUNTIME_OPEN_MAGIC;
    state->PmkJoin = state->HostData && state->RegisterBytes >= N1_PMK_END * sizeof(ULONG) &&
                     read_word(state->Registers, N1_PMK_CAPS) == N1_RUNTIME_PMK_MAGIC;
    state->BootShared = state->RegisterBytes >= N1_RUNTIME_END * sizeof(ULONG) &&
                        read_word(state->Registers, N1_RUNTIME_CAPS) == N1_RUNTIME_SHARED_BOOT_MAGIC;
    DECLARE_CONST_UNICODE_STRING(transport_name, L"N1WlanTransport");
    ULONG transport[] = {1, state->HostAuth, state->HostData};
    save_report(device, &transport_name, sizeof(transport), transport);
    {
        DECLARE_CONST_UNICODE_STRING(shared_name, L"N1WlanShared");
        ULONG shared[] = {1, state->SharedMailbox != NULL, (ULONG)state->ResourceBytes,
                          state->BootShared, state->SharedFirstWord, bar.LowPart, (ULONG)bar.HighPart};
        save_report(device, &shared_name, sizeof(shared), shared);
    }
    ULONG low = read_word(state->Registers, N1_RUNTIME_MAC_LOW), high = read_word(state->Registers, N1_RUNTIME_MAC_HIGH);
    if ((low & 1) || !(low | high) || high > 0xffff) return STATUS_DEVICE_DATA_ERROR;
    RtlCopyMemory(state->Address, &low, 4);
    RtlCopyMemory(state->Address + 4, &high, 2);
    NTSTATUS status = set_capabilities(device);
    if (NT_SUCCESS(status))
        (void)WdfDriverOpenParametersRegistryKey(WdfDeviceGetDriver(device), KEY_SET_VALUE,
                                                 WDF_NO_OBJECT_ATTRIBUTES, &state->TraceKey);
    return status;
}

NTSTATUS N1ReleaseWlan(WDFDEVICE device, WDFCMRESLIST resources)
{
    UNREFERENCED_PARAMETER(resources);
    struct n1_adapter *state = N1Adapter(device);
    if (state->SharedMapping) MmUnmapIoSpace(state->SharedMapping, N1_DATA_SHARED_SIZE);
    state->SharedMapping = NULL;
    state->SharedMailbox = NULL;
    if (state->Registers) MmUnmapIoSpace(state->Registers, state->RegisterBytes);
    state->Registers = NULL;
    if (state->TraceKey) WdfRegistryClose(state->TraceKey);
    state->TraceKey = NULL;
    return STATUS_SUCCESS;
}

NTSTATUS N1StartWlan(WDFDEVICE device, WDF_POWER_DEVICE_STATE previous)
{
    UNREFERENCED_PARAMETER(previous);
    struct n1_adapter *state = N1Adapter(device);
    WdfSpinLockAcquire(state->Lock);
    state->Ready = TRUE;
    WdfTimerStart(state->TraceTimer, WDF_REL_TIMEOUT_IN_MS(500));
    WdfSpinLockRelease(state->Lock);
    return STATUS_SUCCESS;
}

NTSTATUS N1StopWlan(WDFDEVICE device, WDF_POWER_DEVICE_STATE target)
{
    UNREFERENCED_PARAMETER(target);
    struct n1_adapter *state = N1Adapter(device);
    WdfSpinLockAcquire(state->Lock);
    state->Ready = FALSE;
    clear_staged_pmk(state);
    state->PmkWaiting = FALSE;
    InterlockedExchange(&state->Cancel, 1);
    WdfSpinLockRelease(state->Lock);
    WdfTimerStop(state->TraceTimer, TRUE);
    WdfWorkItemFlush(state->Work);
    WdfSpinLockAcquire(state->Lock);
    state->TaskId = 0;
    WdfSpinLockRelease(state->Lock);
    return STATUS_SUCCESS;
}

static void drop_queue(const NET_RING_COLLECTION *rings)
{
    NET_RING *packets = NetRingCollectionGetPacketRing(rings);
    NET_RING *fragments = NetRingCollectionGetFragmentRing(rings);
    while (packets->BeginIndex != packets->EndIndex) {
        NetRingGetPacketAtIndex(packets, packets->BeginIndex)->Ignore = 1;
        packets->BeginIndex = NetRingIncrementIndex(packets, packets->BeginIndex);
    }
    fragments->BeginIndex = fragments->EndIndex;
}
typedef struct { struct n1_adapter *State; } N1_ADAPTER_OWNER;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(N1_ADAPTER_OWNER, N1Owner)

/* WiFiCx destroys the station adapter before release-hardware.  Forget the
 * handle in the owner so link-state updates cannot touch a deleted adapter. */
static VOID N1AdapterCleanup(WDFOBJECT Object)
{
    N1_ADAPTER_OWNER *owner = N1Owner(Object);
    if (owner->State && owner->State->Adapter == (NETADAPTER)Object)
        owner->State->Adapter = NULL;
}

typedef struct { struct n1_adapter *State; NET_EXTENSION Va, Exemption; BOOLEAN Receive; } N1_QUEUE;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(N1_QUEUE, N1Queue)

static void tx_advance(NETPACKETQUEUE queue)
{
    N1_QUEUE *q = N1Queue(queue);
    struct n1_adapter *state = q->State;
    const NET_RING_COLLECTION *rings = NetTxQueueGetRingCollection(queue);
    NET_RING *packets = NetRingCollectionGetPacketRing(rings);
    NET_RING *fragments = NetRingCollectionGetFragmentRing(rings);
    while (packets->BeginIndex != packets->EndIndex) {
        NET_PACKET *packet = NetRingGetPacketAtIndex(packets, packets->BeginIndex);
        WdfSpinLockAcquire(state->Lock);
        struct n1_frame *tail = n1_frame_tail(&state->Tx, state->DataActive);
        if (state->AuthActive && !tail && !packet->Ignore) {
            state->TxBlocked = TRUE;
            WdfSpinLockRelease(state->Lock);
            break;
        }
        state->TxBlocked = FALSE;
        unsigned total = 0;
        BOOLEAN copy = tail && state->AuthActive && !packet->Ignore && q->Va.Enabled;
        if (copy && q->Exemption.Enabled) {
            UCHAR action = WifiExtensionGetExemptionAction(&q->Exemption, packets->BeginIndex)->ExemptionAction;
            /* The data ring uses the installed key. The handshake ring sends
             * only explicitly exempt unicast EAPOL to the associated AP. */
            if (state->DataActive)
                copy = action == WDI_EXEMPT_NO_EXEMPTION || action == WDI_EXEMPT_ON_KEY_MAPPING_KEY_UNAVAILABLE;
            else
                copy = action == WDI_EXEMPT_ALWAYS || action == WDI_EXEMPT_ON_KEY_MAPPING_KEY_UNAVAILABLE;
        }
        UINT32 index = packet->FragmentIndex;
        for (unsigned i = 0; i < packet->FragmentCount; i++) {
            NET_FRAGMENT *f = NetRingGetFragmentAtIndex(fragments, index);
            if (copy && f->Offset <= f->Capacity && f->ValidLength <= f->Capacity - f->Offset &&
                f->ValidLength <= sizeof(tail->data) - total) {
                const void *src = NetExtensionGetFragmentVirtualAddress(&q->Va, index)->VirtualAddress;
                if (src) {
                    RtlCopyMemory(tail->data + total, (const UCHAR *)src + f->Offset, f->ValidLength);
                    total += f->ValidLength;
                } else copy = FALSE;
            } else copy = FALSE;
            index = NetRingIncrementIndex(fragments, index);
        }
        if (copy && total) {
            n1_frame_commit(&state->Tx, tail, (USHORT)total);
            if (state->DataActive && state->Tx.count == 1)
                (VOID)KeSetEvent(&state->TxReady, IO_NO_INCREMENT, FALSE);
        } else if (total) RtlSecureZeroMemory(tail->data, total);
        WdfSpinLockRelease(state->Lock);
        if (packet->FragmentCount) fragments->BeginIndex = index;
        packets->BeginIndex = NetRingIncrementIndex(packets, packets->BeginIndex);
    }
}
static void rx_advance(NETPACKETQUEUE queue)
{
    N1_QUEUE *q = N1Queue(queue);
    struct n1_adapter *state = q->State;
    const NET_RING_COLLECTION *rings = NetRxQueueGetRingCollection(queue);
    NET_RING *packets = NetRingCollectionGetPacketRing(rings);
    NET_RING *fragments = NetRingCollectionGetFragmentRing(rings);
    for (unsigned i = 0; i < N1_FRAME_DEPTH && q->Va.Enabled &&
         packets->BeginIndex != packets->EndIndex && fragments->BeginIndex != fragments->EndIndex; i++) {
        WdfSpinLockAcquire(state->Lock);
        struct n1_frame *rx = n1_frame_head(&state->Rx);
        if (!state->AuthActive || !rx) {
            WdfSpinLockRelease(state->Lock);
            break;
        }
        NET_PACKET *packet = NetRingGetPacketAtIndex(packets, packets->BeginIndex);
        NET_FRAGMENT *f = NetRingGetFragmentAtIndex(fragments, fragments->BeginIndex);
        void *dst = NetExtensionGetFragmentVirtualAddress(&q->Va, fragments->BeginIndex)->VirtualAddress;
        packet->FragmentIndex = fragments->BeginIndex;
        packet->FragmentCount = 1;
        f->Offset = 0;
        if (dst && rx->length <= f->Capacity) {
            RtlCopyMemory(dst, rx->data, rx->length);
            f->ValidLength = rx->length;
            /* FromDS with a 24-byte MAC and an 8-byte LLC/SNAP header. */
            packet->Layout = (NET_PACKET_LAYOUT){.Layer2Type = NetPacketLayer2TypeIeee80211, .Layer2HeaderLength = 24};
            packet->Ignore = 0;
            n1_frame_pop(&state->Rx);
            if (state->DataActive) state->DataRxDelivered++;
            else state->HostRxDelivered++;
        } else {
            /* Keep the frame for a usable fragment. */
            f->ValidLength = 0;
            packet->Ignore = 1;
        }
        WdfSpinLockRelease(state->Lock);
        fragments->BeginIndex = NetRingIncrementIndex(fragments, fragments->BeginIndex);
        packets->BeginIndex = NetRingIncrementIndex(packets, packets->BeginIndex);
    }
}

static void queue_cancel(NETPACKETQUEUE queue)
{
    drop_queue(N1Queue(queue)->Receive ? NetRxQueueGetRingCollection(queue) : NetTxQueueGetRingCollection(queue));
}

/* Serialize the one-shot notifications with queue stop and the frame producer. */
static void notify_locked(struct n1_adapter *state)
{
    if (state->RxNotify && state->RxQueue && state->Rx.count) {
        state->RxNotify = FALSE;
        NetRxQueueNotifyMoreReceivedPacketsAvailable(state->RxQueue);
    }
    if (state->TxNotify && state->TxQueue && state->TxBlocked &&
        n1_frame_tail(&state->Tx, state->DataActive)) {
        state->TxNotify = FALSE;
        NetTxQueueNotifyMoreCompletedPacketsAvailable(state->TxQueue);
    }
}

static void notification(NETPACKETQUEUE queue, BOOLEAN enable)
{
    N1_QUEUE *q = N1Queue(queue);
    WdfSpinLockAcquire(q->State->Lock);
    if (q->Receive) q->State->RxNotify = enable;
    else q->State->TxNotify = enable;
    /* Recheck after arming: the producer can run between advance and rearm. */
    if (enable) notify_locked(q->State);
    WdfSpinLockRelease(q->State->Lock);
}

static void queue_start(NETPACKETQUEUE queue)
{
    N1_QUEUE *q = N1Queue(queue);
    WdfSpinLockAcquire(q->State->Lock);
    if (q->Receive) q->State->RxQueue = queue;
    else q->State->TxQueue = queue;
    WdfSpinLockRelease(q->State->Lock);
}
static void queue_stop(NETPACKETQUEUE queue)
{
    N1_QUEUE *q = N1Queue(queue);
    WdfSpinLockAcquire(q->State->Lock);
    if (q->Receive) {
        q->State->RxQueue = NULL;
        q->State->RxNotify = FALSE;
    } else {
        q->State->TxQueue = NULL;
        q->State->TxBlocked = FALSE;
        q->State->TxNotify = FALSE;
    }
    WdfSpinLockRelease(q->State->Lock);
}

static NTSTATUS create_queue(NETADAPTER adapter, NETTXQUEUE_INIT *tx, NETRXQUEUE_INIT *rx)
{
    NET_PACKET_QUEUE_CONFIG config;
    NET_PACKET_QUEUE_CONFIG_INIT(&config, rx ? rx_advance : tx_advance, notification, queue_cancel);
    config.EvtStart = queue_start;
    config.EvtStop = queue_stop;
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, N1_QUEUE);
    NETPACKETQUEUE queue;
    NTSTATUS status = rx ? NetRxQueueCreate(rx, &attributes, &config, &queue) :
                           NetTxQueueCreate(tx, &attributes, &config, &queue);
    if (!NT_SUCCESS(status)) return status;
    N1_QUEUE *q = N1Queue(queue);
    q->State = N1Owner(adapter)->State;
    q->Receive = rx != NULL;
    NET_EXTENSION_QUERY query;
    NET_EXTENSION_QUERY_INIT(&query, NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_NAME,
                             NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_VERSION_1, NetExtensionTypeFragment);
    if (rx) NetRxQueueGetExtension(queue, &query, &q->Va);
    else {
        NetTxQueueGetExtension(queue, &query, &q->Va);
        NET_EXTENSION_QUERY_INIT(&query, NET_PACKET_EXTENSION_WIFI_EXEMPTION_ACTION_NAME,
                                 NET_PACKET_EXTENSION_WIFI_EXEMPTION_ACTION_VERSION_1, NetExtensionTypePacket);
        NetTxQueueGetExtension(queue, &query, &q->Exemption);
    }
    return q->Va.Enabled ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED;
}

NTSTATUS N1CreateTx(NETADAPTER adapter, NETTXQUEUE_INIT *init) { return create_queue(adapter, init, NULL); }
NTSTATUS N1CreateRx(NETADAPTER adapter, NETRXQUEUE_INIT *init) { return create_queue(adapter, NULL, init); }

/* The mailbox delivers every Ethernet frame and NDIS filters packet types per
 * binding.  Without receive-filter capabilities, NetAdapterCx rejects
 * OID_GEN_CURRENT_PACKET_FILTER, so TCP/IP keeps a zero filter and never sends
 * DHCP or sees replies even though WiFiCx reports the association as connected.
 * The Glass adapter configures the same callback and filter set. */
static VOID N1SetReceiveFilter(NETADAPTER Adapter, NETRECEIVEFILTER Handle)
{
    UNREFERENCED_PARAMETER(Adapter);
    UNREFERENCED_PARAMETER(Handle);
}

NTSTATUS N1CreateAdapter(WDFDEVICE device, NETADAPTER_INIT *init)
{
    NET_ADAPTER_DATAPATH_CALLBACKS callbacks;
    if (WifiAdapterInitGetType(init) != WIFI_ADAPTER_EXTENSIBLE_STATION)
        return STATUS_NOT_SUPPORTED;
    NET_ADAPTER_DATAPATH_CALLBACKS_INIT(&callbacks, N1CreateTx, N1CreateRx);
    NetAdapterInitSetDatapathCallbacks(init, &callbacks);
    NETADAPTER adapter;
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, N1_ADAPTER_OWNER);
    attributes.EvtCleanupCallback = N1AdapterCleanup;
    NTSTATUS status = NetAdapterCreate(init, &attributes, &adapter);
    if (!NT_SUCCESS(status)) return status;
    N1Owner(adapter)->State = N1Adapter(device);
    status = WifiAdapterInitialize(adapter);
    if (!NT_SUCCESS(status)) { WdfObjectDelete(adapter); return status; }
    NET_ADAPTER_LINK_LAYER_ADDRESS mac;
    NET_ADAPTER_LINK_LAYER_ADDRESS_INIT(&mac, 6, N1Adapter(device)->Address);
    NetAdapterSetPermanentLinkLayerAddress(adapter, &mac);
    NetAdapterSetCurrentLinkLayerAddress(adapter, &mac);
    NET_ADAPTER_LINK_LAYER_CAPABILITIES caps;
    NET_ADAPTER_LINK_LAYER_CAPABILITIES_INIT(&caps, N1_LINK_MAX_BPS, N1_LINK_MAX_BPS);
    NetAdapterSetLinkLayerCapabilities(adapter, &caps);
    NetAdapterSetLinkLayerMtuSize(adapter, 1500);
    NET_ADAPTER_TX_CAPABILITIES tx;
    NET_ADAPTER_RX_CAPABILITIES rx;
    NET_ADAPTER_TX_CAPABILITIES_INIT(&tx, 1);
    NET_ADAPTER_RX_CAPABILITIES_INIT_SYSTEM_MANAGED(&rx, 4096, 1);
    tx.FragmentRingNumberOfElementsHint = 512;
    rx.FragmentRingNumberOfElementsHint = 512;
    NetAdapterSetDataPathCapabilities(adapter, &tx, &rx);
    NET_ADAPTER_RECEIVE_FILTER_CAPABILITIES filter;
    NET_ADAPTER_RECEIVE_FILTER_CAPABILITIES_INIT(&filter, N1SetReceiveFilter);
    filter.SupportedPacketFilters = NetPacketFilterFlagDirected | NetPacketFilterFlagMulticast |
        NetPacketFilterFlagAllMulticast | NetPacketFilterFlagBroadcast | NetPacketFilterFlagPromiscuous;
    filter.MaximumMulticastAddresses = 32;
    NetAdapterSetReceiveFilterCapabilities(adapter, &filter);
    NET_ADAPTER_LINK_STATE link;
    NET_ADAPTER_LINK_STATE_INIT_DISCONNECTED(&link);
    NetAdapterSetLinkState(adapter, &link);
    N1Adapter(device)->Adapter = adapter;
    status = NetAdapterStart(adapter);
    if (!NT_SUCCESS(status)) WdfObjectDelete(adapter);
    return status;
}

NTSTATUS N1AddWlan(WDFDRIVER driver, PWDFDEVICE_INIT init)
{
    UNREFERENCED_PARAMETER(driver);
    NTSTATUS status = NetDeviceInitConfig(init);
    if (!NT_SUCCESS(status)) return status;
    status = WifiDeviceInitConfig(init);
    if (!NT_SUCCESS(status)) return status;
    WDF_PNPPOWER_EVENT_CALLBACKS callbacks;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&callbacks);
    callbacks.EvtDevicePrepareHardware = N1PrepareWlan;
    callbacks.EvtDeviceReleaseHardware = N1ReleaseWlan;
    callbacks.EvtDeviceD0Entry = N1StartWlan;
    callbacks.EvtDeviceD0Exit = N1StopWlan;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &callbacks);
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, N1_ADAPTER);
    WDFDEVICE device;
    status = WdfDeviceCreate(&init, &attributes, &device);
    if (!NT_SUCCESS(status)) return status;
    struct n1_adapter *state = N1Adapter(device);
    state->Radio = TRUE;
    KeInitializeEvent(&state->TxReady, SynchronizationEvent, FALSE);
    state->Trace.version = N1_WLAN_TRACE_VERSION;
    state->TraceSaved = UINT32_MAX;
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = device;
    status = WdfSpinLockCreate(&attributes, &state->Lock);
    if (!NT_SUCCESS(status)) return status;
    WDF_WORKITEM_CONFIG work;
    WDF_WORKITEM_CONFIG_INIT(&work, N1RunTask);
    work.AutomaticSerialization = FALSE;
    status = WdfWorkItemCreate(&work, &attributes, &state->Work);
    if (!NT_SUCCESS(status)) return status;
    WDF_TIMER_CONFIG timer;
    WDF_TIMER_CONFIG_INIT(&timer, N1FlushTrace);
    timer.AutomaticSerialization = FALSE;
    attributes.ExecutionLevel = WdfExecutionLevelPassive;
    status = WdfTimerCreate(&timer, &attributes, &state->TraceTimer);
    if (!NT_SUCCESS(status)) return status;
    WIFI_DEVICE_CONFIG wifi;
    WIFI_DEVICE_CONFIG_INIT(&wifi, WDI_VERSION_2_0_0, N1SendCommand, N1CreateAdapter, NULL);
    return WifiDeviceInitialize(device, &wifi);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT object, PUNICODE_STRING registry)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, N1AddWlan);
    return WdfDriverCreate(object, registry, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
