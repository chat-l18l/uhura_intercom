#ifndef UHURA_PLATFORM_ESP32_IDENTITY_NVS_H
#define UHURA_PLATFORM_ESP32_IDENTITY_NVS_H

#include "core/crypto_identity.h"
#include "core/node_config.h"

/* =========================================================================
 * ESP32 Node Identity, Local Configuration & Factory Reset (NVS)
 * (AGENTS.md Rule 2/5, Invariant #3, #5 and #7; docs/DESIGN_ESP32_BRINGUP.md B4a)
 *
 * - IdentityNvs_boot() MUST be the first thing app_main does after safe-parking
 *   the GPIOs: on first boot (or after a factory reset) it creates a new key
 *   from TRUE randomness via bootloader_random_enable(), which on ESP32 must
 *   not run while ADC (PowerSense) or I2S are active, and before Wi-Fi exists.
 * - Everything lives in NVS namespace "uhura": key seed, station name, kringen,
 *   Wi-Fi credentials, local allow-listen list.
 * - Writes are refused while audio is active: a flash write stalls every task
 *   on both cores for 45..300 ms (Invariant #3).
 * - IdentityNvs_factory_wipe(): wipes RAM secrets, PHYSICALLY erases the whole
 *   "nvs" partition (nvs_flash_erase_partition, not nvs_erase_all which only
 *   marks entries) and verifies every byte reads back 0xFF (Invariant #7).
 * ========================================================================= */

enum {
    IDENTITY_NVS_SCHEMA_VERSION = 1U
};

typedef enum {
    IDENTITY_NVS_OK = 0,
    IDENTITY_NVS_ERR_INIT,
    IDENTITY_NVS_ERR_OPEN,
    IDENTITY_NVS_ERR_READ,
    IDENTITY_NVS_ERR_WRITE,
    IDENTITY_NVS_ERR_KEY_INVALID,
    IDENTITY_NVS_ERR_DEVICE_BUSY,  /* Audio active: write refused (Invariant #3) */
    IDENTITY_NVS_ERR_ERASE,
    IDENTITY_NVS_ERR_WIPE_VERIFY   /* Some byte of the partition did not read 0xFF */
} IdentityNvsError;

typedef enum {
    DEVICE_QUIET        = 0,
    DEVICE_AUDIO_ACTIVE = 1
} DeviceActivity;

typedef struct {
    uint32_t used_entries;
    uint32_t free_entries;
    uint32_t namespaces;
} NvsUsage;

typedef struct {
    NodeKeypair_Owned keypair;  /* Secret */
    NodeConfig_Owned  config;   /* Holds the Wi-Fi passphrase: secret */
    bool              created_new_identity; /* True if this boot generated the key */
    bool              is_initialized;
} IdentityNvs_Owned;

NODISCARD IdentityNvsError IdentityNvs_boot(IdentityNvs_Owned *ctx);

NODISCARD IdentityNvsError IdentityNvs_save_config(IdentityNvs_Owned *ctx, DeviceActivity activity);

NODISCARD NodeCodeString IdentityNvs_node_code(const IdentityNvs_Owned *ctx);

NODISCARD NvsUsage IdentityNvs_usage(void);

/* Factory reset (Invariant #7). Caller first stops Wi-Fi and silences the amp.
 * On return the RAM copies are zeroed; on IDENTITY_NVS_OK the partition is
 * verified blank. The caller must restart the chip afterwards. */
NODISCARD IdentityNvsError IdentityNvs_factory_wipe(IdentityNvs_Owned *ctx);

/* Diagnostics ONLY (B4c, Invariant #3 measurement): one deliberate NVS write +
 * commit of a scratch key and its removal, ignoring the quiet-device rule, so
 * the audio gap caused by a flash write can be measured. Returns the longest
 * single write+commit in microseconds via *out_max_us. */
NODISCARD IdentityNvsError IdentityNvs_write_probe(uint32_t rounds, uint32_t *out_max_us);

NODISCARD const char *IdentityNvs_error_text(IdentityNvsError err);

#endif /* UHURA_PLATFORM_ESP32_IDENTITY_NVS_H */
