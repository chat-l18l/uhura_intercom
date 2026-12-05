#include "core/discovery_engine.h"

#include <stdio.h>
#include <string.h>

#define TEST_CHECK(cond)                                                            \
    do {                                                                            \
        if (!(cond)) {                                                              \
            (void)fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            return 1;                                                               \
        }                                                                           \
    } while (0)

static IntercomCore_Owned g_core_a; /* ~300 KB each: static, not on the stack */
static IntercomCore_Owned g_core_b;

static EntropySeed32 seed(uint8_t tag) {
    EntropySeed32 s;
    for (size_t i = 0U; i < sizeof(s.bytes); ++i) {
        s.bytes[i] = (uint8_t)(tag * 31U + i);
    }
    return s;
}

static RandomNonce24 nonce(uint8_t tag) {
    RandomNonce24 n;
    for (size_t i = 0U; i < sizeof(n.bytes); ++i) {
        n.bytes[i] = (uint8_t)(tag + i);
    }
    return n;
}

static int setup_core(IntercomCore_Owned *core, NodeKeypair_Owned kp, BootSessionSalt salt) {
    TEST_CHECK(IntercomCore_init(core, (IntercomConfigParams){
        .local_station   = { .id = 1U },
        .opus_bitrate    = { .bps = UHURA_DEFAULT_BITRATE_BPS },
        .fec_mode        = FEC_ENABLED,
        .encoder_profile = ENCODER_PROFILE_DESKTOP_DEFAULT,
        .jitter_prefetch = { .count = UHURA_DEFAULT_PREFETCH_SLOTS },
        .hangover_frames = { .count = UHURA_DEFAULT_HANGOVER_FRAMES },
        .chime_mode      = CHIME_DISABLED
    }) == CORE_OK);
    TEST_CHECK(IntercomCore_enable_crypto(core, &kp, salt) == CORE_OK); /* moves kp */
    return 0;
}

static ByteSlice_Loaned txt(const char *s) {
    return (ByteSlice_Loaned){ .data = (const uint8_t *)s, .len = strlen(s) };
}

