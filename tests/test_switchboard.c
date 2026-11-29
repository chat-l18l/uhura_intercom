#include "core/crypto_identity.h"
#include "core/switchboard_engine.h"
#include "core/switchboard_proto.h"
#include "core/wire_crypto.h"

#include <stdio.h>
#include <string.h>

#define TEST_CHECK(cond)                                                            \
    do {                                                                            \
        if (!(cond)) {                                                              \
            (void)fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            return 1;                                                               \
        }                                                                           \
    } while (0)

static EntropySeed32 make_seed(uint8_t tag) {
    EntropySeed32 s;
    for (size_t i = 0U; i < sizeof(s.bytes); ++i) {
        s.bytes[i] = (uint8_t)((tag * 53U) + (uint8_t)(i * 17U) + 0x3CU);
    }
    return s;
}

static RandomNonce24 make_nonce(uint32_t seq) {
    RandomNonce24 n;
    for (size_t i = 0U; i < sizeof(n.bytes); ++i) {
        n.bytes[i] = (uint8_t)((seq * 29U) + (uint32_t)(i * 7U) + 0xA5U);
    }
    return n;
}

static SbServerSecret32 make_server_secret(void) {
    SbServerSecret32 sec;
    for (size_t i = 0U; i < sizeof(sec.bytes); ++i) {
        sec.bytes[i] = (uint8_t)(0xE1U ^ (uint8_t)(i * 11U));
    }
    return sec;
}

/* Performs full 2-step Cookie + Register handshake for a client against SwitchboardEngine */
NODISCARD static int client_register_handshake(
    SwitchboardEngine_Owned *eng,
    const SbAuthKey_Owned *sb_auth,
    const SbNodeCard_Owned *self_card,
    NodeId self_node_id,
    SbUdpEndpoint client_wan,
    MonotonicTimeUs now,
    uint32_t *io_nonce_seq,
    SbCookie16 *out_cached_cookie,
    SbServerReply_Owned *out_peer_list
) {
    /* Step 1: Send SB_REGISTER (188 B) without cookie -> expect 68 B SB_PKT_COOKIE_CHALLENGE */
    SbWirePacket_Owned reg1 = {0};
    TEST_CHECK(SbProto_seal_register(&reg1, self_node_id, (SbRegisterSealParams){
        .sb_auth_key = sb_auth,
        .outer_nonce = make_nonce((*io_nonce_seq)++),
        .cookie_echo = { .has_cookie = false },
        .self_card   = self_card
    }) == SB_PROTO_OK);
    TEST_CHECK(reg1.len == (uint16_t)UHURA_SB_REGISTER_BYTES);

    SbEngineAction_Owned act1 = {0};
    SwitchboardEngine_handle_packet(eng, (SbEnginePacketParams){
        .sender_wan  = client_wan,
        .raw_packet  = SbWirePacket_loan(&reg1),
        .reply_nonce = make_nonce((*io_nonce_seq)++),
        .now         = now
    }, &act1);

    TEST_CHECK(act1.kind == SB_ACTION_SEND_REPLY);
    TEST_CHECK(act1.packet.len == (uint16_t)UHURA_SB_CHALLENGE_BYTES);
    TEST_CHECK(act1.packet.len < reg1.len); /* Anti-amplification verified at runtime too! */

    SbServerReply_Owned ch_reply = {0};
    TEST_CHECK(SbProto_open_server_reply(
        sb_auth,
        SbWirePacket_loan(&act1.packet),
        &ch_reply
    ) == SB_PROTO_OK);
    TEST_CHECK(ch_reply.kind == SB_PKT_COOKIE_CHALLENGE);
    TEST_CHECK(ch_reply.challenge_cookie.has_cookie);
    *out_cached_cookie = ch_reply.challenge_cookie;

    /* Step 2: Echo stateless cookie -> expect SB_PKT_PEER_LIST */
    SbWirePacket_Owned reg2 = {0};
    TEST_CHECK(SbProto_seal_register(&reg2, self_node_id, (SbRegisterSealParams){
        .sb_auth_key = sb_auth,
        .outer_nonce = make_nonce((*io_nonce_seq)++),
        .cookie_echo = *out_cached_cookie,
        .self_card   = self_card
    }) == SB_PROTO_OK);

    SbEngineAction_Owned act2 = {0};
    SwitchboardEngine_handle_packet(eng, (SbEnginePacketParams){
        .sender_wan  = client_wan,
        .raw_packet  = SbWirePacket_loan(&reg2),
        .reply_nonce = make_nonce((*io_nonce_seq)++),
        .now         = now
    }, &act2);

    TEST_CHECK(act2.kind == SB_ACTION_SEND_REPLY);
    TEST_CHECK(SbProto_open_server_reply(
        sb_auth,
        SbWirePacket_loan(&act2.packet),
        out_peer_list
    ) == SB_PROTO_OK);
    TEST_CHECK(out_peer_list->kind == SB_PKT_PEER_LIST);
    return 0;
}

