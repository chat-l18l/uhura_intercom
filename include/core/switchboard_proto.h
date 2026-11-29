#ifndef UHURA_CORE_SWITCHBOARD_PROTO_H
#define UHURA_CORE_SWITCHBOARD_PROTO_H

#include "core/crypto_identity.h"
#include "core/types.h"

/* =========================================================================
 * 'UHUR' v2 Zero-Magic Switchboard Wire Protocol (Pure OS-Free C23)
 *
 * Security & Separation-of-Concerns Invariants:
 * 1. Zero-Magic on Wire: Every packet starts with a 24B RandomNonce + 8B
 *    keyed BLAKE2b tag (or 16B masked relay header) — 0 static bytes for DPI.
 * 2. Cryptographic Key Separation ("Need-to-Know"):
 *    - SwitchboardAuthKey = BLAKE2b_256("UHURA-SB-AUTH-V2:" || kring)
 *      Authenticates client <-> Switchboard envelopes & blind relays.
 *    - KringKey           = BLAKE2b_256("UHURA-KRING-V2:"   || kring)
 *      Encrypts the inner 112B SbNodeCard end-to-end between Kring peers.
 *      A Switchboard loaded with pre-hashed SwitchboardAuthTokens NEVER holds
 *      KringKey and CANNOT read StationName or forge X25519 public keys!
 * 3. Compile-Time Anti-Amplification Proof:
 *    SB_COOKIE_CHALLENGE (64 B) is strictly smaller than SB_REGISTER (176 B).
 *    Unverified source IPs NEVER trigger a peer-list response or state write.
 * ========================================================================= */
enum {
    UHURA_SB_DEFAULT_PORT           = 4711U,
    UHURA_SB_ALT_UDP_PORT           = 443U,
    UHURA_SB_REGISTER_INTERVAL_US   = 15000000ULL, /* 15 s soft-state keepalive */
    UHURA_SB_PEER_EXPIRY_US         = 48000000ULL, /* 48 s (> 3x keepalive) */
    UHURA_SB_MAX_PEERS_IN_LIST      = 15U,

    /* Inner end-to-end encrypted NodeCard (sealed under KringKey) */
    UHURA_SB_CARD_PLAIN_BYTES       = 72U,
    UHURA_SB_CARD_BYTES             = 112U, /* 24B Nonce + 72B Cipher + 16B MAC */

    /* Outer Switchboard control envelope: 24B Nonce + 8B BlindTag + Cipher + 16B MAC */
    UHURA_SB_OUTER_NONCE_BYTES      = 24U,
    UHURA_SB_OUTER_BLIND_TAG_BYTES  = 8U,
    UHURA_SB_OUTER_PREFIX_BYTES     = 32U,  /* 24 + 8 */
    UHURA_SB_COOKIE_BYTES           = 16U,

    /* Exact wire sizes */
    UHURA_SB_REGISTER_PLAIN_BYTES   = 140U, /* 4B hdr + 8B NodeId + 16B cookie + 112B NodeCard */
    UHURA_SB_REGISTER_BYTES         = 188U, /* 32B prefix + 140B cipher + 16B MAC */

    UHURA_SB_CHALLENGE_PLAIN_BYTES  = 20U,  /* 4B hdr + 16B StatelessCookie */
    UHURA_SB_CHALLENGE_BYTES        = 68U,  /* 32B prefix + 20B cipher + 16B MAC */

    UHURA_SB_PEER_ENTRY_BYTES       = 118U, /* 4B WanIpv4 + 2B WanPort + 112B NodeCard */
    UHURA_SB_PEER_LIST_HDR_BYTES    = 4U,
    UHURA_SB_MAX_PACKET_BYTES       = 1824U,/* Fits 15 peers: 32 + 4 + 15*118 + 16 = 1822B */

    /* Blind low-overhead Relay wrapper: 16B header + 44..300B 'UHUR' v2 datagram */
    UHURA_SB_RELAY_HDR_BYTES        = 16U,
    UHURA_SB_RELAY_MIN_BYTES        = 60U,  /* 16 + 44 */
    UHURA_SB_RELAY_MAX_BYTES        = 316U  /* 16 + 300 */
};

