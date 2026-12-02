#ifndef UHURA_CORE_SWITCHBOARD_CLIENT_H
#define UHURA_CORE_SWITCHBOARD_CLIENT_H

#include "core/crypto_identity.h"
#include "core/intercom_core.h"
#include "core/switchboard_proto.h"
#include "core/types.h"

/* =========================================================================
 * Pure OS-Free Switchboard Client, 3-Tier Path Selector & Dual-VPS Failover
 *
 * 3-Tier Automatic Routing Ladder per Peer:
 *   Tier 1 (SB_PATH_DIRECT_LAN) : LAN_BEACON heard within 16s -> 0 ms LAN IP
 *   Tier 2 (SB_PATH_DIRECT_WAN) : Direct 'UHUR' v2 verified within 20s -> 0 ms WAN P2P
 *   Tier 3 (SB_PATH_RELAY_WAN)  : Voice/Control wrapped in 16B SB_RELAY via VPS,
 *                                 while 44B HEARTBEATs probe Direct WAN hole-punch!
 * ========================================================================= */
enum {
    UHURA_SB_MAX_SERVERS          = 2U, /* Primary + Backup Amsterdam VPS */
    UHURA_SB_CLIENT_OUTBOX_CAP    = 16U,
    UHURA_SB_FAILOVER_TIMEOUT_US  = 18000000ULL, /* Switch VPS if silent > 18s */
    UHURA_SB_RETRY_REGISTER_US    = 4000000ULL,  /* Retry unanswered register after 4s */
    UHURA_SB_DIRECT_WAN_TTL_US    = 20000000ULL, /* Direct WAN path fresh for 20s */
    UHURA_SB_DIRECT_LAN_TTL_US    = 16000000ULL  /* Direct LAN path fresh for 16s */
};

typedef enum {
    SB_CLI_OK = 0,
    SB_CLI_ERR_INVALID_PARAMS,
    SB_CLI_ERR_SELF_ENDPOINT,
    SB_CLI_ERR_SERVERS_FULL,
    SB_CLI_ERR_KRINGEN_FULL,
    SB_CLI_ERR_OUTBOX_EMPTY,
    SB_CLI_ERR_NO_ROUTE
} SbClientError;

typedef enum {
    SB_UPLINK_DISABLED   = 0,
    SB_UPLINK_CONNECTING = 1,
    SB_UPLINK_ONLINE     = 2
} SbUplinkState;

typedef enum {
    SB_PATH_NONE       = 0,
    SB_PATH_DIRECT_LAN = 1,
    SB_PATH_DIRECT_WAN = 2,
    SB_PATH_RELAY_WAN  = 3
} SbPeerPathKind;

typedef struct {
    SbUdpEndpoint   endpoint;
    MonotonicTimeUs last_rx;
    MonotonicTimeUs last_registered_rx;
    bool            ever_replied;
    bool            ever_registered;
    bool            is_configured;
} SbServerSlot;

typedef struct {
    KringKey_Owned  e2e_key;
    SbAuthKey_Owned sb_auth_key;
    SbCookie16      cookies[UHURA_SB_MAX_SERVERS];
    bool            is_configured;
} SbClientKring_Owned;

typedef struct {
    NodeId          peer_node_id;
    uint8_t         kring_index;
    SbUdpEndpoint   lan_endpoint;
    MonotonicTimeUs last_lan_seen;
    SbUdpEndpoint   wan_endpoint;
    MonotonicTimeUs last_direct_wan_rx;
    bool            has_lan;
    bool            has_wan;
    bool            is_bound;
} SbPeerRoute;

typedef struct {
    SbUdpEndpoint      destination;
    SbWirePacket_Owned packet;
    bool               is_valid;
} SbClientTxDatagram_Owned;

typedef struct {
    SbClientTxDatagram_Owned items[UHURA_SB_CLIENT_OUTBOX_CAP];
    uint8_t                  head;
    uint8_t                  tail;
    uint8_t                  count;
} SbClientOutbox_Owned;

typedef struct {
    NodeId               local_node_id;
    NodePublicKey        local_pubkey;
    BootSessionSalt      local_boot_salt;
    SbUdpEndpoint        local_lan_hint;
    char                 station_name[UHURA_STATION_NAME_MAX];
    SbServerSlot         servers[UHURA_SB_MAX_SERVERS];
    uint8_t              server_count;
    uint8_t              active_server_idx;
    SbClientKring_Owned  kringen[UHURA_MAX_KRINGEN];
    uint8_t              kring_count;
    SbPeerRoute          routes[UHURA_MAX_PEERS];
    SbClientOutbox_Owned ctrl_outbox;
    MonotonicTimeUs      last_register_tx;
    bool                 awaiting_server_reply;
    bool                 immediate_register_needed;
    bool                 is_initialized;
} SwitchboardClient_Owned;

