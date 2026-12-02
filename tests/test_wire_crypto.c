#include "core/crypto_identity.h"
#include "core/intercom_core.h"
#include "core/lan_beacon.h"
#include "core/wire_crypto.h"
#include "core/wire_proto.h"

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
        s.bytes[i] = (uint8_t)((tag * 41U) + (uint8_t)(i * 19U) + 0x5AU);
    }
    return s;
}

static bool contains_uhur_magic(ByteSlice_Loaned slice) {
    if (slice.len < 4U) {
        return false;
    }
    for (size_t i = 0U; (i + 4U) <= slice.len; ++i) {
        if ((slice.data[i] == 'U') &&
            (slice.data[i + 1U] == 'H') &&
            (slice.data[i + 2U] == 'U') &&
            (slice.data[i + 3U] == 'R')) {
            return true;
        }
    }
    return false;
}

static void fill_sine_frame(PcmFrame_Owned *out, uint32_t frame_idx) {
    static const int16_t TONE_LUT[16] = {
           0,  3200,  5900,  7800,  8500,  7800,  5900,  3200,
           0, -3200, -5900, -7800, -8500, -7800, -5900, -3200
    };
    PcmFrame_init_silence(out);
    for (size_t i = 0U; i < (size_t)UHURA_SAMPLES_PER_FRAME; ++i) {
        const size_t idx = ((size_t)frame_idx * (size_t)UHURA_SAMPLES_PER_FRAME + i) & 0x0FU;
        out->samples[i] = TONE_LUT[idx];
    }
}

static uint16_t frame_peak_abs(const PcmFrame_Owned *frame) {
    uint16_t peak = 0U;
    for (size_t i = 0U; i < (size_t)UHURA_SAMPLES_PER_FRAME; ++i) {
        const int32_t v = (int32_t)frame->samples[i];
        const uint16_t a = (v < 0) ? (uint16_t)(-v) : (uint16_t)v;
        if (a > peak) {
            peak = a;
        }
    }
    return peak;
}

