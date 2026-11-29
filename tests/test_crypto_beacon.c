#include "core/crypto_identity.h"
#include "core/lan_beacon.h"

#include <stdio.h>
#include <string.h>

#define TEST_CHECK(cond)                                                            \
    do {                                                                            \
        if (!(cond)) {                                                              \
            (void)fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            return 1;                                                               \
        }                                                                           \
    } while (0)

static EntropySeed32 make_test_seed(uint8_t tag) {
    EntropySeed32 s;
    for (size_t i = 0U; i < sizeof(s.bytes); ++i) {
        s.bytes[i] = (uint8_t)((tag * 37U) + (uint8_t)i);
    }
    return s;
}

static RandomNonce24 make_test_nonce(uint8_t tag) {
    RandomNonce24 n;
    for (size_t i = 0U; i < sizeof(n.bytes); ++i) {
        n.bytes[i] = (uint8_t)((tag * 53U) ^ (uint8_t)(i * 7U));
    }
    return n;
}

int main(void) {
    /* 1. Generate 3 distinct node identities (Zolder, Woonkamer, Schuur) */
    NodeKeypair_Owned kp_zolder    = CryptoIdentity_keypair_from_seed(make_test_seed(1U));
    NodeKeypair_Owned kp_woonkamer = CryptoIdentity_keypair_from_seed(make_test_seed(2U));
    NodeKeypair_Owned kp_schuur    = CryptoIdentity_keypair_from_seed(make_test_seed(3U));

    TEST_CHECK(kp_zolder.is_valid && kp_woonkamer.is_valid && kp_schuur.is_valid);
    TEST_CHECK(kp_zolder.node_id.val != kp_woonkamer.node_id.val);
    TEST_CHECK(kp_woonkamer.node_id.val != kp_schuur.node_id.val);

    /* 2. Format & case-insensitive parse of NodeCode ("XXXX-XXXX-XXXX-XXXX") */
    const NodeCodeString code = CryptoIdentity_format_node_code(kp_zolder.node_id);
    TEST_CHECK(strlen(code.chars) == 19U);
    NodeId parsed_id = {0};
    TEST_CHECK(CryptoIdentity_parse_node_code(
        (ByteSlice_Loaned){ .data = (const uint8_t *)code.chars, .len = strlen(code.chars) },
        &parsed_id
    ) == CRYPTO_OK);
    TEST_CHECK(parsed_id.val == kp_zolder.node_id.val);

    /* 3. Symmetric X25519 + BLAKE2b session key agreement */
    SharedSessionKey_Owned sess_z_to_s = {0};
    SharedSessionKey_Owned sess_s_to_z = {0};
    TEST_CHECK(CryptoIdentity_derive_session_key(
        &kp_zolder, kp_schuur.public_key, &sess_z_to_s
    ) == CRYPTO_OK);
    TEST_CHECK(CryptoIdentity_derive_session_key(
        &kp_schuur, kp_zolder.public_key, &sess_s_to_z
    ) == CRYPTO_OK);

    TEST_CHECK(memcmp(sess_z_to_s.aead_key, sess_s_to_z.aead_key, 32U) == 0);
    TEST_CHECK(memcmp(sess_z_to_s.header_mask_key, sess_s_to_z.header_mask_key, 32U) == 0);

    /* Reject low-order all-zero public key */
    const NodePublicKey weak_zero_pk = {0};
    SharedSessionKey_Owned bad_sess = {0};
    TEST_CHECK(CryptoIdentity_derive_session_key(
        &kp_zolder, weak_zero_pk, &bad_sess
    ) == CRYPTO_ERR_WEAK_PUBLIC_KEY);

    /* 4. Off-Grid 108-byte LAN_BEACON: Multi-Kring & Zero-Magic verification */
    KringKeyring_Owned ring_zolder;
    KringKeyring_Owned ring_zus_schuur;
    KringKeyring_Owned ring_buren;
    KringKeyring_init(&ring_zolder);
    KringKeyring_init(&ring_zus_schuur);
    KringKeyring_init(&ring_buren);

    /* Empty name defaults to "thuis" */
    TEST_CHECK(KringKeyring_add_kring(&ring_zolder, (ByteSlice_Loaned){ NULL, 0U }) == CRYPTO_OK);

    /* Zus has "schoonfamilie" AND default "thuis" */
    const char *sf = "schoonfamilie";
    TEST_CHECK(KringKeyring_add_kring(
        &ring_zus_schuur,
        (ByteSlice_Loaned){ .data = (const uint8_t *)sf, .len = strlen(sf) }
    ) == CRYPTO_OK);
    TEST_CHECK(KringKeyring_add_kring(
        &ring_zus_schuur,
        (ByteSlice_Loaned){ NULL, 0U }
    ) == CRYPTO_OK);

    /* Neighbors have a different Kring */
    const char *nb = "buren-netwerk";
    TEST_CHECK(KringKeyring_add_kring(
        &ring_buren,
        (ByteSlice_Loaned){ .data = (const uint8_t *)nb, .len = strlen(nb) }
    ) == CRYPTO_OK);

    LanBeaconPacket_Owned beacon = {0};
    TEST_CHECK(LanBeacon_seal(&beacon, (LanBeaconSealParams){
        .kring_key      = &ring_zus_schuur.keys[1], /* "thuis" */
        .nonce          = make_test_nonce(7U),
        .flags          = { .bits = (uint8_t)BEACON_FLAG_NONE },
        .audio_port     = { .port = 4711U },
        .boot_salt      = { .val = 0xCAFEBABEU },
        .sender_node_id = kp_schuur.node_id,
        .sender_pubkey  = kp_schuur.public_key,
        .station_name   = "Zus - Schuur"
    }) == BEACON_OK);

    /* Ensure cleartext magic 'UHLN' and station name "Zus" do NOT appear on the wire! */
    for (size_t i = 0U; i <= (sizeof(beacon.bytes) - 4U); ++i) {
        TEST_CHECK(memcmp(&beacon.bytes[i], "UHLN", 4U) != 0);
        TEST_CHECK(memcmp(&beacon.bytes[i], "Zus ", 4U) != 0);
    }

    /* Zolder ("thuis") opens Zus's beacon and immediately derives matching X25519 session key! */
    LanBeaconInfo info = {0};
    TEST_CHECK(LanBeacon_open_with_keyring(
        LanBeaconPacket_loan(&beacon), &ring_zolder, &info
    ) == BEACON_OK);
    TEST_CHECK(info.sender_node_id.val == kp_schuur.node_id.val);
    TEST_CHECK(info.audio_port.port == 4711U);
    TEST_CHECK(info.boot_salt.val == 0xCAFEBABEU);
    TEST_CHECK(strcmp(info.station_name, "Zus - Schuur") == 0);

    SharedSessionKey_Owned sess_from_beacon = {0};
    TEST_CHECK(CryptoIdentity_derive_session_key(
        &kp_zolder, info.sender_pubkey, &sess_from_beacon
    ) == CRYPTO_OK);
    TEST_CHECK(memcmp(sess_from_beacon.aead_key, sess_s_to_z.aead_key, 32U) == 0);

    /* Neighbors ("buren-netwerk") MUST fail authentication! */
    TEST_CHECK(LanBeacon_open_with_keyring(
        LanBeaconPacket_loan(&beacon), &ring_buren, &info
    ) == BEACON_ERR_AUTH_FAILED);

    /* Flipping 1 bit anywhere in the 108-byte beacon MUST fail authentication! */
    beacon.bytes[55] ^= 0x01U;
    TEST_CHECK(LanBeacon_open_with_keyring(
        LanBeaconPacket_loan(&beacon), &ring_zolder, &info
    ) == BEACON_ERR_AUTH_FAILED);

    /* Verify move + wipe clears secret key material */
    NodeKeypair_Owned moved_kp = {0};
    NodeKeypair_move(&moved_kp, &kp_zolder);
    TEST_CHECK(!kp_zolder.is_valid);
    TEST_CHECK(moved_kp.is_valid);
    NodeKeypair_wipe(&moved_kp);
    TEST_CHECK(!moved_kp.is_valid);

    SharedSessionKey_wipe(&sess_z_to_s);
    SharedSessionKey_wipe(&sess_s_to_z);
    SharedSessionKey_wipe(&sess_from_beacon);
    KringKeyring_wipe(&ring_zolder);
    KringKeyring_wipe(&ring_zus_schuur);
    KringKeyring_wipe(&ring_buren);
    NodeKeypair_wipe(&kp_woonkamer);
    NodeKeypair_wipe(&kp_schuur);
    return 0;
}
