#ifndef UHURA_CORE_CRYPTO_IDENTITY_H
#define UHURA_CORE_CRYPTO_IDENTITY_H

#include "core/types.h"

/* =========================================================================
 * Zero-Malloc Cryptographic Node Identity, Kring Keys & X25519 Session Keys
 * Backed by Monocypher 4.x (X25519 + XChaCha20-Poly1305 + BLAKE2b).
 * Strictly platform-free: callers pass OS/HW entropy via value structs.
 * ========================================================================= */
enum {
    UHURA_CRYPTO_KEY_BYTES     = 32U,
    UHURA_CRYPTO_NONCE24_BYTES = 24U,
    UHURA_CRYPTO_MAC_BYTES     = 16U,
    UHURA_MAX_KRINGEN          = 4U,
    UHURA_NODE_CODE_STR_CAP    = 20U  /* Fits "XXXX-XXXX-XXXX-XXXX\0" or short "XXXX-XXXX\0" */
};

typedef enum {
    CRYPTO_OK = 0,
    CRYPTO_ERR_INVALID_KEYPAIR,
    CRYPTO_ERR_WEAK_PUBLIC_KEY,
    CRYPTO_ERR_SELF_KEY,
    CRYPTO_ERR_KEYRING_FULL,
    CRYPTO_ERR_PARSE_FAILED
} CryptoError;

/* Strong Domain Value Types (Rule 3) */
typedef struct { uint64_t val; } NodeId;
typedef struct { uint32_t val; } BootSessionSalt;
typedef struct { uint8_t  bytes[UHURA_CRYPTO_KEY_BYTES];     } NodePublicKey;
typedef struct { uint8_t  bytes[UHURA_CRYPTO_KEY_BYTES];     } EntropySeed32;
typedef struct { uint8_t  bytes[UHURA_CRYPTO_NONCE24_BYTES]; } RandomNonce24;

/* Human-readable hex code for UI / allow_listen ("A7F3-91C0-4B2E-1108") */
typedef struct {
    char chars[UHURA_NODE_CODE_STR_CAP];
} NodeCodeString;

/* Secret-bearing structs marked _Owned and wiped via crypto_wipe (Rule 2) */
typedef struct {
    uint8_t       secret_bytes[UHURA_CRYPTO_KEY_BYTES];
    NodePublicKey public_key;
    NodeId        node_id;
    bool          is_valid;
} NodeKeypair_Owned;

typedef struct {
    uint8_t key_bytes[UHURA_CRYPTO_KEY_BYTES];
    bool    is_valid;
} KringKey_Owned;

typedef struct {
    KringKey_Owned keys[UHURA_MAX_KRINGEN];
    uint8_t        count;
} KringKeyring_Owned;

typedef struct {
    uint8_t aead_key[UHURA_CRYPTO_KEY_BYTES];
    uint8_t header_mask_key[UHURA_CRYPTO_KEY_BYTES];
    NodeId  peer_node_id;
    bool    is_valid;
} SharedSessionKey_Owned;

/* Computes deterministic 64-bit NodeId fingerprint from an X25519 public key */
NODISCARD NodeId CryptoIdentity_node_id_from_pubkey(NodePublicKey pubkey);

/* Derives X25519 keypair + NodeId from 32 bytes of CSPRNG entropy */
NODISCARD NodeKeypair_Owned CryptoIdentity_keypair_from_seed(EntropySeed32 seed);
void EntropySeed32_wipe(EntropySeed32 *self);

void NodeKeypair_wipe(NodeKeypair_Owned *self);
void NodeKeypair_move(NodeKeypair_Owned * restrict dst, NodeKeypair_Owned * restrict src);

/* Formats full 64-bit NodeId as "XXXX-XXXX-XXXX-XXXX" and parses it back */
NODISCARD NodeCodeString CryptoIdentity_format_node_code(NodeId node_id);
NODISCARD CryptoError CryptoIdentity_parse_node_code(
    ByteSlice_Loaned text,
    NodeId *out_node_id
);

/* Derives 32-byte KringKey from Kring name (empty slice defaults to "thuis") */
NODISCARD KringKey_Owned KringKey_derive(ByteSlice_Loaned kring_name);
void KringKey_wipe(KringKey_Owned *self);

void KringKeyring_init(KringKeyring_Owned *ctx);
NODISCARD CryptoError KringKeyring_add_kring(
    KringKeyring_Owned *ctx,
    ByteSlice_Loaned kring_name
);
void KringKeyring_wipe(KringKeyring_Owned *ctx);

/* Computes symmetric AEAD + HeaderMask keys for a peer via X25519 + BLAKE2b */
NODISCARD CryptoError CryptoIdentity_derive_session_key(
    const NodeKeypair_Owned *local_kp,
    NodePublicKey peer_pubkey,
    SharedSessionKey_Owned *out_session
);

void SharedSessionKey_wipe(SharedSessionKey_Owned *self);

#endif /* UHURA_CORE_CRYPTO_IDENTITY_H */