int main(void) {
    const NodeKeypair_Owned kp_a = CryptoIdentity_keypair_from_seed(seed(1U));
    const NodeKeypair_Owned kp_b = CryptoIdentity_keypair_from_seed(seed(2U));
    const NodeKeypair_Owned kp_c = CryptoIdentity_keypair_from_seed(seed(3U));
    TEST_CHECK(setup_core(&g_core_a, kp_a, (BootSessionSalt){ .val = 0xA1U }) == 0);
    TEST_CHECK(setup_core(&g_core_b, kp_b, (BootSessionSalt){ .val = 0xB2U }) == 0);

    KringKeyring_Owned thuis;
    KringKeyring_init(&thuis);
    TEST_CHECK(KringKeyring_add_kring(&thuis, txt("thuis")) == CRYPTO_OK);
    KringKeyring_Owned buren;
    KringKeyring_init(&buren);
    TEST_CHECK(KringKeyring_add_kring(&buren, txt("buren")) == CRYPTO_OK);

    const DiscoveryLocalInfo info_a = {
        .keyring = &thuis, .local_node_id = kp_a.node_id, .local_pubkey = kp_a.public_key,
        .local_boot_salt = { .val = 0xA1U }, .local_audio_port = { .port = 4711U },
        .station_name = "Louder-ESP32"
    };
    const DiscoveryLocalInfo info_b = {
        .keyring = &thuis, .local_node_id = kp_b.node_id, .local_pubkey = kp_b.public_key,
        .local_boot_salt = { .val = 0xB2U }, .local_audio_port = { .port = 4800U },
        .station_name = "Woonkamer-PC"
    };
    const SbUdpEndpoint addr_a = { .ip = { .addr_be = 0xC0A80213U }, .port = { .port = 4710U } };
    const SbUdpEndpoint addr_b = { .ip = { .addr_be = 0xC0A80220U }, .port = { .port = 4710U } };

    /* 1. A's beacon reaches B: peer upserted, endpoint = A's IP + A's audio port, echo prepared */
    LanBeaconPacket_Owned beacon_a = {0};
    TEST_CHECK(DiscoveryEngine_build_beacon(info_a, (DiscoveryBeaconParams){
        .kring_index = 0U, .nonce = nonce(10U) }, &beacon_a) == BEACON_OK);
    TEST_CHECK(LanBeaconPacket_loan(&beacon_a).len == UHURA_LAN_BEACON_BYTES);

    DiscoveryRxResult rb = {0};
    TEST_CHECK(DiscoveryEngine_on_datagram(&g_core_b, info_b, (DiscoveryRxParams){
        .datagram = LanBeaconPacket_loan(&beacon_a), .sender = addr_a,
        .reply_nonce = nonce(20U), .now = { .us = 1000000ULL } }, &rb) == DISCOVERY_RX_PEER_UPDATED);
    TEST_CHECK(StationId_is_valid(rb.slot));
    TEST_CHECK(rb.peer_node_id.val == kp_a.node_id.val);
    TEST_CHECK(rb.audio_endpoint.ip.addr_be == addr_a.ip.addr_be);
    TEST_CHECK(rb.audio_endpoint.port.port == 4711U);
    TEST_CHECK(strcmp(rb.station_name, "Louder-ESP32") == 0);
    TEST_CHECK(rb.send_reply && rb.reply.is_valid);

    /* 2. B's echo reaches A: A learns B (audio port 4800) and does NOT answer again */
    DiscoveryRxResult ra = {0};
    TEST_CHECK(DiscoveryEngine_on_datagram(&g_core_a, info_a, (DiscoveryRxParams){
        .datagram = LanBeaconPacket_loan(&rb.reply), .sender = addr_b,
        .reply_nonce = nonce(30U), .now = { .us = 1000100ULL } }, &ra) == DISCOVERY_RX_PEER_UPDATED);
    TEST_CHECK(ra.peer_node_id.val == kp_b.node_id.val);
    TEST_CHECK(ra.audio_endpoint.port.port == 4800U);
    TEST_CHECK(!ra.send_reply); /* loop-free */
    StationId found = { .id = 0U };
    TEST_CHECK(IntercomCore_find_peer_by_node_id(&g_core_a, kp_b.node_id, &found) == CORE_OK);
    TEST_CHECK(found.id == ra.slot.id);

    /* 3. Our own reflected beacon is ignored */
    DiscoveryRxResult self = {0};
    TEST_CHECK(DiscoveryEngine_on_datagram(&g_core_a, info_a, (DiscoveryRxParams){
        .datagram = LanBeaconPacket_loan(&beacon_a), .sender = addr_a,
        .reply_nonce = nonce(40U), .now = { .us = 1000200ULL } }, &self) == DISCOVERY_RX_IGNORED_SELF);
    TEST_CHECK(!self.send_reply);

    /* 4. A beacon from another kring (neighbours) is not readable: ignored */
    const DiscoveryLocalInfo info_c = {
        .keyring = &buren, .local_node_id = kp_c.node_id, .local_pubkey = kp_c.public_key,
        .local_boot_salt = { .val = 0xC3U }, .local_audio_port = { .port = 4711U },
        .station_name = "Buurman"
    };
    LanBeaconPacket_Owned beacon_c = {0};
    TEST_CHECK(DiscoveryEngine_build_beacon(info_c, (DiscoveryBeaconParams){
        .kring_index = 0U, .nonce = nonce(50U) }, &beacon_c) == BEACON_OK);
    DiscoveryRxResult rc = {0};
    TEST_CHECK(DiscoveryEngine_on_datagram(&g_core_a, info_a, (DiscoveryRxParams){
        .datagram = LanBeaconPacket_loan(&beacon_c), .sender = addr_b,
        .reply_nonce = nonce(60U), .now = { .us = 1000300ULL } }, &rc) == DISCOVERY_RX_IGNORED_INVALID);

    /* 5. Tampered or truncated datagrams are rejected */
    LanBeaconPacket_Owned tampered = beacon_a;
    tampered.bytes[40] ^= 0x01U;
    TEST_CHECK(DiscoveryEngine_on_datagram(&g_core_b, info_b, (DiscoveryRxParams){
        .datagram = LanBeaconPacket_loan(&tampered), .sender = addr_a,
        .reply_nonce = nonce(70U), .now = { .us = 1000400ULL } }, &rc) == DISCOVERY_RX_IGNORED_INVALID);
    TEST_CHECK(DiscoveryEngine_on_datagram(&g_core_b, info_b, (DiscoveryRxParams){
        .datagram = { .data = beacon_a.bytes, .len = 50U }, .sender = addr_a,
        .reply_nonce = nonce(80U), .now = { .us = 1000500ULL } }, &rc) == DISCOVERY_RX_IGNORED_INVALID);

    /* 6. Invalid kring index for a beacon */
    LanBeaconPacket_Owned bad = {0};
    TEST_CHECK(DiscoveryEngine_build_beacon(info_a, (DiscoveryBeaconParams){
        .kring_index = 3U, .nonce = nonce(90U) }, &bad) == BEACON_ERR_INVALID_PARAMS);

    IntercomCore_wipe(&g_core_a);
    IntercomCore_wipe(&g_core_b);
    (void)printf("test_discovery_engine: all checks passed\n");
    return 0;
}
