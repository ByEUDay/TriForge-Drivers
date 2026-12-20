/* SPDX-License-Identifier: MIT */
/* Versioned virtual Control BAR registers for the Windows scan diagnostic. */
#pragma once

#define N1_RUNTIME_BASE 0x9000u
#define N1_RUNTIME_MAGIC 0x3154524eu /* NRT1 */
#define N1_RUNTIME_IDLE 0xffffffffu
#define N1_RUNTIME_PENDING 8u
#define N1_WLAN_SUBSYSTEM 0x4e15106bu
#define N1_WLAN_PROBE_SUBSYSTEM 0x4e16106bu

enum n1_runtime_register {
    N1_RUNTIME_SIGNATURE, N1_RUNTIME_COMMAND, N1_RUNTIME_RESULT,
    N1_RUNTIME_REPORTS, N1_RUNTIME_REPORTS_2G, N1_RUNTIME_REPORTS_5G,
    N1_RUNTIME_WORDS
};

enum n1_runtime_command {
    N1_RUNTIME_SCAN = 1, N1_RUNTIME_CANCEL, N1_RUNTIME_PROBE, N1_RUNTIME_HOST_ASSOCIATE,
    N1_RUNTIME_ASSOCIATE_PMKID, N1_RUNTIME_ASSOCIATE_OPEN, N1_RUNTIME_ASSOCIATE_PMK
};

/* Optional stable BSS snapshot, available after a successful NRT1 scan. */
#define N1_RUNTIME_BSS_MAGIC 0x3153424eu /* NBS1 */
#define N1_RUNTIME_BSS_MAX 128u
#define N1_RUNTIME_BSS_FRAME_MAX 2048u

enum n1_runtime_bss_register {
    N1_RUNTIME_BSS_CAPS = N1_RUNTIME_WORDS,
    N1_RUNTIME_BSS_GENERATION, N1_RUNTIME_BSS_COUNT, N1_RUNTIME_BSS_DROPPED,
    N1_RUNTIME_BSS_SELECT, N1_RUNTIME_BSS_HEADER, N1_RUNTIME_BSS_RSSI,
    N1_RUNTIME_MAC_LOW, N1_RUNTIME_MAC_HIGH,
    N1_RUNTIME_BSS_DATA = 16,
    N1_RUNTIME_BSS_END = N1_RUNTIME_BSS_DATA + N1_RUNTIME_BSS_FRAME_MAX / 4
};

#define N1_RUNTIME_PROBE_MAGIC 0x3150414eu /* NAP1 */
#define N1_RUNTIME_PROBE_ASSOCIATED 9u
enum n1_runtime_probe_register {
    N1_RUNTIME_PROBE_CAPS = N1_RUNTIME_BSS_END,
    N1_RUNTIME_PROBE_GENERATION, N1_RUNTIME_PROBE_DETAIL, N1_RUNTIME_PROBE_END
};

/* Optional, serialized host WPA2 exchange. Poll RESULT to service the radio.
 * RX is held until acknowledged. A TX starts with its length, followed by
 * consecutive little-endian words and a commit. Check TX_STATUS for the result. */
#define N1_RUNTIME_AUTH_MAGIC 0x3141454eu
#define N1_AUTH_FRAME_MAX 1518u
#define N1_AUTH_FRAME_WORDS ((N1_AUTH_FRAME_MAX + 3u) / 4u)
enum n1_runtime_auth_register {
    N1_AUTH_CAPS = N1_RUNTIME_PROBE_END, N1_AUTH_OPEN, N1_AUTH_RX_LENGTH, N1_AUTH_RX_ACK,
    N1_AUTH_TX_LENGTH, N1_AUTH_TX_COMMIT, N1_AUTH_TX_STATUS,
    N1_AUTH_RX_DATA, N1_AUTH_TX_DATA = N1_AUTH_RX_DATA + N1_AUTH_FRAME_WORDS,
    N1_AUTH_END = N1_AUTH_TX_DATA + N1_AUTH_FRAME_WORDS
};
enum n1_auth_tx_status { N1_AUTH_TX_EMPTY, N1_AUTH_TX_WRITING, N1_AUTH_TX_QUEUED,
                         N1_AUTH_TX_POSTED, N1_AUTH_TX_INVALID };

/* Optional ordinary Ethernet port. Read POLL to service the queues. The same
 * window reads the retained RX frame and writes the staged TX frame. */
#define N1_RUNTIME_DATA_MAGIC 0x3144454eu
#define N1_DATA_FRAME_MAX 1518u
enum n1_runtime_data_register {
    N1_DATA_CAPS = N1_AUTH_END, N1_DATA_POLL, N1_DATA_RX_LENGTH, N1_DATA_RX_ACK,
    N1_DATA_TX_LENGTH, N1_DATA_TX_COMMIT, N1_DATA_TX_STATUS, N1_DATA_WINDOW,
    /* Read the current session token. Write it back to disconnect this session. */
    N1_DATA_LEAVE = N1_DATA_WINDOW + (N1_DATA_FRAME_MAX + 3u) / 4u,
    N1_DATA_BSSID_LOW, N1_DATA_BSSID_HIGH, N1_DATA_END
};
enum n1_mail_tx_status { N1_MAIL_TX_EMPTY, N1_MAIL_TX_WRITING, N1_MAIL_TX_QUEUED,
                         N1_MAIL_TX_POSTED, N1_MAIL_TX_INVALID };

