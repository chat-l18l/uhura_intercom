#include "platform/esp32/net_wifi_esp32.h"

#include "esp_event.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"

#include <string.h>

static_assert(sizeof(((wifi_sta_config_t *)0)->ssid) >= WIFI_SSID_MAX_CHARS,
              "IDF SSID field must hold 32 bytes");
static_assert(sizeof(((wifi_sta_config_t *)0)->password) >= WIFI_PASS_MAX_CHARS + 1U,
              "IDF password field must hold 63 chars + NUL");

/* Zeroes a buffer that held a passphrase; volatile so it is not optimised away */
static void secure_zero(void *p, size_t n) {
    volatile uint8_t *b = (volatile uint8_t *)p;
    for (size_t i = 0U; i < n; ++i) {
        b[i] = 0U;
    }
}

static void on_wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
    WifiStation_Owned *ctx = (WifiStation_Owned *)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        /* Only connect when WifiStation_connect() asked for it (not for scan-only start) */
        if (atomic_load(&ctx->state) == (uint8_t)WIFI_STATE_CONNECTING) {
            (void)esp_wifi_connect();
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *d = (const wifi_event_sta_disconnected_t *)data;
        atomic_store(&ctx->last_reason, (d != NULL) ? (uint8_t)d->reason : 0U);
        atomic_fetch_add(&ctx->disconnects, 1U);
        atomic_store(&ctx->ip_be, 0U);
        /* Only retry if we did not stop on purpose */
        if (atomic_load(&ctx->state) != (uint8_t)WIFI_STATE_OFF) {
            atomic_store(&ctx->state, (uint8_t)WIFI_STATE_BACKOFF);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = (const ip_event_got_ip_t *)data;
        atomic_store(&ctx->netmask_be, (e != NULL) ? e->ip_info.netmask.addr : 0U);
        atomic_store(&ctx->ip_be, (e != NULL) ? e->ip_info.ip.addr : 0U);
        atomic_store(&ctx->state, (uint8_t)WIFI_STATE_CONNECTED);
    }
}

NODISCARD static WifiError apply_credentials(const NodeConfig_Owned *cfg) {
    if (!cfg->has_wifi) {
        return WIFI_ERR_NO_CREDENTIALS;
    }
    wifi_config_t wc;
    memset(&wc, 0, sizeof(wc));
    memcpy(wc.sta.ssid, cfg->wifi_ssid.text, strlen(cfg->wifi_ssid.text));
    memcpy(wc.sta.password, cfg->wifi_pass.text, strlen(cfg->wifi_pass.text));
    wc.sta.threshold.authmode = (cfg->wifi_pass.text[0] == '\0') ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;
    wc.sta.pmf_cfg.capable    = true;
    wc.sta.pmf_cfg.required   = false;
    const esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &wc);
    secure_zero(&wc, sizeof(wc));
    return (err == ESP_OK) ? WIFI_OK : WIFI_ERR_CONFIG;
}

NODISCARD WifiError WifiStation_init(WifiStation_Owned *ctx) {
    assert(ctx != NULL);
    memset(ctx, 0, sizeof(*ctx));
    ctx->backoff_ms = WIFI_BACKOFF_MIN_MS;

    if (esp_netif_init() != ESP_OK) {
        return WIFI_ERR_INIT;
    }
    const esp_err_t loop_err = esp_event_loop_create_default();
    if (loop_err != ESP_OK && loop_err != ESP_ERR_INVALID_STATE) { /* already created is fine */
        return WIFI_ERR_INIT;
    }
    esp_netif_t *netif = esp_netif_create_default_wifi_sta();
    if (netif == NULL) {
        return WIFI_ERR_INIT;
    }
    /* Recognisable DHCP hostname from the station name is a privacy leak on
     * shared networks; use a neutral fixed name instead. */
    (void)esp_netif_set_hostname(netif, "uhura-intercom");

    const wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    if (esp_wifi_init(&init_cfg) != ESP_OK ||
        esp_wifi_set_storage(WIFI_STORAGE_RAM) != ESP_OK ||
        esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK) {
        return WIFI_ERR_INIT;
    }
    if (esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi_event, ctx, NULL) != ESP_OK ||
        esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_wifi_event, ctx, NULL) != ESP_OK) {
        return WIFI_ERR_INIT;
    }
    ctx->netif = (void *)netif;
    atomic_store(&ctx->state, (uint8_t)WIFI_STATE_OFF);
    ctx->is_initialized = true;
    return WIFI_OK;
}