static_assert(
    UHURA_SB_CARD_BYTES ==
        (UHURA_CRYPTO_NONCE24_BYTES + UHURA_SB_CARD_PLAIN_BYTES + UHURA_CRYPTO_MAC_BYTES),
    "SbNodeCard size mismatch"
);
static_assert(
    UHURA_SB_CHALLENGE_BYTES < UHURA_SB_REGISTER_BYTES,
    "ANTI-AMPLIFICATION INVARIANT: Cookie challenge MUST be smaller than SB_REGISTER"
);
static_assert(
    UHURA_SB_RELAY_MIN_BYTES == (UHURA_SB_RELAY_HDR_BYTES + UHURA_WIRE_V2_MIN_BYTES),
    "SB_RELAY min size mismatch"
);
static_assert(
    UHURA_SB_RELAY_MAX_BYTES == (UHURA_SB_RELAY_HDR_BYTES + UHURA_WIRE_V2_MAX_BYTES),
    "SB_RELAY max size mismatch"
);

/* Strong Domain Types (Rule 3) */
typedef struct { uint32_t addr_be; } Ipv4BigEndian; /* Big-endian IPv4 (e.g. 0xC0A8010A) */

typedef struct {
    Ipv4BigEndian ip;
    UdpPort       port;
} SbUdpEndpoint;

typedef struct {
    uint8_t bytes[UHURA_SB_COOKIE_BYTES];
    bool    has_cookie;
} SbCookie16;

typedef struct {
    uint8_t bytes[UHURA_CRYPTO_KEY_BYTES];
} SbServerSecret32;

/* Hex-printable 32B SwitchboardAuthKey ("64 hex chars + NUL") for zero-knowledge config */
typedef struct {
    char chars[65];
} SbAuthTokenHex;

typedef enum {
    SB_PKT_REGISTER         = 1, /* Client -> Server (180 B) */
    SB_PKT_COOKIE_CHALLENGE = 2, /* Server -> Client (68 B, stateless anti-amplification) */
    SB_PKT_PEER_LIST        = 3  /* Server -> Client (online Kring peers + WAN endpoints) */
} SbPacketKind;

typedef enum {
    SB_PROTO_OK = 0,
    SB_PROTO_ERR_INVALID_PARAMS,
    SB_PROTO_ERR_LENGTH,
    SB_PROTO_ERR_TAG_MISMATCH,
    SB_PROTO_ERR_AUTH_FAILED,
    SB_PROTO_ERR_BAD_FORMAT,
    SB_PROTO_ERR_SPOOFED_NODE_ID
} SbProtoError;

/* Server-side Kring auth key (does NOT need KringKey!) */
typedef struct {
    uint8_t auth_key[UHURA_CRYPTO_KEY_BYTES];
    bool    is_valid;
} SbAuthKey_Owned;

/* Opaque 112B end-to-end encrypted peer identity card (sealed under KringKey) */
typedef struct {
    uint8_t bytes[UHURA_SB_CARD_BYTES];
    bool    is_valid;
} SbNodeCard_Owned;

typedef struct {
    NodeId          node_id;
    NodePublicKey   pubkey;
    BootSessionSalt boot_salt;
    SbUdpEndpoint   lan_endpoint;
    char            station_name[UHURA_STATION_NAME_MAX];
} SbNodeCardInfo;

typedef struct {
    SbUdpEndpoint    wan_endpoint;
    SbNodeCard_Owned card;
} SbPeerRecord_Owned;

typedef struct {
    uint8_t  bytes[UHURA_SB_MAX_PACKET_BYTES];
    uint16_t len;
    bool     is_valid;
} SbWirePacket_Owned;

/* Parameter Structs (Rule 7) */
typedef struct {
    const KringKey_Owned *kring_key;
    RandomNonce24         nonce;
    NodeId                sender_node_id;
    NodePublicKey         sender_pubkey;
    BootSessionSalt       boot_salt;
    SbUdpEndpoint         lan_endpoint;
    const char           *station_name;
} SbNodeCardSealParams;

typedef struct {
    const SbAuthKey_Owned  *sb_auth_key;
    RandomNonce24           outer_nonce;
    SbCookie16              cookie_echo;
    const SbNodeCard_Owned *self_card;
} SbRegisterSealParams;

typedef struct {
    SbCookie16       cookie_echo;
    NodeId           claimed_node_id; /* Outer routing key on Switchboard */
    SbNodeCard_Owned card;
} SbRegisterParsed_Owned;

typedef struct {
    const SbAuthKey_Owned *sb_auth_key;
    RandomNonce24          outer_nonce;
    SbCookie16             expected_cookie;
} SbChallengeSealParams;

