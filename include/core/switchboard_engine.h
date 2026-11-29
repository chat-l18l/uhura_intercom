#ifndef UHURA_CORE_SWITCHBOARD_ENGINE_H
#define UHURA_CORE_SWITCHBOARD_ENGINE_H

#include "core/switchboard_proto.h"
#include "core/types.h"

/* =========================================================================
 * Pure OS-Free Switchboard Server Engine (Rule 1, Rule 4, Rule 5 & Rule 6)
 *
 * - Zero dynamic allocation: fixed static Kring/Peer tables & IP rate buckets
 * - Zero-Knowledge capable: stores ONLY SbAuthKey_Owned (never KringKey!)
 * - Anti-Amplification: stateless BLAKE2b IP:Port cookie required before any
 *   peer-table mutation or SB_PEER_LIST reply
 * - Anti-DoS: 4-way set-associative per-IP token-bucket rate limiter
 * - Zero-Wall-Clock: all expirations & refills driven purely by MonotonicTimeUs
 * ========================================================================= */
enum {
    UHURA_SB_MAX_KRINGEN          = 16U,
    UHURA_SB_MAX_PEERS_PER_KRING  = 16U,
    UHURA_SB_RATE_BUCKETS         = 256U, /* Power of two */
    UHURA_SB_LABEL_MAX            = 32U,
    UHURA_SB_MAX_BURST_PKTS       = 64U,
    UHURA_SB_REFILL_PKTS_PER_SEC  = 300U  /* Supports ~2.5 concurrent streams per NAT IP */
};

static_assert(
    (UHURA_SB_RATE_BUCKETS & (UHURA_SB_RATE_BUCKETS - 1U)) == 0U,
    "UHURA_SB_RATE_BUCKETS must be a power of two"
);

typedef enum {
    SB_ENG_OK = 0,
    SB_ENG_ERR_INVALID_PARAMS,
    SB_ENG_ERR_KRINGEN_FULL
} SbEngineError;

typedef enum {
    SB_ACTION_DROP             = 0, /* Send 0 bytes (rate-limited, invalid MAC, or unknown dest) */
    SB_ACTION_SEND_REPLY       = 1, /* Send control reply (68B challenge or peer list) to sender */
    SB_ACTION_FORWARD_DATAGRAM = 2  /* Forward inner 'UHUR' v2 datagram to target_wan */
} SbActionKind;

typedef struct {
    NodeId           node_id;
    SbUdpEndpoint    wan_endpoint;
    SbNodeCard_Owned card;
    MonotonicTimeUs  last_seen;
    uint8_t          socket_index; /* Preserves server port (e.g. 4711 vs 443) for NAT return */
    bool             is_active;
} SbRegisteredPeer_Owned;

typedef struct {
    char                   label[UHURA_SB_LABEL_MAX];
    SbAuthKey_Owned        auth_key;
    SbRegisteredPeer_Owned peers[UHURA_SB_MAX_PEERS_PER_KRING];
    bool                   keep_on_reload;
    bool                   is_configured;
} SbKringSlot_Owned;

typedef struct {
    Ipv4BigEndian   ip;
    uint32_t        tokens_q8;
    MonotonicTimeUs last_update;
    bool            occupied;
} SbIpRateBucket;

typedef struct {
    SbServerSecret32  cookie_secret;
    SbKringSlot_Owned kringen[UHURA_SB_MAX_KRINGEN];
    SbIpRateBucket    rate_buckets[UHURA_SB_RATE_BUCKETS];
    uint64_t          stat_registers_ok;
    uint64_t          stat_cookie_challenges;
    uint64_t          stat_relays_forwarded;
    uint64_t          stat_dropped_rate_limit;
    uint64_t          stat_dropped_unauth;
    bool              is_initialized;
} SwitchboardEngine_Owned;

/* Parameter Structs (Rule 7) */
typedef struct {
    const char      *label;
    ByteSlice_Loaned kring_name;
} SbAddKringNameParams;

typedef struct {
    const char            *label;
    const SbAuthKey_Owned *auth_key; /* Zero-knowledge pre-hashed SwitchboardAuthKey */
} SbAddKringKeyParams;

typedef struct {
    SbUdpEndpoint    sender_wan;
    ByteSlice_Loaned raw_packet;
    RandomNonce24    reply_nonce;
    MonotonicTimeUs  now;
    uint8_t          arrival_socket_index;
} SbEnginePacketParams;

typedef struct {
    SbActionKind       kind;
    SbUdpEndpoint      target_wan;
    uint8_t            egress_socket_index;
    SbWirePacket_Owned packet;
} SbEngineAction_Owned;

void SwitchboardEngine_init(SwitchboardEngine_Owned *ctx, SbServerSecret32 cookie_secret);
void SwitchboardEngine_wipe(SwitchboardEngine_Owned *ctx);

/* Live SIGHUP hot-reload helpers: preserve active peer sessions of unchanged Kringen! */
void SwitchboardEngine_begin_reload(SwitchboardEngine_Owned *ctx);
NODISCARD SbEngineError SwitchboardEngine_add_kring_by_name(
    SwitchboardEngine_Owned *ctx,
    SbAddKringNameParams params
);
NODISCARD SbEngineError SwitchboardEngine_add_kring_by_key(
    SwitchboardEngine_Owned *ctx,
    SbAddKringKeyParams params
);
void SwitchboardEngine_commit_reload(SwitchboardEngine_Owned *ctx);

/* Expires idle peers across all Kringen (can also be called periodically from timerfd) */
void SwitchboardEngine_prune_expired(SwitchboardEngine_Owned *ctx, MonotonicTimeUs now);

/* Processes one incoming UDP/tunnel datagram and produces a deterministic action */
void SwitchboardEngine_handle_packet(
    SwitchboardEngine_Owned * restrict ctx,
    SbEnginePacketParams params,
    SbEngineAction_Owned * restrict out_action
);

#endif /* UHURA_CORE_SWITCHBOARD_ENGINE_H */