/* Optional directly-mapped bulk data arena in the Alpha BAR.  The EL2 maps
 * this 8 KiB window to normal memory; the first word is magic and the host
 * accesses a struct n1_data_mailbox at MAILBOX_OFFSET through ordinary
 * loads/stores instead of four-byte MMIO traps.  The Alpha BAR resource is
 * only 64 KiB, so offset 0x8000 is the usable hole after the N1 register
 * window.  A build without the window returns the old per-word mailbox. */
#define N1_DATA_SHARED_MAGIC 0x3144484eu /* "NHD1" */
#define N1_DATA_SHARED_OFFSET 0x8000u    /* inside the 64 KiB Alpha BAR */
#define N1_DATA_SHARED_SIZE   0x2000u
#define N1_DATA_SHARED_MAILBOX_OFFSET 0x1000u

/* Optional JOIN metadata. Select a BSS, write its scan generation, write all
 * four words, then issue ASSOCIATE_PMKID. That attempt consumes the words. */
#define N1_RUNTIME_PMKID_MAGIC 0x31494d50u
#define N1_PMKID_BYTES 16u
#define N1_PMKID_WORDS (N1_PMKID_BYTES / 4)
enum n1_runtime_pmkid_register {
    N1_PMKID_CAPS = N1_DATA_END, N1_PMKID_DATA, N1_PMKID_END = N1_PMKID_DATA + N1_PMKID_WORDS
};
#define N1_RUNTIME_OPEN_MAGIC 0x314f504eu
enum n1_runtime_open_register { N1_OPEN_CAPS = N1_PMKID_END, N1_OPEN_END };

/* Firmware-managed WPA2. Select the BSS and generation, then write the PMK
 * once before ASSOCIATE_PMK. Reads from the key slots always return zero. */
#define N1_RUNTIME_PMK_MAGIC 0x314b4d50u
#define N1_PMK_BYTES 32u
#define N1_PMK_WORDS (N1_PMK_BYTES / 4)
enum n1_runtime_pmk_register {
    N1_PMK_CAPS = N1_OPEN_END, N1_PMK_DATA, N1_PMK_END = N1_PMK_DATA + N1_PMK_WORDS
};

/* Host key-install mailbox for WDI_SET_ADD_CIPHER_KEYS. The EL2 endpoint
 * forwards one 16-byte CCMP key at a time to AciSetMasterKey (0x30000) via
 * n1_station_install_key. Key words are write-only; the pair/group slots are
 * command status only and never return key material. */
#define N1_HOST_KEY_MAGIC 0x354b5845u
enum { N1_HOST_KEY_CAPS = N1_PMK_END, N1_HOST_KEY_BEGIN, N1_HOST_KEY_WORD0,
       N1_HOST_KEY_COMMIT = N1_HOST_KEY_WORD0 + 4, N1_HOST_KEY_PAIR, N1_HOST_KEY_GROUP, N1_HOST_KEY_END };
#define N1_TRACE_SUPPLICANT 0x53555050u
/* RX8 diagnostic bits, reported in the existing JOIN trace. No packet bytes. */
enum {
    N1_RX8_PREFIX_KEY = 1u, N1_RX8_M1_MATCH = 2u, N1_RX8_M1_ACK = 4u,
    N1_RX8_M2_QUEUED = 8u, N1_RX8_M2_POST = 16u, N1_RX8_M2_DONE = 32u,
    N1_RX8_M2_ERROR = 64u, N1_RX8_M3_MATCH = 128u
};
#define N1_JOIN_TRACE_ROWS 96u
#define N1_JOIN_TRACE_MAGIC 0x31544a4eu
enum { N1_JT_CAPS = N1_HOST_KEY_END, N1_JT_TOTAL, N1_JT_SELECT, N1_JT_RING,
       N1_JT_COMMAND, N1_JT_SEQUENCE_STATUS, N1_JT_END };
#define N1_M1_MAGIC 0x31584d4eu
enum { N1_M1_CAPS = N1_JT_END, N1_M1_RX, N1_M1_ETH, N1_M1_EAPOL, N1_M1_SEEN,
       N1_M1_MATCH, N1_M1_ACK, N1_M1_END };
#define N1_CR207_MAGIC 0x31585243u
enum { N1_CR207_CAPS = N1_M1_END, N1_CR207_POLLS, N1_CR207_FIRST_CR, N1_CR207_FIRST_TR,
       N1_CR207_LAST_CR, N1_CR207_LAST_TR, N1_CR207_PENDING, N1_CR207_BLOCKED,
       N1_CR207_INVALID, N1_CR207_NO_BUFFER, N1_CR207_NOTIFY_STAGE, N1_CR207_START_POST,
       N1_CR207_START_COMPLETE, N1_CR207_END };
#define N1_HOST_KEY_PENDING 0x10000u
#define N1_HOST_KEY_UNUSED 0xffffffffu

/* Boot-side capability of the shared data mailbox (new RXC boot only). */
#define N1_RUNTIME_CAPS N1_CR207_END
#define N1_RUNTIME_END (N1_RUNTIME_CAPS + 1)
#define N1_RUNTIME_SHARED_BOOT_MAGIC 0x31534842u /* "SHB1" */
