#ifndef UHURA_CORE_NODE_CONFIG_H
#define UHURA_CORE_NODE_CONFIG_H

#include "core/crypto_identity.h"
#include "core/lan_beacon.h"
#include "core/types.h"

/* =========================================================================
 * Local Station Configuration & Validation (pure, host-tested)
 *
 * Everything a box needs besides its key: station name, kringen (family
 * groups), Wi-Fi credentials and the local allow-listen list (Invariant #5:
 * only ever edited locally on the box itself). Platform adapters persist it
 * (ESP32: NVS namespace "uhura"); this module only validates and edits it.
 * Holds a Wi-Fi passphrase, so it is an _Owned secret: NodeConfig_wipe().
 * ========================================================================= */

enum {
    NODE_NAME_MAX_CHARS    = UHURA_LAN_BEACON_NAME_FIELD_LEN, /* 16: fits the beacon field */
    NODE_KRING_MAX_CHARS   = 47U,
    WIFI_SSID_MAX_CHARS    = 32U,  /* IEEE 802.11 SSID: 1..32 bytes */
    WIFI_PASS_MIN_CHARS    = 8U,   /* WPA2-PSK passphrase: 8..63 printable ASCII */
    WIFI_PASS_MAX_CHARS    = 63U,
    NODE_ALLOW_LISTEN_MAX  = UHURA_MAX_PEERS,
    NODE_PERSON_CHANNELS_MAX = 14U /* = UHURA_PANEL_MAX_CHANNELS (static_assert in node_config.c) */
};

typedef struct { char text[NODE_NAME_MAX_CHARS + 1U];  } StationName;
typedef struct { char text[NODE_KRING_MAX_CHARS + 1U]; } KringName;
typedef struct { char text[WIFI_SSID_MAX_CHARS + 1U];  } WifiSsid;
typedef struct { char text[WIFI_PASS_MAX_CHARS + 1U];  } WifiPassphrase;
typedef struct { uint8_t index; } PersonChannel; /* 0-based panel person channel (button n -> person) */

typedef enum {
    NODE_CFG_OK = 0,
    NODE_CFG_ERR_EMPTY,
    NODE_CFG_ERR_TOO_LONG,
    NODE_CFG_ERR_TOO_SHORT,
    NODE_CFG_ERR_BAD_CHAR,
    NODE_CFG_ERR_DUPLICATE,
    NODE_CFG_ERR_FULL,
    NODE_CFG_ERR_NOT_FOUND,
    NODE_CFG_ERR_BAD_CHANNEL
} NodeConfigError;

typedef struct {
    StationName    name;
    KringName      kringen[UHURA_MAX_KRINGEN];
    uint8_t        kring_count;
    WifiSsid       wifi_ssid;
    WifiPassphrase wifi_pass;    /* Secret: wiped by NodeConfig_wipe() */
    bool           has_wifi;
    NodeId         allow_listen[NODE_ALLOW_LISTEN_MAX];
    uint8_t        allow_count;
    /* Besluit 4: each person button is bound locally to one NodeId, so a
     * button never changes person when the discovery order changes. */
    NodeId         channel_node[NODE_PERSON_CHANNELS_MAX];
    uint16_t       channel_bound_mask; /* Bit n = channel n is bound */
    bool           is_initialized;
} NodeConfig_Owned;

typedef struct {
    ByteSlice_Loaned ssid;
    ByteSlice_Loaned passphrase; /* len 0 = open network */
} WifiCredentialsParams;

/* Defaults: name = given default, one kring "thuis" (same as Linux/Windows), no Wi-Fi */
void NodeConfig_init_defaults(NodeConfig_Owned *cfg, ByteSlice_Loaned default_name);

NODISCARD NodeConfigError NodeConfig_set_name(NodeConfig_Owned *cfg, ByteSlice_Loaned name);

/* Replaces the kring list by exactly this one kring */
NODISCARD NodeConfigError NodeConfig_set_single_kring(NodeConfig_Owned *cfg, ByteSlice_Loaned kring);

/* Appends a kring (max UHURA_MAX_KRINGEN, no duplicates) */
NODISCARD NodeConfigError NodeConfig_add_kring(NodeConfig_Owned *cfg, ByteSlice_Loaned kring);

NODISCARD NodeConfigError NodeConfig_set_wifi(NodeConfig_Owned *cfg, WifiCredentialsParams creds);

NODISCARD NodeConfigError NodeConfig_allow_listen_add(NodeConfig_Owned *cfg, NodeId node);
NODISCARD NodeConfigError NodeConfig_allow_listen_remove(NodeConfig_Owned *cfg, NodeId node);
NODISCARD bool NodeConfig_allows_listen(const NodeConfig_Owned *cfg, NodeId node);

typedef struct {
    PersonChannel channel;
    NodeId        node;
} ChannelBindParams;

/* Binds (or re-binds) a person channel; one NodeId may sit on one channel only */
NODISCARD NodeConfigError NodeConfig_bind_channel(NodeConfig_Owned *cfg, ChannelBindParams params);
NODISCARD NodeConfigError NodeConfig_unbind_channel(NodeConfig_Owned *cfg, PersonChannel channel);
/* Returns false when the channel is not bound (out stays zero) */
NODISCARD bool NodeConfig_channel_node(const NodeConfig_Owned *cfg, PersonChannel channel, NodeId *out);

/* Zeroes the whole struct (incl. passphrase) */
void NodeConfig_wipe(NodeConfig_Owned *cfg);

NODISCARD const char *NodeConfig_error_text(NodeConfigError err);

#endif /* UHURA_CORE_NODE_CONFIG_H */