NODISCARD static int test_packet_sizes_loss_and_replay(void) {
    NodeKeypair_Owned alice_kp = CryptoIdentity_keypair_from_seed(make_seed(1U));
    NodeKeypair_Owned bob_kp   = CryptoIdentity_keypair_from_seed(make_seed(2U));
    const BootSessionSalt alice_salt = { .val = 0xCAFE1234U };

    SharedSessionKey_Owned sess_ab = {0};
    SharedSessionKey_Owned sess_ba = {0};
    TEST_CHECK(CryptoIdentity_derive_session_key(&alice_kp, bob_kp.public_key, &sess_ab) == CRYPTO_OK);
    TEST_CHECK(CryptoIdentity_derive_session_key(&bob_kp, alice_kp.public_key, &sess_ba) == CRYPTO_OK);

    /* 1. Exact packet sizes: 44B control, 84B 40-byte Opus speech, 300B max Opus */
    WireDatagram_Owned hb_pkt = {0};
    TEST_CHECK(WireCrypto_seal(&hb_pkt, (WireCryptoSealParams){
        .session          = &sess_ab,
        .sender_node_id   = alice_kp.node_id,
        .sender_boot_salt = alice_salt,
        .counter          = { .val = 1ULL },
        .kind             = PACKET_KIND_HEARTBEAT,
        .flags            = { .bits = 0U },
        .talk_session     = { .id = 0U },
        .seq              = { .num = 0U },
        .payload          = { .data = NULL, .len = 0U }
    }) == WIRE_CRYPTO_OK);
    TEST_CHECK(hb_pkt.len == 44U);
    TEST_CHECK(!contains_uhur_magic(WireDatagram_loan(&hb_pkt)));

    uint8_t opus40[40];
    for (size_t i = 0U; i < sizeof(opus40); ++i) {
        opus40[i] = (uint8_t)(0xA0U + i);
    }

    WireDatagram_Owned voice_pkt1 = {0};
    WireDatagram_Owned voice_pkt2 = {0};
    TEST_CHECK(WireCrypto_seal(&voice_pkt1, (WireCryptoSealParams){
        .session          = &sess_ab,
        .sender_node_id   = alice_kp.node_id,
        .sender_boot_salt = alice_salt,
        .counter          = { .val = 2ULL },
        .kind             = PACKET_KIND_AUDIO,
        .flags            = { .bits = 0U },
        .talk_session     = { .id = 7U },
        .seq              = { .num = 10U },
        .payload          = { .data = opus40, .len = sizeof(opus40) }
    }) == WIRE_CRYPTO_OK);
    TEST_CHECK(voice_pkt1.len == 84U);
    TEST_CHECK(!contains_uhur_magic(WireDatagram_loan(&voice_pkt1)));

    TEST_CHECK(WireCrypto_seal(&voice_pkt2, (WireCryptoSealParams){
        .session          = &sess_ab,
        .sender_node_id   = alice_kp.node_id,
        .sender_boot_salt = alice_salt,
        .counter          = { .val = 3ULL },
        .kind             = PACKET_KIND_AUDIO,
        .flags            = { .bits = 0U },
        .talk_session     = { .id = 7U },
        .seq              = { .num = 11U },
        .payload          = { .data = opus40, .len = sizeof(opus40) }
    }) == WIRE_CRYPTO_OK);
    /* Outer 12B masked header MUST change completely on every packet */
    TEST_CHECK(memcmp(voice_pkt1.bytes, voice_pkt2.bytes, 12U) != 0);

    uint8_t opus256[UHURA_MAX_OPUS_BYTES];
    memset(opus256, 0x5CU, sizeof(opus256));
    WireDatagram_Owned max_pkt = {0};
    TEST_CHECK(WireCrypto_seal(&max_pkt, (WireCryptoSealParams){
        .session          = &sess_ab,
        .sender_node_id   = alice_kp.node_id,
        .sender_boot_salt = alice_salt,
        .counter          = { .val = 4ULL },
        .kind             = PACKET_KIND_AUDIO,
        .flags            = { .bits = 0U },
        .talk_session     = { .id = 7U },
        .seq              = { .num = 12U },
        .payload          = { .data = opus256, .len = sizeof(opus256) }
    }) == WIRE_CRYPTO_OK);
    TEST_CHECK(max_pkt.len == 300U);

    /* 2. Out-of-order & massive packet loss resilience (counters 10, 8, 500, 498) */
    ReplayWindow_Owned rwin = {0};
    ReplayWindow_init(&rwin, alice_salt);

    const uint64_t arrival_order[4] = { 10ULL, 8ULL, 500ULL, 498ULL };
    for (size_t k = 0U; k < 4U; ++k) {
        WireDatagram_Owned d = {0};
        TEST_CHECK(WireCrypto_seal(&d, (WireCryptoSealParams){
            .session          = &sess_ab,
            .sender_node_id   = alice_kp.node_id,
            .sender_boot_salt = alice_salt,
            .counter          = { .val = arrival_order[k] },
            .kind             = PACKET_KIND_AUDIO,
            .flags            = { .bits = 0U },
            .talk_session     = { .id = 9U },
            .seq              = { .num = (uint32_t)arrival_order[k] },
            .payload          = { .data = opus40, .len = sizeof(opus40) }
        }) == WIRE_CRYPTO_OK);

        WireCryptoUnmaskedHeader hdr = {0};
        TEST_CHECK(WireCrypto_unmask_header((WireCryptoUnmaskParams){
            .session      = &sess_ba,
            .raw_datagram = WireDatagram_loan(&d)
        }, &hdr) == WIRE_CRYPTO_OK);
        TEST_CHECK(hdr.sender_short_id.val == WireCrypto_short_id_from_node(alice_kp.node_id).val);
        TEST_CHECK(hdr.counter.val == arrival_order[k]);
        TEST_CHECK(ReplayWindow_check(&rwin, hdr.counter));

        WireCryptoDecryptedPacket_Owned opened = {0};
        TEST_CHECK(WireCrypto_open((WireCryptoOpenParams){
            .session              = &sess_ba,
            .expected_sender_id   = alice_kp.node_id,
            .expected_sender_salt = alice_salt,
            .unmasked_counter     = hdr.counter,
            .raw_datagram         = WireDatagram_loan(&d)
        }, &opened) == WIRE_CRYPTO_OK);
        ReplayWindow_accept(&rwin, hdr.counter);

        TEST_CHECK(opened.payload_len == sizeof(opus40));
        TEST_CHECK(memcmp(opened.payload, opus40, sizeof(opus40)) == 0);
    }

    /* 3. Replay & old-packet rejection (>64 behind 500 is 10; duplicate is 498) */
    TEST_CHECK(!ReplayWindow_check(&rwin, (PacketCounter){ .val = 498ULL }));
    TEST_CHECK(!ReplayWindow_check(&rwin, (PacketCounter){ .val = 10ULL }));
    TEST_CHECK(!ReplayWindow_check(&rwin, (PacketCounter){ .val = 0ULL }));

    /* Bit-flip tampering in outer header OR ciphertext MUST fail Poly1305 */
    WireDatagram_Owned tampered = voice_pkt1;
    tampered.bytes[20] ^= 0x01U;
    WireCryptoDecryptedPacket_Owned bad_open = {0};
    TEST_CHECK(WireCrypto_open((WireCryptoOpenParams){
        .session              = &sess_ba,
        .expected_sender_id   = alice_kp.node_id,
        .expected_sender_salt = alice_salt,
        .unmasked_counter     = { .val = 2ULL },
        .raw_datagram         = WireDatagram_loan(&tampered)
    }, &bad_open) == WIRE_CRYPTO_ERR_AUTH_FAILED);

    /* Cold reboot salt update resets ReplayWindow cleanly */
    const BootSessionSalt reboot_salt = { .val = 0x778899AAU };
    ReplayWindow_update_boot_salt(&rwin, reboot_salt);
    TEST_CHECK(ReplayWindow_check(&rwin, (PacketCounter){ .val = 1ULL }));

    NodeKeypair_wipe(&alice_kp);
    NodeKeypair_wipe(&bob_kp);
    SharedSessionKey_wipe(&sess_ab);
    SharedSessionKey_wipe(&sess_ba);
    return 0;
}