NODISCARD WifiError WifiStation_connect(WifiStation_Owned *ctx, const NodeConfig_Owned *cfg) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);
    if (ctx->driver_started) {
        WifiStation_stop(ctx);
    }
    const WifiError cerr = apply_credentials(cfg);
    if (cerr != WIFI_OK) {
        return cerr;
    }
    ctx->backoff_ms  = WIFI_BACKOFF_MIN_MS;
    ctx->retry_at_us = 0;
    atomic_store(&ctx->state, (uint8_t)WIFI_STATE_CONNECTING);
    if (esp_wifi_start() != ESP_OK) {
        atomic_store(&ctx->state, (uint8_t)WIFI_STATE_OFF);
        return WIFI_ERR_START;
    }
    ctx->driver_started = true;
    (void)esp_wifi_set_ps(WIFI_PS_NONE); /* After start: real-time latency */
    return WIFI_OK;
}

void WifiStation_poll(WifiStation_Owned *ctx) {
    assert(ctx != NULL);
    if (!ctx->is_initialized || !ctx->driver_started) {
        return;
    }
    const WifiState st = (WifiState)atomic_load(&ctx->state);
    if (st == WIFI_STATE_CONNECTED) {
        ctx->backoff_ms  = WIFI_BACKOFF_MIN_MS;
        ctx->retry_at_us = 0;
        return;
    }
    if (st != WIFI_STATE_BACKOFF) {
        return;
    }
    const int64_t now = esp_timer_get_time();
    if (ctx->retry_at_us == 0) {
        ctx->retry_at_us = now + (int64_t)ctx->backoff_ms * 1000;
        return;
    }
    if (now >= ctx->retry_at_us) {
        ctx->retry_at_us = 0;
        const uint32_t doubled = ctx->backoff_ms * 2U;
        ctx->backoff_ms = (doubled > WIFI_BACKOFF_MAX_MS) ? WIFI_BACKOFF_MAX_MS : doubled;
        atomic_store(&ctx->state, (uint8_t)WIFI_STATE_CONNECTING);
        (void)esp_wifi_connect();
    }
}

NODISCARD WifiStatus WifiStation_status(const WifiStation_Owned *ctx) {
    assert(ctx != NULL);
    WifiStatus s = {
        .state       = (WifiState)atomic_load(&ctx->state),
        .ip          = { .addr_be = atomic_load(&ctx->ip_be) },
        .netmask     = { .addr_be = atomic_load(&ctx->netmask_be) },
        .rssi        = { .dbm = 0 },
        .disconnects = atomic_load(&ctx->disconnects),
        .last_reason = atomic_load(&ctx->last_reason)
    };
    if (s.state == WIFI_STATE_CONNECTED) {
        wifi_ap_record_t ap;
        memset(&ap, 0, sizeof(ap));
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            s.rssi.dbm = ap.rssi;
        }
    }
    return s;
}

void WifiStation_stop(WifiStation_Owned *ctx) {
    assert(ctx != NULL);
    if (!ctx->is_initialized || !ctx->driver_started) {
        return;
    }
    atomic_store(&ctx->state, (uint8_t)WIFI_STATE_OFF); /* Before disconnect: no auto-retry */
    (void)esp_wifi_disconnect();
    (void)esp_wifi_stop();
    /* Also wipe the credentials the driver holds in RAM */
    wifi_config_t empty;
    memset(&empty, 0, sizeof(empty));
    (void)esp_wifi_set_config(WIFI_IF_STA, &empty);
    atomic_store(&ctx->ip_be, 0U);
    ctx->driver_started = false;
    ctx->retry_at_us    = 0;
}

NODISCARD const char *WifiStation_state_name(WifiState state) {
    switch (state) {
        case WIFI_STATE_OFF:        return "UIT";
        case WIFI_STATE_CONNECTING: return "VERBINDEN...";
        case WIFI_STATE_CONNECTED:  return "VERBONDEN";
        case WIFI_STATE_BACKOFF:    return "OPNIEUW PROBEREN";
        default:                    return "?";
    }
}