int main(void) {
    uint32_t nseq       = 1U;
    MonotonicTimeUs now = { .us = 5000000ULL };

    /* 1. Zero-Knowledge Server Token setup:
     *    Switchboard gets ONLY the 64-char hex SbAuthToken for "gezin-oetelaar", NEVER KringKey! */
    const ByteSlice_Loaned kr_gezin = {
        .data = (const uint8_t *)"gezin-oetelaar-9f4k",
        .len  = 19U
    };
    const ByteSlice_Loaned kr_schoonma = {
        .data = (const uint8_t *)"schoonma-7x3p",
        .len  = 13U
    };

    KringKey_Owned gezin_e2e_key    = KringKey_derive(kr_gezin);
    SbAuthKey_Owned gezin_sb_auth   = SbProto_derive_auth_key(kr_gezin);
    KringKey_Owned schoonma_e2e_key = KringKey_derive(kr_schoonma);
    SbAuthKey_Owned schoonma_sb_auth = SbProto_derive_auth_key(kr_schoonma);

    /* Ensure domain separation: SwitchboardAuthKey != KringKey! */
    TEST_CHECK(memcmp(gezin_e2e_key.key_bytes, gezin_sb_auth.auth_key, 32U) != 0);

    const SbAuthTokenHex gezin_hex = SbProto_format_auth_token(&gezin_sb_auth);
    SbAuthKey_Owned server_parsed_gezin = {0};
    TEST_CHECK(SbProto_parse_auth_token(
        (ByteSlice_Loaned){ .data = (const uint8_t *)gezin_hex.chars, .len = 64U },
        &server_parsed_gezin
    ) == SB_PROTO_OK);

    SwitchboardEngine_Owned eng;
    SwitchboardEngine_init(&eng, make_server_secret());
    SwitchboardEngine_begin_reload(&eng);
    TEST_CHECK(SwitchboardEngine_add_kring_by_key(&eng, (SbAddKringKeyParams){
        .label    = "gezin-zk",
        .auth_key = &server_parsed_gezin
    }) == SB_ENG_OK);
    TEST_CHECK(SwitchboardEngine_add_kring_by_name(&eng, (SbAddKringNameParams){
        .label      = "schoonma",
        .kring_name = kr_schoonma
    }) == SB_ENG_OK);
    SwitchboardEngine_commit_reload(&eng);

    /* Create 3 stations: Ma (gezin), Zus (gezin + schoonma), Schoonma (schoonma) */
    NodeKeypair_Owned ma_kp       = CryptoIdentity_keypair_from_seed(make_seed(1U));
    NodeKeypair_Owned zus_kp      = CryptoIdentity_keypair_from_seed(make_seed(2U));
    NodeKeypair_Owned schoonma_kp = CryptoIdentity_keypair_from_seed(make_seed(3U));

    const SbUdpEndpoint ma_wan       = { .ip = { .addr_be = 0x54180A01U }, .port = { .port = 4711U } };
    const SbUdpEndpoint zus_wan      = { .ip = { .addr_be = 0x64400B22U }, .port = { .port = 51920U } };
    const SbUdpEndpoint schoonma_wan = { .ip = { .addr_be = 0x55900C33U }, .port = { .port = 4711U } };

    SbNodeCard_Owned ma_card = {0};
    TEST_CHECK(SbNodeCard_seal(&ma_card, (SbNodeCardSealParams){
        .kring_key      = &gezin_e2e_key,
        .nonce          = make_nonce(nseq++),
        .sender_node_id = ma_kp.node_id,
        .sender_pubkey  = ma_kp.public_key,
        .boot_salt      = { .val = 0x11223344U },
        .lan_endpoint   = { .ip = { .addr_be = 0xC0A80132U }, .port = { .port = 4711U } },
        .station_name   = "Ma - Woonkamer"
    }) == SB_PROTO_OK);

    SbNodeCard_Owned zus_gezin_card = {0};
    TEST_CHECK(SbNodeCard_seal(&zus_gezin_card, (SbNodeCardSealParams){
        .kring_key      = &gezin_e2e_key,
        .nonce          = make_nonce(nseq++),
        .sender_node_id = zus_kp.node_id,
        .sender_pubkey  = zus_kp.public_key,
        .boot_salt      = { .val = 0x55667788U },
        .lan_endpoint   = { .ip = { .addr_be = 0x0A000014U }, .port = { .port = 4711U } },
        .station_name   = "Zus - Mobiel"
    }) == SB_PROTO_OK);

    SbNodeCard_Owned schoonma_card = {0};
    TEST_CHECK(SbNodeCard_seal(&schoonma_card, (SbNodeCardSealParams){
        .kring_key      = &schoonma_e2e_key,
        .nonce          = make_nonce(nseq++),
        .sender_node_id = schoonma_kp.node_id,
        .sender_pubkey  = schoonma_kp.public_key,
        .boot_salt      = { .val = 0x99AABBCCU },
        .lan_endpoint   = { .ip = { .addr_be = 0xC0A8020AU }, .port = { .port = 4711U } },
        .station_name   = "Schoonmoeder"
    }) == SB_PROTO_OK);

    /* 2. Register Ma (gezin), Schoonmoeder (schoonma), and Zus (gezin) */
    SbCookie16 ma_cookie       = {0};
    SbCookie16 schoonma_cookie = {0};
    SbCookie16 zus_cookie      = {0};
    SbServerReply_Owned list   = {0};

    TEST_CHECK(client_register_handshake(
        &eng, &gezin_sb_auth, &ma_card, ma_kp.node_id, ma_wan, now, &nseq, &ma_cookie, &list
    ) == 0);
    TEST_CHECK(list.peer_count == 0U); /* Ma is first in gezin */

    TEST_CHECK(client_register_handshake(
        &eng, &schoonma_sb_auth, &schoonma_card, schoonma_kp.node_id,
        schoonma_wan, now, &nseq, &schoonma_cookie, &list
    ) == 0);
    TEST_CHECK(list.peer_count == 0U); /* Schoonmoeder CANNOT see Ma! */

    TEST_CHECK(client_register_handshake(
        &eng, &gezin_sb_auth, &zus_gezin_card, zus_kp.node_id, zus_wan, now, &nseq, &zus_cookie, &list
    ) == 0);
    TEST_CHECK(list.peer_count == 1U); /* Zus sees ONLY Ma in gezin, NOT Schoonmoeder! */
    TEST_CHECK(list.peers[0].wan_endpoint.ip.addr_be == ma_wan.ip.addr_be);
    TEST_CHECK(list.peers[0].wan_endpoint.port.port == ma_wan.port.port);

    /* Zus decrypts Ma's opaque SbNodeCard end-to-end using gezin_e2e_key */
    SbNodeCardInfo ma_card_opened = {0};
    TEST_CHECK(SbNodeCard_open(&gezin_e2e_key, &list.peers[0].card, &ma_card_opened) == SB_PROTO_OK);
    TEST_CHECK(ma_card_opened.node_id.val == ma_kp.node_id.val);
    TEST_CHECK(strcmp(ma_card_opened.station_name, "Ma - Woonkamer") == 0);
    TEST_CHECK(ma_card_opened.lan_endpoint.ip.addr_be == 0xC0A80132U);

    /* 3. Spoofed-IP Replay Attack Defense:
     *    Attacker replays Ma's valid cookie-bearing SB_REGISTER from victim IP 9.9.9.9:53!
     *    MUST NOT return peer list (no amplification!) and MUST NOT overwrite Ma's WAN IP! */
    SbWirePacket_Owned ma_valid_reg = {0};
    TEST_CHECK(SbProto_seal_register(&ma_valid_reg, ma_kp.node_id, (SbRegisterSealParams){
        .sb_auth_key = &gezin_sb_auth,
        .outer_nonce = make_nonce(nseq++),
        .cookie_echo = ma_cookie,
        .self_card   = &ma_card
    }) == SB_PROTO_OK);

    const SbUdpEndpoint victim_wan = { .ip = { .addr_be = 0x09090909U }, .port = { .port = 53U } };
    SbEngineAction_Owned spoof_act = {0};
    SwitchboardEngine_handle_packet(&eng, (SbEnginePacketParams){
        .sender_wan  = victim_wan,
        .raw_packet  = SbWirePacket_loan(&ma_valid_reg),
        .reply_nonce = make_nonce(nseq++),
        .now         = now
    }, &spoof_act);
    TEST_CHECK(spoof_act.kind == SB_ACTION_SEND_REPLY);
    TEST_CHECK(spoof_act.packet.len == (uint16_t)UHURA_SB_CHALLENGE_BYTES); /* Only 68B challenge! */

    /* Unknown Kring / Internet scanner packet -> 0 bytes sent (SB_ACTION_DROP)! */
    const ByteSlice_Loaned unknown_kr = { .data = (const uint8_t *)"hacker-kring", .len = 12U };
    SbAuthKey_Owned hacker_auth = SbProto_derive_auth_key(unknown_kr);
    SbWirePacket_Owned hacker_reg = {0};
    TEST_CHECK(SbProto_seal_register(&hacker_reg, ma_kp.node_id, (SbRegisterSealParams){
        .sb_auth_key = &hacker_auth,
        .outer_nonce = make_nonce(nseq++),
        .cookie_echo = { .has_cookie = false },
        .self_card   = &ma_card
    }) == SB_PROTO_OK);
    SbEngineAction_Owned drop_act = {0};
    SwitchboardEngine_handle_packet(&eng, (SbEnginePacketParams){
        .sender_wan  = victim_wan,
        .raw_packet  = SbWirePacket_loan(&hacker_reg),
        .reply_nonce = make_nonce(nseq++),
        .now         = now
    }, &drop_act);
    TEST_CHECK(drop_act.kind == SB_ACTION_DROP);

    /* 4. Blind 16-Byte Relay (Zus behind 4G CGNAT -> Amsterdam -> Ma's unspoofed WAN IP!) */
    SharedSessionKey_Owned sess_zus_ma = {0};
    SharedSessionKey_Owned sess_ma_zus = {0};
    TEST_CHECK(CryptoIdentity_derive_session_key(&zus_kp, ma_kp.public_key, &sess_zus_ma) == CRYPTO_OK);
    TEST_CHECK(CryptoIdentity_derive_session_key(&ma_kp, zus_kp.public_key, &sess_ma_zus) == CRYPTO_OK);

    uint8_t opus_voice[40];
    memset(opus_voice, 0x77U, sizeof(opus_voice));
    WireDatagram_Owned inner_v2 = {0};
    TEST_CHECK(WireCrypto_seal(&inner_v2, (WireCryptoSealParams){
        .session          = &sess_zus_ma,
        .sender_node_id   = zus_kp.node_id,
        .sender_boot_salt = { .val = 0x55667788U },
        .counter          = { .val = 1ULL },
        .kind             = PACKET_KIND_AUDIO,
        .flags            = { .bits = 0U },
        .talk_session     = { .id = 3U },
        .seq              = { .num = 1U },
        .payload          = { .data = opus_voice, .len = sizeof(opus_voice) }
    }) == WIRE_CRYPTO_OK);
    TEST_CHECK(inner_v2.len == 84U);

    SbWirePacket_Owned relay_pkt = {0};
    TEST_CHECK(SbProto_wrap_relay(&relay_pkt, (SbRelayWrapParams){
        .sb_auth_key       = &gezin_sb_auth,
        .dest_node_id      = ma_kp.node_id,
        .inner_v2_datagram = WireDatagram_loan(&inner_v2)
    }) == SB_PROTO_OK);
    TEST_CHECK(relay_pkt.len == 100U); /* 16B blind relay header + 84B 'UHUR' v2 voice */

    SbEngineAction_Owned relay_act = {0};
    SwitchboardEngine_handle_packet(&eng, (SbEnginePacketParams){
        .sender_wan  = zus_wan,
        .raw_packet  = SbWirePacket_loan(&relay_pkt),
        .reply_nonce = make_nonce(nseq++),
        .now         = now
    }, &relay_act);

    TEST_CHECK(relay_act.kind == SB_ACTION_FORWARD_DATAGRAM);
    /* Proves Ma's WAN IP was NOT hijacked by the earlier spoofed-IP attack! */
    TEST_CHECK(relay_act.target_wan.ip.addr_be == ma_wan.ip.addr_be);
    TEST_CHECK(relay_act.target_wan.port.port == ma_wan.port.port);
    TEST_CHECK(relay_act.packet.len == 84U);

    /* Ma receives the forwarded 84B packet directly and decrypts it end-to-end! */
    WireCryptoUnmaskedHeader unmasked = {0};
    TEST_CHECK(WireCrypto_unmask_header((WireCryptoUnmaskParams){
        .session      = &sess_ma_zus,
        .raw_datagram = SbWirePacket_loan(&relay_act.packet)
    }, &unmasked) == WIRE_CRYPTO_OK);
    WireCryptoDecryptedPacket_Owned ma_dec = {0};
    TEST_CHECK(WireCrypto_open((WireCryptoOpenParams){
        .session              = &sess_ma_zus,
        .expected_sender_id   = zus_kp.node_id,
        .expected_sender_salt = { .val = 0x55667788U },
        .unmasked_counter     = unmasked.counter,
        .raw_datagram         = SbWirePacket_loan(&relay_act.packet)
    }, &ma_dec) == WIRE_CRYPTO_OK);
    TEST_CHECK(ma_dec.payload_len == sizeof(opus_voice));
    TEST_CHECK(memcmp(ma_dec.payload, opus_voice, sizeof(opus_voice)) == 0);

    /* Cross-Kring relay attempt (Schoonmoeder trying to relay to Ma) MUST be dropped! */
    SbWirePacket_Owned cross_relay = {0};
    TEST_CHECK(SbProto_wrap_relay(&cross_relay, (SbRelayWrapParams){
        .sb_auth_key       = &schoonma_sb_auth,
        .dest_node_id      = ma_kp.node_id,
        .inner_v2_datagram = WireDatagram_loan(&inner_v2)
    }) == SB_PROTO_OK);
    SbEngineAction_Owned cross_act = {0};
    SwitchboardEngine_handle_packet(&eng, (SbEnginePacketParams){
        .sender_wan  = schoonma_wan,
        .raw_packet  = SbWirePacket_loan(&cross_relay),
        .reply_nonce = make_nonce(nseq++),
        .now         = now
    }, &cross_act);
    TEST_CHECK(cross_act.kind == SB_ACTION_DROP);

    /* 5. SIGHUP Live Hot-Reload: keep "gezin-zk", remove "schoonma" -> gezin peers stay alive! */
    SwitchboardEngine_begin_reload(&eng);
    TEST_CHECK(SwitchboardEngine_add_kring_by_key(&eng, (SbAddKringKeyParams){
        .label    = "gezin-zk",
        .auth_key = &server_parsed_gezin
    }) == SB_ENG_OK);
    SwitchboardEngine_commit_reload(&eng);

    SbEngineAction_Owned after_reload_act = {0};
    SwitchboardEngine_handle_packet(&eng, (SbEnginePacketParams){
        .sender_wan  = zus_wan,
        .raw_packet  = SbWirePacket_loan(&relay_pkt),
        .reply_nonce = make_nonce(nseq++),
        .now         = now
    }, &after_reload_act);
    TEST_CHECK(after_reload_act.kind == SB_ACTION_FORWARD_DATAGRAM);

    /* 6. Per-IP Token-Bucket Rate Limiter flood test + monotonic refill */
    const SbUdpEndpoint flood_ip = { .ip = { .addr_be = 0xCB007199U }, .port = { .port = 9999U } };
    const uint64_t rl_before = eng.stat_dropped_rate_limit;
    for (uint32_t i = 0U; i < 80U; ++i) {
        SbEngineAction_Owned fa = {0};
        SwitchboardEngine_handle_packet(&eng, (SbEnginePacketParams){
            .sender_wan  = flood_ip,
            .raw_packet  = SbWirePacket_loan(&hacker_reg),
            .reply_nonce = make_nonce(nseq++),
            .now         = now /* 0 us elapsed -> exhausts 64-token burst at i=64! */
        }, &fa);
    }
    TEST_CHECK(eng.stat_dropped_rate_limit == (rl_before + 16ULL));

    /* Advance monotonic clock by 1.0 s -> refills tokens cleanly! */
    now.us += 1000000ULL;
    const uint64_t rl_mid = eng.stat_dropped_rate_limit;
    SbEngineAction_Owned post_refill = {0};
    SwitchboardEngine_handle_packet(&eng, (SbEnginePacketParams){
        .sender_wan  = flood_ip,
        .raw_packet  = SbWirePacket_loan(&hacker_reg),
        .reply_nonce = make_nonce(nseq++),
        .now         = now
    }, &post_refill);
    TEST_CHECK(eng.stat_dropped_rate_limit == rl_mid);

    SharedSessionKey_wipe(&sess_zus_ma);
    SharedSessionKey_wipe(&sess_ma_zus);
    NodeKeypair_wipe(&ma_kp);
    NodeKeypair_wipe(&zus_kp);
    NodeKeypair_wipe(&schoonma_kp);
    KringKey_wipe(&gezin_e2e_key);
    KringKey_wipe(&schoonma_e2e_key);
    SbAuthKey_wipe(&gezin_sb_auth);
    SbAuthKey_wipe(&schoonma_sb_auth);
    SbAuthKey_wipe(&server_parsed_gezin);
    SbAuthKey_wipe(&hacker_auth);
    SwitchboardEngine_wipe(&eng);
    return 0;
}
