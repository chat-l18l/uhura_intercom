#ifndef UHURA_PLATFORM_ESP32_NET_WIFI_H
#define UHURA_PLATFORM_ESP32_NET_WIFI_H

#include "core/node_config.h"

#include <stdatomic.h>

/* =========================================================================
 * Wi-Fi Station (STA) for the UHURA box (docs/DESIGN_ESP32_BRINGUP.md B4a)
 *
 * - Credentials come only from NodeConfig (NVS namespace "uhura"); the IDF
 *   driver's own credential storage is disabled (CONFIG_ESP_WIFI_NVS_ENABLED=n
 *   + WIFI_STORAGE_RAM), so a factory reset leaves nothing behind (Inv. #7).
 * - WIFI_PS_NONE: modem power save would delay unicast/multicast by a DTIM
 *   interval (100..300 ms), unacceptable for real-time speech.
 * - Reconnect with exponential back-off (1 s .. 30 s), driven by WifiStation_poll()
 *   from the bring-up task; the IDF event task only updates atomics.
 * - Driver/netif objects are created once at init and never destroyed.
 * ========================================================================= */

enum {
    WIFI_BACKOFF_MIN_MS = 1000U,
    WIFI_BACKOFF_MAX_MS = 30000U,
    WIFI_SCAN_MAX_APS   = 20U     /* Strongest N networks are kept (sorted by RSSI) */
};

typedef enum {
    WIFI_STATE_OFF = 0,     /* Not started (no credentials) */
    WIFI_STATE_CONNECTING,
    WIFI_STATE_CONNECTED,   /* Associated AND got an IPv4 address */
    WIFI_STATE_BACKOFF      /* Disconnected, waiting to retry */
} WifiState;

typedef enum {
    WIFI_OK = 0,
    WIFI_ERR_INIT,
    WIFI_ERR_CONFIG,
    WIFI_ERR_START,
    WIFI_ERR_NO_CREDENTIALS,
    WIFI_ERR_SCAN
} WifiError;

typedef struct { uint32_t addr_be; } Ipv4AddrBe;  /* Network byte order as stored by lwIP */
typedef struct { int8_t dbm; } WifiRssi;

typedef enum {
    WIFI_SEC_OPEN = 0,
    WIFI_SEC_WEP,
    WIFI_SEC_WPA,
    WIFI_SEC_WPA2,
    WIFI_SEC_WPA_WPA2,
    WIFI_SEC_WPA3,
    WIFI_SEC_WPA2_WPA3,
    WIFI_SEC_ENTERPRISE,  /* Not supported by the intercom (no 802.1X credentials) */
    WIFI_SEC_OTHER
} WifiSecurity;

typedef struct {
    char         ssid[WIFI_SSID_MAX_CHARS + 1U]; /* Raw bytes, NUL-terminated */
    WifiRssi     rssi;
    uint8_t      channel;   /* 1..13 (ESP32 is 2.4 GHz only) */
    WifiSecurity security;
} WifiScanEntry;

typedef struct {
    WifiScanEntry entries[WIFI_SCAN_MAX_APS];
    uint8_t       count;        /* Entries kept */
    uint16_t      total_found;  /* Networks seen in total */
} WifiScanResult;

typedef struct {
    WifiState  state;
    Ipv4AddrBe ip;
    Ipv4AddrBe netmask;
    WifiRssi   rssi;          /* 0 when not connected */
    uint32_t   disconnects;
    uint8_t    last_reason;   /* wifi_err_reason_t of the last disconnect */
} WifiStatus;

typedef struct {
    void             *netif;           /* Opaque esp_netif_t* */
    _Atomic uint8_t   state;           /* WifiState, written by the IDF event task */
    _Atomic uint32_t  ip_be;
    _Atomic uint32_t  netmask_be;
    _Atomic uint32_t  disconnects;
    _Atomic uint8_t   last_reason;
    uint32_t          backoff_ms;      /* Bring-up task only */
    int64_t           retry_at_us;     /* Bring-up task only, 0 = not scheduled */
    bool              driver_started;
    bool              is_initialized;
} WifiStation_Owned;

/* One-time: netif, default event loop, Wi-Fi driver (RAM storage, STA mode) */
NODISCARD WifiError WifiStation_init(WifiStation_Owned *ctx);

/* (Re)connects with the credentials in cfg (stops a running session first) */
NODISCARD WifiError WifiStation_connect(WifiStation_Owned *ctx, const NodeConfig_Owned *cfg);

/* Call every ~20 ms: schedules and performs reconnects with back-off */
void WifiStation_poll(WifiStation_Owned *ctx);

NODISCARD WifiStatus WifiStation_status(const WifiStation_Owned *ctx);

/* Blocking 2.4 GHz scan (~2-3 s). Pauses reconnect attempts while scanning and
 * resumes them afterwards. Starts the radio scan-only if it was off. Only for
 * local diagnostics: a scan while connected briefly leaves the channel, so it
 * must not be used during a call. */
NODISCARD WifiError WifiStation_scan(WifiStation_Owned *ctx, WifiScanResult *out);

NODISCARD const char *WifiStation_security_name(WifiSecurity sec);

/* Disconnect + stop the radio (before a factory reset or credential change) */
void WifiStation_stop(WifiStation_Owned *ctx);

/* Diagnostics: drop the association; the normal back-off logic reconnects */
void WifiStation_force_reconnect(WifiStation_Owned *ctx);

NODISCARD const char *WifiStation_state_name(WifiState state);

#endif /* UHURA_PLATFORM_ESP32_NET_WIFI_H */
