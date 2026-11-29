#ifndef UHURA_CORE_WIRE_CRYPTO_H
#define UHURA_CORE_WIRE_CRYPTO_H

#include "core/crypto_identity.h"
#include "core/types.h"
#include "core/wire_proto.h"

/* =========================================================================
 * 'UHUR' v2 Zero-Magic Per-Datagram AEAD + QUIC-Style Header Protection
 *
 * Wire layout (44 .. 300 bytes, ~84 bytes for typical 40-byte Opus speech):
 *   [0 .. 11]        : 12B Masked Outer Header =
 *                        [SenderShortId(4B) || PacketCounter(8B)]
 *                        XOR BLAKE2b_Keyed(header_mask_key, Poly1305Tag)[0..11]
 *   [12 .. 27]       : 16B Encrypted Inner Header (XChaCha20)
 *   [28 .. N - 17]   : 0..256B Encrypted Payload (Opus frame or 8B Nonce)
 *   [N - 16 .. N - 1]: 16B Poly1305 Authentication Tag (covers AD + ciphertext)
 *
 * Properties:
 *   - 0 recognizable magic bytes on the wire (indistinguishable from random noise)
 *   - 100% stateless per UDP datagram: immune to arbitrary packet loss & reordering
 *   - 64-bit sliding anti-replay window with NTP-free BootSessionSalt cold-boot reset
 * ========================================================================= */
enum {
    UHURA_WIRE_V2_VERSION       = 0x02U,
    UHURA_REPLAY_WINDOW_BITS    = 64U
};

/* Strong Domain Types (Rule 3) */
typedef struct { uint64_t val; } PacketCounter;
typedef struct { uint32_t val; } SenderShortId; /* Upper 32 bits of NodeId */

typedef enum {
    WIRE_CRYPTO_OK = 0,
    WIRE_CRYPTO_ERR_INVALID_PARAMS,
    WIRE_CRYPTO_ERR_LENGTH_OUT_OF_RANGE,
    WIRE_CRYPTO_ERR_SENDER_MISMATCH,
    WIRE_CRYPTO_ERR_REPLAY_OR_OLD,
    WIRE_CRYPTO_ERR_AUTH_FAILED,
    WIRE_CRYPTO_ERR_BAD_INNER_FORMAT
} WireCryptoError;

/* 64-Packet Anti-Replay Sliding Window (RFC 6479 two-phase check & accept) */
typedef struct {
    uint64_t        highest_counter;
    uint64_t        bitmap;
    BootSessionSalt peer_boot_salt;
    bool            is_initialized;
} ReplayWindow_Owned;

typedef struct {
    SenderShortId sender_short_id;
    PacketCounter counter;
} WireCryptoUnmaskedHeader;

/* Stack-owned verified & decrypted v2 packet (Rule 2) */
typedef struct {
    PacketKind    kind;
    WireFlags     flags;
    TalkSessionId session;
    SeqNum        seq;
    uint8_t       payload[UHURA_MAX_OPUS_BYTES];
    uint16_t      payload_len;
    bool          is_valid;
} WireCryptoDecryptedPacket_Owned;

/* Parameter Objects (Rule 7) */
typedef struct {
    const SharedSessionKey_Owned *session;
    NodeId                        sender_node_id;
    BootSessionSalt               sender_boot_salt;
    PacketCounter                 counter;
    PacketKind                    kind;
    WireFlags                     flags;
    TalkSessionId                 talk_session;
    SeqNum                        seq;
    ByteSlice_Loaned              payload;
} WireCryptoSealParams;

typedef struct {
    const SharedSessionKey_Owned *session;
    ByteSlice_Loaned              raw_datagram;
} WireCryptoUnmaskParams;

typedef struct {
    const SharedSessionKey_Owned *session;
    NodeId                        expected_sender_id;
    BootSessionSalt               expected_sender_salt;
    PacketCounter                 unmasked_counter;
    ByteSlice_Loaned              raw_datagram;
} WireCryptoOpenParams;

/* Helper: extracts upper 32 bits of a 64-bit NodeId */
NODISCARD SenderShortId WireCrypto_short_id_from_node(NodeId node_id);

/* Anti-replay sliding window operations (read-only check BEFORE MAC; accept AFTER MAC) */
void ReplayWindow_init(ReplayWindow_Owned *win, BootSessionSalt initial_salt);
void ReplayWindow_update_boot_salt(ReplayWindow_Owned *win, BootSessionSalt latest_salt);
NODISCARD bool ReplayWindow_check(const ReplayWindow_Owned *win, PacketCounter counter);
void ReplayWindow_accept(ReplayWindow_Owned *win, PacketCounter counter);

/* Borrows decrypted payload slice from stack-owned WireCryptoDecryptedPacket_Owned */
NODISCARD ByteSlice_Loaned WireCryptoDecryptedPacket_loan_payload(
    const WireCryptoDecryptedPacket_Owned *self
);

/* Seals a v2 datagram with XChaCha20-Poly1305 + BLAKE2b header protection */
NODISCARD WireCryptoError WireCrypto_seal(
    WireDatagram_Owned *out_datagram,
    WireCryptoSealParams params
);

/* Step 1+2 of DoS funnel: length gate (44..300B) + BLAKE2b header unmasking */
NODISCARD WireCryptoError WireCrypto_unmask_header(
    WireCryptoUnmaskParams params,
    WireCryptoUnmaskedHeader *out_hdr
);

/* Step 4 of DoS funnel: constant-time Poly1305 MAC verification + XChaCha20 open */
NODISCARD WireCryptoError WireCrypto_open(
    WireCryptoOpenParams params,
    WireCryptoDecryptedPacket_Owned *out_pkt
);

#endif /* UHURA_CORE_WIRE_CRYPTO_H */