NODISCARD static WifiSecurity map_security(wifi_auth_mode_t m) {
    switch (m) {
        case WIFI_AUTH_OPEN:            return WIFI_SEC_OPEN;
        case WIFI_AUTH_WEP:             return WIFI_SEC_WEP;
        case WIFI_AUTH_WPA_PSK:         return WIFI_SEC_WPA;
        case WIFI_AUTH_WPA2_PSK:        return WIFI_SEC_WPA2;
        case WIFI_AUTH_WPA_WPA2_PSK:    return WIFI_SEC_WPA_WPA2;
        case WIFI_AUTH_WPA3_PSK:        return WIFI_SEC_WPA3;
        case WIFI_AUTH_WPA2_WPA3_PSK:   return WIFI_SEC_WPA2_WPA3;
        case WIFI_AUTH_WPA2_ENTERPRISE:
        case WIFI_AUTH_WPA3_ENTERPRISE:
        case WIFI_AUTH_WPA2_WPA3_ENTERPRISE:
        case WIFI_AUTH_WPA_ENTERPRISE:
        case WIFI_AUTH_WPA3_ENT_192:    return WIFI_SEC_ENTERPRISE;
        default:                        return WIFI_SEC_OTHER;
    }
}

NODISCARD WifiError WifiStation_scan(WifiStation_Owned *ctx, WifiScanResult *out) {
    assert(ctx != NULL);
    assert(out != NULL);
    memset(out, 0, sizeof(*out));
    if (!ctx->is_initialized) {
        return WIFI_ERR_INIT;
    }

    const WifiState before = (WifiState)atomic_load(&ctx->state);
    /* Park the state machine: no handler/poll reconnects while the radio scans */
    atomic_store(&ctx->state, (uint8_t)WIFI_STATE_OFF);
    ctx->retry_at_us = 0;
    if (!ctx->driver_started) {
        if (esp_wifi_start() != ESP_OK) {
            return WIFI_ERR_START;
        }
        ctx->driver_started = true;
        (void)esp_wifi_set_ps(WIFI_PS_NONE);
    } else if (before != WIFI_STATE_CONNECTED) {
        (void)esp_wifi_disconnect(); /* Abort a pending connect attempt */
    }

    wifi_scan_config_t sc;
    memset(&sc, 0, sizeof(sc));
    sc.show_hidden = false;
    sc.scan_type   = WIFI_SCAN_TYPE_ACTIVE;
    const esp_err_t serr = esp_wifi_scan_start(&sc, true); /* Blocking, ~2-3 s */

    uint16_t total = 0U;
    WifiError result = WIFI_ERR_SCAN;
    if (serr == ESP_OK && esp_wifi_scan_get_ap_num(&total) == ESP_OK) {
        wifi_ap_record_t recs[WIFI_SCAN_MAX_APS];
        uint16_t n = (uint16_t)WIFI_SCAN_MAX_APS;
        memset(recs, 0, sizeof(recs));
        if (esp_wifi_scan_get_ap_records(&n, recs) == ESP_OK) { /* Sorted by RSSI, frees the list */
            for (uint16_t i = 0U; i < n; ++i) {
                WifiScanEntry *e = &out->entries[i];
                memcpy(e->ssid, recs[i].ssid, WIFI_SSID_MAX_CHARS);
                e->ssid[WIFI_SSID_MAX_CHARS] = '\0';
                e->rssi     = (WifiRssi){ .dbm = recs[i].rssi };
                e->channel  = recs[i].primary;
                e->security = map_security(recs[i].authmode);
            }
            out->count       = (uint8_t)n;
            out->total_found = total;
            result = WIFI_OK;
        }
    }
    (void)esp_wifi_clear_ap_list();

    /* Resume: connected stays connected; with credentials, retry after back-off */
    if (before == WIFI_STATE_CONNECTED) {
        atomic_store(&ctx->state, (uint8_t)WIFI_STATE_CONNECTED);
    } else if (before != WIFI_STATE_OFF) {
        atomic_store(&ctx->state, (uint8_t)WIFI_STATE_BACKOFF);
    }
    return result;
}

NODISCARD const char *WifiStation_security_name(WifiSecurity sec) {
    switch (sec) {
        case WIFI_SEC_OPEN:       return "OPEN";
        case WIFI_SEC_WEP:        return "WEP";
        case WIFI_SEC_WPA:        return "WPA";
        case WIFI_SEC_WPA2:       return "WPA2";
        case WIFI_SEC_WPA_WPA2:   return "WPA/WPA2";
        case WIFI_SEC_WPA3:       return "WPA3";
        case WIFI_SEC_WPA2_WPA3:  return "WPA2/WPA3";
        case WIFI_SEC_ENTERPRISE: return "ENTERPRISE";
        case WIFI_SEC_OTHER:
        default:                  return "ANDERS";
    }
}

void WifiStation_force_reconnect(WifiStation_Owned *ctx) {
    assert(ctx != NULL);
    if (!ctx->is_initialized || !ctx->driver_started) {
        return;
    }
    /* State stays non-OFF, so the DISCONNECTED event moves to BACKOFF -> retry */
    (void)esp_wifi_disconnect();
}