/* Parameter Structs (Rule 7) */
typedef struct {
    NodeId          local_node_id;
    NodePublicKey   local_pubkey;
    BootSessionSalt local_boot_salt;
    SbUdpEndpoint   local_lan_hint;
    const char     *station_name;
} SbClientInitParams;

typedef struct {
    RandomNonce24 card_nonce;
    RandomNonce24 outer_nonce;
} SbClientNoncePair;

typedef struct {
    SbClientNoncePair nonces;
    MonotonicTimeUs   now;
} SbClientTickParams;

typedef struct {
    SbUdpEndpoint     source_endpoint;
    ByteSlice_Loaned  raw_datagram;
    SbClientNoncePair reply_nonces;
    MonotonicTimeUs   now;
} SbClientRxParams;

typedef struct {
    StationId       slot;
    NodeId          peer_node_id;
    SbUdpEndpoint   lan_endpoint;
    MonotonicTimeUs now;
} SbClientLanNoteParams;

typedef struct {
    StationId       slot;
    SbUdpEndpoint   source_endpoint;
    MonotonicTimeUs now;
} SbClientVerifiedRxParams;

typedef struct {
    StationId        recipient_slot;
    PacketKind       packet_kind; /* PACKET_KIND_HEARTBEAT probes Direct WAN hole-punch */
    ByteSlice_Loaned v2_datagram;
    MonotonicTimeUs  now;
} SbClientRouteTxParams;

typedef struct {
    SbPeerPathKind     chosen_path;
    SbUdpEndpoint      destination;
    SbWirePacket_Owned wire_packet;
} SbClientRoutedPacket_Owned;

void SwitchboardClient_init(SwitchboardClient_Owned *ctx, SbClientInitParams params);
void SwitchboardClient_wipe(SwitchboardClient_Owned *ctx);

NODISCARD SbClientError SwitchboardClient_add_server(
    SwitchboardClient_Owned *ctx,
    SbUdpEndpoint server_endpoint
);

NODISCARD SbClientError SwitchboardClient_add_kring(
    SwitchboardClient_Owned *ctx,
    ByteSlice_Loaned kring_name
);

NODISCARD bool SwitchboardClient_has_servers(const SwitchboardClient_Owned *ctx);

NODISCARD SbUplinkState SwitchboardClient_uplink_state(
    const SwitchboardClient_Owned *ctx,
    MonotonicTimeUs now
);

/* Updates LAN endpoint when Off-Grid LAN_BEACON discovers/refreshes a peer */
void SwitchboardClient_note_lan_peer(
    SwitchboardClient_Owned *ctx,
    SbClientLanNoteParams params
);

/* Periodic tick: handles 15s keepalive registration & 18s Dual-VPS failover */
void SwitchboardClient_tick(
    SwitchboardClient_Owned *ctx,
    SbClientTickParams params
);

/*
 * Inspects an incoming UDP packet BEFORE IntercomCore_on_rx_datagram:
 * - Returns true if packet was a Switchboard control reply (SB_COOKIE_CHALLENGE
 *   or SB_PEER_LIST); automatically updates IntercomCore & queues cookie echo.
 * - Returns false if packet is a regular or relayed 'UHUR' v2 audio/control packet
 *   that should be passed to IntercomCore_on_rx_datagram.
 */
NODISCARD bool SwitchboardClient_try_consume_control_rx(
    SwitchboardClient_Owned * restrict ctx,
    IntercomCore_Owned * restrict core,
    SbClientRxParams params
);

/* Called AFTER IntercomCore_on_rx_datagram verifies a 'UHUR' v2 packet */
void SwitchboardClient_note_verified_v2_rx(
    SwitchboardClient_Owned *ctx,
    SbClientVerifiedRxParams params
);

/* Pops pending Switchboard registration packets from ctrl_outbox */
NODISCARD SbClientError SwitchboardClient_pop_ctrl_tx_move(
    SwitchboardClient_Owned * restrict ctx,
    SbClientTxDatagram_Owned * restrict out_tx
);

/* Selects optimal Tier 1 (LAN) / Tier 2 (Direct WAN) / Tier 3 (Relay) route for TX */
NODISCARD SbClientError SwitchboardClient_route_v2_tx(
    const SwitchboardClient_Owned * restrict ctx,
    SbClientRouteTxParams params,
    SbClientRoutedPacket_Owned * restrict out_routed
);

NODISCARD SbPeerPathKind SwitchboardClient_active_path(
    const SwitchboardClient_Owned *ctx,
    StationId slot,
    MonotonicTimeUs now
);

#endif /* UHURA_CORE_SWITCHBOARD_CLIENT_H */