typedef struct {
    const SbAuthKey_Owned    *sb_auth_key;
    RandomNonce24             outer_nonce;
    const SbPeerRecord_Owned *peers;
    uint8_t                   peer_count;
} SbPeerListSealParams;

typedef struct {
    SbPacketKind       kind;
    SbCookie16         challenge_cookie; /* Valid when kind == SB_PKT_COOKIE_CHALLENGE */
    SbPeerRecord_Owned peers[UHURA_SB_MAX_PEERS_IN_LIST];
    uint8_t            peer_count;       /* Valid when kind == SB_PKT_PEER_LIST */
} SbServerReply_Owned;

typedef struct {
    const SbAuthKey_Owned *sb_auth_key;
    NodeId                 dest_node_id;
    ByteSlice_Loaned       inner_v2_datagram;
} SbRelayWrapParams;

typedef struct {
    NodeId           dest_node_id;
    ByteSlice_Loaned inner_v2_datagram; /* Borrows inner slice from raw_relay_packet */
} SbRelayUnwrapped_Loaned;

/* Key derivation & zero-knowledge hex token helpers */
NODISCARD SbAuthKey_Owned SbProto_derive_auth_key(ByteSlice_Loaned kring_name);
void SbAuthKey_wipe(SbAuthKey_Owned *self);
NODISCARD SbAuthTokenHex SbProto_format_auth_token(const SbAuthKey_Owned *self);
NODISCARD SbProtoError SbProto_parse_auth_token(
    ByteSlice_Loaned hex_text,
    SbAuthKey_Owned *out_key
);

/* Stateless 16-byte endpoint cookie: BLAKE2b_128(secret, client_ip || client_port || auth_key) */
NODISCARD SbCookie16 SbProto_compute_stateless_cookie(
    SbServerSecret32 server_secret,
    SbUdpEndpoint client_wan,
    const SbAuthKey_Owned *sb_auth_key
);

NODISCARD ByteSlice_Loaned SbWirePacket_loan(const SbWirePacket_Owned *self);
void SbWirePacket_move(SbWirePacket_Owned * restrict dst, SbWirePacket_Owned * restrict src);

/* End-to-End Kring NodeCard seal/open (Switchboard never calls open!) */
NODISCARD SbProtoError SbNodeCard_seal(
    SbNodeCard_Owned *out_card,
    SbNodeCardSealParams params
);

NODISCARD SbProtoError SbNodeCard_open(
    const KringKey_Owned *kring_key,
    const SbNodeCard_Owned *card,
    SbNodeCardInfo *out_info
);

/* Fast O(1) BlindedKringTag check before AEAD unlock (returns true if packet belongs to Kring) */
NODISCARD bool SbProto_matches_kring_tag(
    const SbAuthKey_Owned *sb_auth_key,
    ByteSlice_Loaned raw_packet
);

/* Client <-> Switchboard Control Messages */
NODISCARD SbProtoError SbProto_seal_register(
    SbWirePacket_Owned *out_pkt,
    NodeId sender_node_id,
    SbRegisterSealParams params
);

NODISCARD SbProtoError SbProto_open_register(
    const SbAuthKey_Owned *sb_auth_key,
    ByteSlice_Loaned raw_packet,
    SbRegisterParsed_Owned *out_reg
);

NODISCARD SbProtoError SbProto_seal_challenge(
    SbWirePacket_Owned *out_pkt,
    SbChallengeSealParams params
);

NODISCARD SbProtoError SbProto_seal_peer_list(
    SbWirePacket_Owned *out_pkt,
    SbPeerListSealParams params
);

NODISCARD SbProtoError SbProto_open_server_reply(
    const SbAuthKey_Owned *sb_auth_key,
    ByteSlice_Loaned raw_packet,
    SbServerReply_Owned *out_reply
);

/* Blind 16-Byte Relay Envelope around an already-encrypted 'UHUR' v2 datagram */
NODISCARD SbProtoError SbProto_wrap_relay(
    SbWirePacket_Owned *out_pkt,
    SbRelayWrapParams params
);

NODISCARD SbProtoError SbProto_unwrap_relay(
    const SbAuthKey_Owned *sb_auth_key,
    ByteSlice_Loaned raw_packet,
    SbRelayUnwrapped_Loaned *out_unwrapped
);

#endif /* UHURA_CORE_SWITCHBOARD_PROTO_H */