/* Routes outbox datagrams from sender_core to a specific receiver_core */
static void deliver_encrypted_outbox(
    IntercomCore_Owned *sender_core,
    StationId sender_slot_for_target,
    IntercomCore_Owned *receiver_core,
    MonotonicTimeUs now,
    size_t *io_delivered_count
) {
    TxEnvelope_Owned env = {0};
    for (size_t guard = 0U; guard < (size_t)UHURA_TX_OUTBOX_CAPACITY; ++guard) {
        if (IntercomCore_pop_tx_move(sender_core, &env) != CORE_OK) {
            break;
        }
        /* Every packet on the wire in v2 MUST be Zero-Magic (44..300B, no 'UHUR') */
        assert(env.datagram.len >= UHURA_WIRE_V2_MIN_BYTES);
        assert(!contains_uhur_magic(WireDatagram_loan(&env.datagram)));

        if (TargetPeerMask_contains(env.recipients, sender_slot_for_target)) {
            IntercomCore_on_rx_datagram(receiver_core, (IntercomRxDatagramParams){
                .raw_datagram = WireDatagram_loan(&env.datagram),
                .now          = now
            });
            if (io_delivered_count != NULL) {
                *io_delivered_count += 1U;
            }
        }
    }
}

NODISCARD static int test_dynamic_nodes_care_listen_and_dos(void) {
    /*
     * 3 dynamic off-grid stations with DIFFERENT discovery orders (no shared slot numbering!):
     *   - Zolder (Edwin): discovers Ma first (slot 1), Zus second (slot 2)
     *   - Ma (Woonkamer): discovers Zus first (slot 1), Zolder second (slot 2)
     *   - Zus (Schuur)  : discovers Ma first (slot 1), Zolder second (slot 2)
     *
     * Ma pre-configures allow_listen ONLY for Zolder's NodeCode string BEFORE discovery!
     */
    NodeKeypair_Owned zolder_kp = CryptoIdentity_keypair_from_seed(make_seed(10U));
    NodeKeypair_Owned ma_kp     = CryptoIdentity_keypair_from_seed(make_seed(20U));
    NodeKeypair_Owned zus_kp    = CryptoIdentity_keypair_from_seed(make_seed(30U));

    const NodeId zolder_id          = zolder_kp.node_id;
    const NodePublicKey zolder_pub  = zolder_kp.public_key;
    const NodeId ma_id              = ma_kp.node_id;
    const NodePublicKey ma_pub      = ma_kp.public_key;
    const NodeId zus_id             = zus_kp.node_id;
    const NodePublicKey zus_pub     = zus_kp.public_key;

    const BootSessionSalt zolder_salt1 = { .val = 0x11112222U };
    const BootSessionSalt ma_salt      = { .val = 0x33334444U };
    const BootSessionSalt zus_salt     = { .val = 0x55556666U };

    const IntercomConfigParams cfg = {
        .local_station   = { .id = 1U },
        .opus_bitrate    = { .bps = 32000U },
        .fec_mode        = FEC_ENABLED,
        .jitter_prefetch = { .count = 2U },
        .hangover_frames = { .count = 2U },
        .chime_mode      = CHIME_DISABLED
    };

    IntercomCore_Owned zolder = {0};
    IntercomCore_Owned ma     = {0};
    IntercomCore_Owned zus    = {0};
    TEST_CHECK(IntercomCore_init(&zolder, cfg) == CORE_OK);
    TEST_CHECK(IntercomCore_init(&ma, cfg) == CORE_OK);
    TEST_CHECK(IntercomCore_init(&zus, cfg) == CORE_OK);

    TEST_CHECK(IntercomCore_enable_crypto(&zolder, &zolder_kp, zolder_salt1) == CORE_OK);
    TEST_CHECK(!zolder_kp.is_valid); /* Rule 2: move wiped source! */
    TEST_CHECK(IntercomCore_enable_crypto(&ma, &ma_kp, ma_salt) == CORE_OK);
    TEST_CHECK(IntercomCore_enable_crypto(&zus, &zus_kp, zus_salt) == CORE_OK);

    /* Ma pre-authorizes Zolder via formatted "XXXX-XXXX-XXXX-XXXX" NodeCode BEFORE discovery */
    const NodeCodeString zolder_code = CryptoIdentity_format_node_code(zolder_id);
    NodeId parsed_zolder_id = {0};
    TEST_CHECK(CryptoIdentity_parse_node_code(
        (ByteSlice_Loaned){ .data = (const uint8_t *)zolder_code.chars, .len = 19U },
        &parsed_zolder_id
    ) == CRYPTO_OK);
    TEST_CHECK(IntercomCore_set_node_listen_permission(&ma, (NodeListenPermissionParams){
        .peer_node_id = parsed_zolder_id,
        .permission   = LISTEN_PERM_ALLOWED
    }) == CORE_OK);

    IntercomCore_set_user_volume(&ma, (VolumePercent){ .pct = 20U });
    IntercomCore_set_care_listen_duration(&ma, (SlotCount){ .count = 30U }); /* 300 ms for fast test */

    /* Asymmetric discovery order! */
    MonotonicTimeUs now = { .us = 1000000ULL };
    StationId zolder_slot_ma  = {0};
    StationId zolder_slot_zus = {0};
    TEST_CHECK(IntercomCore_upsert_discovered_peer(&zolder, (DiscoveredPeerParams){
        .peer_node_id   = ma_id,
        .peer_pubkey    = ma_pub,
        .peer_boot_salt = ma_salt,
        .station_name   = "Ma - Woonkamer",
        .now            = now
    }, &zolder_slot_ma) == CORE_OK);
    TEST_CHECK(IntercomCore_upsert_discovered_peer(&zolder, (DiscoveredPeerParams){
        .peer_node_id   = zus_id,
        .peer_pubkey    = zus_pub,
        .peer_boot_salt = zus_salt,
        .station_name   = "Zus - Schuur",
        .now            = now
    }, &zolder_slot_zus) == CORE_OK);
    TEST_CHECK(zolder_slot_ma.id == 1U);
    TEST_CHECK(zolder_slot_zus.id == 2U);

    /* On Ma: Zus is discovered FIRST (slot 1), Zolder SECOND (slot 2)! */
    StationId ma_slot_zus    = {0};
    StationId ma_slot_zolder = {0};
    TEST_CHECK(IntercomCore_upsert_discovered_peer(&ma, (DiscoveredPeerParams){
        .peer_node_id   = zus_id,
        .peer_pubkey    = zus_pub,
        .peer_boot_salt = zus_salt,
        .station_name   = "Zus - Schuur",
        .now            = now
    }, &ma_slot_zus) == CORE_OK);
    TEST_CHECK(IntercomCore_upsert_discovered_peer(&ma, (DiscoveredPeerParams){
        .peer_node_id   = zolder_id,
        .peer_pubkey    = zolder_pub,
        .peer_boot_salt = zolder_salt1,
        .station_name   = "Edwin - Zolder",
        .now            = now
    }, &ma_slot_zolder) == CORE_OK);
    TEST_CHECK(ma_slot_zus.id == 1U);
    TEST_CHECK(ma_slot_zolder.id == 2U);

    /* Verify pre-configured NodeId permission bound ONLY to Zolder (slot 2 on Ma), NOT Zus (slot 1) */
    TEST_CHECK(ma.peers[ma_slot_zus.id - 1U].listen_perm == LISTEN_PERM_DENIED);
    TEST_CHECK(ma.peers[ma_slot_zolder.id - 1U].listen_perm == LISTEN_PERM_ALLOWED);

    /* 1. Downgrade & DoS garbage flood test on Ma: cleartext v1 + random 84B flood MUST drop */
    WireDatagram_Owned fake_v1 = {0};
    TEST_CHECK(WireProto_serialize(&fake_v1, (WireSerializeParams){
        .kind    = PACKET_KIND_CARE_CALL_START,
        .sender  = { .id = 2U },
        .flags   = { .bits = (uint8_t)WIRE_FLAG_CARE_CALL },
        .session = { .id = 1U },
        .seq     = { .num = 0U },
        .targets = TargetPeerMask_all(),
        .payload = { .data = NULL, .len = 0U }
    }) == WIRE_OK);
    IntercomCore_on_rx_datagram(&ma, (IntercomRxDatagramParams){
        .raw_datagram = WireDatagram_loan(&fake_v1),
        .now          = now
    });
    TEST_CHECK(ma.rx_dropped_packets == 1U);
    TEST_CHECK(IntercomCore_effective_volume(&ma).pct == 20U);

    uint8_t garbage84[84];
    for (uint32_t g = 0U; g < 50U; ++g) {
        for (size_t b = 0U; b < sizeof(garbage84); ++b) {
            garbage84[b] = (uint8_t)((g * 31U) + (uint32_t)(b * 13U));
        }
        IntercomCore_on_rx_datagram(&ma, (IntercomRxDatagramParams){
            .raw_datagram = { .data = garbage84, .len = sizeof(garbage84) },
            .now          = now,
            .hinted_sender = ma_slot_zolder
        });
    }
    TEST_CHECK(ma.rx_dropped_packets == 51U);

    /* 2. Zolder performs encrypted CALL_KIND_CARE_LISTEN to Ma (despite different local slot IDs!) */
    IntercomCore_set_targets(&zolder, TargetPeerMask_from_station(zolder_slot_ma));
    IntercomCore_set_ptt_command(&zolder, (PttCommandParams){
        .button    = PTT_PRESSED,
        .call_kind = CALL_KIND_CARE_LISTEN
    });

    PcmFrame_Owned mic_tone  = {0};
    PcmFrame_Owned silence   = {0};
    PcmFrame_Owned spk_out   = {0};
    PcmFrame_init_silence(&silence);

    uint16_t max_ma_speaker_peak = 0U;
    for (uint32_t f = 0U; f < 10U; ++f) {
        now.us += 20000ULL;
        fill_sine_frame(&mic_tone, f);
        IntercomCore_tick_frame(&zolder, (IntercomTickParams){
            .mic_pcm = PcmFrame_loan(&mic_tone),
            .now     = now
        }, &spk_out);

        /* Also verify Zus CANNOT decrypt a copy of Zolder->Ma's encrypted packet! */
        if (f == 2U && zolder.tx_outbox.count > 0U) {
            const TxEnvelope_Owned *peek = &zolder.tx_outbox.items[zolder.tx_outbox.tail];
            const uint32_t zus_drops_before = zus.rx_dropped_packets;
            IntercomCore_on_rx_datagram(&zus, (IntercomRxDatagramParams){
                .raw_datagram = WireDatagram_loan(&peek->datagram),
                .now          = now
            });
            TEST_CHECK(zus.rx_dropped_packets == (zus_drops_before + 1U));
        }

        deliver_encrypted_outbox(&zolder, zolder_slot_ma, &ma, now, NULL);

        IntercomCore_tick_frame(&ma, (IntercomTickParams){
            .mic_pcm = PcmFrame_loan(&silence),
            .now     = now
        }, &spk_out);
        const uint16_t pk = frame_peak_abs(&spk_out);
        if (pk > max_ma_speaker_peak) {
            max_ma_speaker_peak = pk;
        }
    }

    /* Ma's volume overridden to 100% and encrypted Opus speech decoded cleanly! */
    TEST_CHECK(IntercomCore_effective_volume(&ma).pct == 100U);
    TEST_CHECK(max_ma_speaker_peak > 1000U);

    /* Release PTT on Zolder -> triggers encrypted Challenge -> Confirm -> 30s Far-Field Listen! */
    IntercomCore_set_ptt_command(&zolder, (PttCommandParams){
        .button    = PTT_RELEASED,
        .call_kind = CALL_KIND_CARE_LISTEN
    });
    deliver_encrypted_outbox(&zolder, zolder_slot_ma, &ma, now, NULL);   /* TALK_END -> Ma */
    deliver_encrypted_outbox(&ma, ma_slot_zolder, &zolder, now, NULL);   /* CHALLENGE -> Zolder */
    deliver_encrypted_outbox(&zolder, zolder_slot_ma, &ma, now, NULL);   /* CONFIRM -> Ma */

    TEST_CHECK(DuplexGate_state(&ma.duplex_gate) == DUPLEX_STATE_AUTO_REPLY_TX);
    TEST_CHECK(ma.authorized_listener.id == ma_slot_zolder.id);

    /* Run 20 ticks (past 120 ms pre-chime) and verify Ma's return audio goes ONLY to Zolder! */
    size_t return_pkts_to_zolder = 0U;
    size_t return_pkts_to_zus    = 0U;
    for (uint32_t f = 0U; f < 20U; ++f) {
        now.us += 20000ULL;
        fill_sine_frame(&mic_tone, 100U + f);
        IntercomCore_tick_frame(&ma, (IntercomTickParams){
            .mic_pcm = PcmFrame_loan(&mic_tone),
            .now     = now
        }, &spk_out);

        TxEnvelope_Owned env = {0};
        for (size_t guard = 0U; guard < (size_t)UHURA_TX_OUTBOX_CAPACITY; ++guard) {
            if (IntercomCore_pop_tx_move(&ma, &env) != CORE_OK) {
                break;
            }
            if (TargetPeerMask_contains(env.recipients, ma_slot_zus)) {
                return_pkts_to_zus += 1U;
            }
            if (TargetPeerMask_contains(env.recipients, ma_slot_zolder)) {
                return_pkts_to_zolder += 1U;
                IntercomCore_on_rx_datagram(&zolder, (IntercomRxDatagramParams){
                    .raw_datagram  = WireDatagram_loan(&env.datagram),
                    .now           = now,
                    .hinted_sender = zolder_slot_ma
                });
            }
        }

        IntercomCore_tick_frame(&zolder, (IntercomTickParams){
            .mic_pcm = PcmFrame_loan(&silence),
            .now     = now
        }, &spk_out);
    }
    TEST_CHECK(return_pkts_to_zus == 0U);
    TEST_CHECK(return_pkts_to_zolder >= 5U);

    /* 3. Simulate Zolder cold-rebooting after power outage (new BootSessionSalt, counter resets to 1!) */
    NodeKeypair_Owned zolder_reboot_kp = CryptoIdentity_keypair_from_seed(make_seed(10U));
    const BootSessionSalt zolder_salt2 = { .val = 0x9999AAAAU };
    IntercomCore_Owned zolder_rebooted = {0};
    TEST_CHECK(IntercomCore_init(&zolder_rebooted, cfg) == CORE_OK);
    TEST_CHECK(IntercomCore_enable_crypto(&zolder_rebooted, &zolder_reboot_kp, zolder_salt2) == CORE_OK);

    StationId zr_slot_ma = {0};
    TEST_CHECK(IntercomCore_upsert_discovered_peer(&zolder_rebooted, (DiscoveredPeerParams){
        .peer_node_id   = ma_id,
        .peer_pubkey    = ma_pub,
        .peer_boot_salt = ma_salt,
        .station_name   = "Ma - Woonkamer",
        .now            = now
    }, &zr_slot_ma) == CORE_OK);

    /* Ma receives Zolder's new LAN_BEACON with zolder_salt2 -> resets Zolder's ReplayWindow! */
    StationId updated_slot = {0};
    TEST_CHECK(IntercomCore_upsert_discovered_peer(&ma, (DiscoveredPeerParams){
        .peer_node_id   = zolder_id,
        .peer_pubkey    = zolder_pub,
        .peer_boot_salt = zolder_salt2,
        .station_name   = "Edwin - Zolder",
        .now            = now
    }, &updated_slot) == CORE_OK);
    TEST_CHECK(updated_slot.id == ma_slot_zolder.id); /* Preserves same button slot! */

    const uint32_t drops_before_reboot_ptt = ma.rx_dropped_packets;
    IntercomCore_set_targets(&zolder_rebooted, TargetPeerMask_from_station(zr_slot_ma));
    IntercomCore_set_ptt(&zolder_rebooted, PTT_PRESSED);
    deliver_encrypted_outbox(&zolder_rebooted, zr_slot_ma, &ma, now, NULL);
    TEST_CHECK(ma.rx_dropped_packets == drops_before_reboot_ptt); /* Counter=1 accepted cleanly! */

    IntercomCore_wipe(&zolder_rebooted);
    IntercomCore_wipe(&zolder);
    IntercomCore_wipe(&ma);
    IntercomCore_wipe(&zus);
    return 0;
}

int main(void) {
    if (test_packet_sizes_loss_and_replay() != 0) {
        return 1;
    }
    if (test_dynamic_nodes_care_listen_and_dos() != 0) {
        return 1;
    }
    return 0;
}
