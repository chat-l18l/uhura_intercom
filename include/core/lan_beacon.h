#ifndef UHURA_CORE_LAN_BEACON_H
#define UHURA_CORE_LAN_BEACON_H

#include "core/crypto_identity.h"
#include "core/types.h"

/* =========================================================================
 * Off-Grid 108-Byte Encrypted LAN Discovery Beacon (Rule 1, Rule 3 & Rule 5)
 *
 * Matches docs/DESIGN_SECURITY_AND_DISCOVERY.md §5.3 byte-for-byte:
 *   [0..23]   24B RandomNonce (XChaCha20-Poly1305)
 *   [24..91]  68B Encrypted Payload ('UHLN', v2, flags, port, salt, NodeId,
 *             X25519 PublicKey, 16B StationName)
 *   [92..107] 16B Poly1305 Authentication Tag under KringKey
 * ========================================================================= */
enum {
    UHURA_LAN_DISCOVERY_PORT        = 4710U,
    UHURA_LAN_MCAST_ADDR_0          = 239U,
    UHURA_LAN_MCAST_ADDR_1          = 255U,
    UHURA_LAN_MCAST_ADDR_2          = 85U,  /* 'U' */
    UHURA_LAN_MCAST_ADDR_3          = 72U,  /* 'H' */
    UHURA_LAN_BEACON_INTERVAL_US    = 5000000ULL, /* 5 seconds */
    UHURA_LAN_BEACON_NONCE_BYTES    = 24U,
    UHURA_LAN_BEACON_PLAIN_BYTES    = 68U,
    UHURA_LAN_BEACON_MAC_BYTES      = 16U,
    UHURA_LAN_BEACON_BYTES          = 108U,
    UHURA_LAN_BEACON_NAME_FIELD_LEN = 16U,
    UHURA_LAN_BEACON_VERSION        = 0x02U
};

static_assert(
    (UHURA_LAN_BEACON_NONCE_BYTES + UHURA_LAN_BEACON_PLAIN_BYTES + UHURA_LAN_BEACON_MAC_BYTES) ==
        UHURA_LAN_BEACON_BYTES,
    "LAN_BEACON total wire size must equal exactly 108 bytes"
);

typedef enum {
    BEACON_FLAG_NONE          = 0x00U,
    BEACON_FLAG_UNICAST_REPLY = 0x01U
    /* RESERVED (docs/DESIGN_MESSAGES.md section 6): 0x02 CAP_RECEIPTS,
     * 0x04 CAP_MESSAGES. 0x08..0x80 free. */
} LanBeaconFlag;

typedef struct {
    uint8_t bits;
} LanBeaconFlags;

typedef enum {
    BEACON_OK = 0,
    BEACON_ERR_INVALID_PARAMS,
    BEACON_ERR_WRONG_SIZE,
    BEACON_ERR_AUTH_FAILED,
    BEACON_ERR_BAD_INNER_FORMAT,
    BEACON_ERR_SPOOFED_NODE_ID
} BeaconError;

typedef struct {
    uint8_t bytes[UHURA_LAN_BEACON_BYTES];
    bool    is_valid;
} LanBeaconPacket_Owned;

typedef struct {
    const KringKey_Owned *kring_key;
    RandomNonce24         nonce;
    LanBeaconFlags        flags;
    UdpPort               audio_port;
    BootSessionSalt       boot_salt;
    NodeId                sender_node_id;
    NodePublicKey         sender_pubkey;
    const char           *station_name;
} LanBeaconSealParams;

typedef struct {
    NodeId          sender_node_id;
    NodePublicKey   sender_pubkey;
    UdpPort         audio_port;
    BootSessionSalt boot_salt;
    LanBeaconFlags  flags;
    uint8_t         matched_kring_index;
    char            station_name[UHURA_LAN_BEACON_NAME_FIELD_LEN + 1U];
} LanBeaconInfo;

NODISCARD ByteSlice_Loaned LanBeaconPacket_loan(const LanBeaconPacket_Owned *self);

NODISCARD BeaconError LanBeacon_seal(
    LanBeaconPacket_Owned *out_packet,
    LanBeaconSealParams params
);

/* Attempts to authenticate & decrypt a 108-byte beacon against our configured Kringen */
NODISCARD BeaconError LanBeacon_open_with_keyring(
    ByteSlice_Loaned raw_datagram,
    const KringKeyring_Owned *keyring,
    LanBeaconInfo *out_info
);

#endif /* UHURA_CORE_LAN_BEACON_H */
