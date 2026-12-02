#include "core/crypto_identity.h"
#include "core/intercom_core.h"
#include "core/switchboard_client.h"
#include "core/switchboard_engine.h"

#include <stdio.h>
#include <string.h>

#define TEST_CHECK(cond)                                                            \
    do {                                                                            \
        if (!(cond)) {                                                              \
            (void)fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            return 1;                                                               \
        }                                                                           \
    } while (0)

typedef struct {
    IntercomCore_Owned      core;
    SwitchboardClient_Owned sb;
    SbUdpEndpoint           wan_ep;
} SimStation_Owned;

static EntropySeed32 make_seed(uint8_t tag) {
    EntropySeed32 s;
    for (size_t i = 0U; i < sizeof(s.bytes); ++i) {
        s.bytes[i] = (uint8_t)((tag * 37U) + (uint8_t)(i * 23U) + 0x71U);
    }
    return s;
}

static RandomNonce24 make_nonce(uint32_t *seq) {
    RandomNonce24 n;
    const uint32_t v = (*seq)++;
    for (size_t i = 0U; i < sizeof(n.bytes); ++i) {
        n.bytes[i] = (uint8_t)((v * 19U) + (uint32_t)(i * 13U) + 0x4BU);
    }
    return n;
}

static SbClientNoncePair make_nonce_pair(uint32_t *seq) {
    return (SbClientNoncePair){
        .card_nonce  = make_nonce(seq),
        .outer_nonce = make_nonce(seq)
    };
}

static void fill_test_tone(PcmFrame_Owned *f, uint32_t idx) {
    static const int16_t LUT[16] = {
           0,  3100,  5800,  7600,  8200,  7600,  5800,  3100,
           0, -3100, -5800, -7600, -8200, -7600, -5800, -3100
    };
    PcmFrame_init_silence(f);
    for (size_t i = 0U; i < (size_t)UHURA_SAMPLES_PER_FRAME; ++i) {
        f->samples[i] = LUT[(idx * 7U + (uint32_t)i) & 0x0FU];
    }
}

static uint16_t peak_abs(const PcmFrame_Owned *f) {
    uint16_t pk = 0U;
    for (size_t i = 0U; i < (size_t)UHURA_SAMPLES_PER_FRAME; ++i) {
        const int32_t v = f->samples[i];
        const uint16_t a = (v < 0) ? (uint16_t)(-v) : (uint16_t)v;
        if (a > pk) {
            pk = a;
        }
    }
    return pk;
}

/* Delivers control outbox of st against uhura1 (dead!) and uhura2 (live SwitchboardEngine) */
static void pump_station_ctrl_to_vps(
    SimStation_Owned *st,
    SbUdpEndpoint vps1_dead_ep,
    SbUdpEndpoint vps2_live_ep,
    SwitchboardEngine_Owned *vps2_eng,
    MonotonicTimeUs now,
    uint32_t *nseq
) {
    for (size_t round = 0U; round < 4U; ++round) {
        SbClientTxDatagram_Owned tx = {0};
        bool sent_any = false;
        for (size_t g = 0U; g < (size_t)UHURA_SB_CLIENT_OUTBOX_CAP; ++g) {
            if (SwitchboardClient_pop_ctrl_tx_move(&st->sb, &tx) != SB_CLI_OK) {
                break;
            }
            sent_any = true;
            if ((tx.destination.ip.addr_be == vps1_dead_ep.ip.addr_be) &&
                (tx.destination.port.port == vps1_dead_ep.port.port)) {
                /* Simulate VPS 1 in Amsterdam being offline for maintenance! */
                continue;
            }

            if ((tx.destination.ip.addr_be == vps2_live_ep.ip.addr_be) &&
                (tx.destination.port.port == vps2_live_ep.port.port)) {
                SbEngineAction_Owned act = {0};
                SwitchboardEngine_handle_packet(vps2_eng, (SbEnginePacketParams){
                    .sender_wan           = st->wan_ep,
                    .raw_packet           = SbWirePacket_loan(&tx.packet),
                    .reply_nonce          = make_nonce(nseq),
                    .now                  = now,
                    .arrival_socket_index = 0U
                }, &act);

                if (act.kind == SB_ACTION_SEND_REPLY) {
                    const bool consumed = SwitchboardClient_try_consume_control_rx(
                        &st->sb,
                        &st->core,
                        (SbClientRxParams){
                            .source_endpoint = vps2_live_ep,
                            .raw_datagram    = SbWirePacket_loan(&act.packet),
                            .reply_nonces    = make_nonce_pair(nseq),
                            .now             = now
                        }
                    );
                    assert(consumed);
                    (void)consumed;
                }
            }
        }
        if (!sent_any) {
            break;
        }
    }
}

int main(void) {
    uint32_t nseq       = 1U;
    MonotonicTimeUs now = { .us = 1000000ULL };

    /* Setup Amsterdam Dual-VPS: VPS 1 (offline!) + VPS 2 (online!) */
    const SbUdpEndpoint vps1_dead = { .ip = { .addr_be = 0xB90A0A01U }, .port = { .port = 4711U } };
    const SbUdpEndpoint vps2_live = { .ip = { .addr_be = 0xB90A0A02U }, .port = { .port = 4711U } };

    SbServerSecret32 srv_sec = {0};
    for (size_t i = 0U; i < sizeof(srv_sec.bytes); ++i) {
        srv_sec.bytes[i] = (uint8_t)(0x99U + i);
    }

    const ByteSlice_Loaned kring_fam = { .data = (const uint8_t *)"gezin-oetelaar", .len = 14U };

    SwitchboardEngine_Owned vps2;
    SwitchboardEngine_init(&vps2, srv_sec);
    SwitchboardEngine_begin_reload(&vps2);
    TEST_CHECK(SwitchboardEngine_add_kring_by_name(&vps2, (SbAddKringNameParams){
        .label      = "gezin",
        .kring_name = kring_fam
    }) == SB_ENG_OK);
    SwitchboardEngine_commit_reload(&vps2);

    /* Initialize Ma (Home Fiber NAT) and Zus (4G CGNAT) */
    SimStation_Owned ma  = {0};
    SimStation_Owned zus = {0};
    ma.wan_ep  = (SbUdpEndpoint){ .ip = { .addr_be = 0x54180A01U }, .port = { .port = 4711U } };
    zus.wan_ep = (SbUdpEndpoint){ .ip = { .addr_be = 0x64400B22U }, .port = { .port = 54321U } };

    NodeKeypair_Owned ma_kp  = CryptoIdentity_keypair_from_seed(make_seed(11U));
    NodeKeypair_Owned zus_kp = CryptoIdentity_keypair_from_seed(make_seed(22U));
    const NodeId ma_id       = ma_kp.node_id;
    const NodePublicKey ma_p = ma_kp.public_key;
    const NodeId zus_id      = zus_kp.node_id;
    const NodePublicKey zu_p = zus_kp.public_key;
    const BootSessionSalt ma_salt  = { .val = 0x10203040U };
    const BootSessionSalt zus_salt = { .val = 0x50607080U };

    const IntercomConfigParams icfg = {
        .local_station   = { .id = 1U },
        .opus_bitrate    = { .bps = 32000U },
        .fec_mode        = FEC_ENABLED,
        .jitter_prefetch = { .count = 2U },
        .hangover_frames = { .count = 2U },
        .chime_mode      = CHIME_DISABLED
    };
    TEST_CHECK(IntercomCore_init(&ma.core, icfg) == CORE_OK);
    TEST_CHECK(IntercomCore_init(&zus.core, icfg) == CORE_OK);
    TEST_CHECK(IntercomCore_enable_crypto(&ma.core, &ma_kp, ma_salt) == CORE_OK);
    TEST_CHECK(IntercomCore_enable_crypto(&zus.core, &zus_kp, zus_salt) == CORE_OK);

    SwitchboardClient_init(&ma.sb, (SbClientInitParams){
        .local_node_id   = ma_id,
        .local_pubkey    = ma_p,
        .local_boot_salt = ma_salt,
        .local_lan_hint  = { .ip = { .addr_be = 0xC0A80132U }, .port = { .port = 4711U } },
        .station_name    = "Ma - Woonkamer"
    });
    SwitchboardClient_init(&zus.sb, (SbClientInitParams){
        .local_node_id   = zus_id,
        .local_pubkey    = zu_p,
        .local_boot_salt = zus_salt,
        .local_lan_hint  = { .ip = { .addr_be = 0x0A000014U }, .port = { .port = 4711U } },
        .station_name    = "Zus - 4G"
    });

    TEST_CHECK(SwitchboardClient_add_kring(&ma.sb, kring_fam) == SB_CLI_OK);
    TEST_CHECK(SwitchboardClient_add_kring(&zus.sb, kring_fam) == SB_CLI_OK);

    /* 0. Verify uplink starts DISABLED and self-loop endpoints on own port are rejected! */
    TEST_CHECK(SwitchboardClient_uplink_state(&ma.sb, now) == SB_UPLINK_DISABLED);
    TEST_CHECK(SwitchboardClient_add_server(
        &ma.sb,
        (SbUdpEndpoint){ .ip = { .addr_be = 0x7F000001U }, .port = { .port = 4711U } }
    ) == SB_CLI_ERR_SELF_ENDPOINT);
    TEST_CHECK(SwitchboardClient_add_server(
        &ma.sb,
        (SbUdpEndpoint){ .ip = { .addr_be = 0xC0A80132U }, .port = { .port = 4711U } }
    ) == SB_CLI_ERR_SELF_ENDPOINT);
    TEST_CHECK(!SwitchboardClient_has_servers(&ma.sb));

    /* Different port on localhost (e.g. client --port 4712 -> switchboard 127.0.0.1:4711) MUST succeed */
    {
        SwitchboardClient_Owned local_cli = {0};
        SwitchboardClient_init(&local_cli, (SbClientInitParams){
            .local_node_id   = ma_id,
            .local_pubkey    = ma_p,
            .local_boot_salt = ma_salt,
            .local_lan_hint  = { .ip = { .addr_be = 0x7F000001U }, .port = { .port = 4712U } },
            .station_name    = "ServerChat"
        });
        TEST_CHECK(SwitchboardClient_add_server(
            &local_cli,
            (SbUdpEndpoint){ .ip = { .addr_be = 0x7F000001U }, .port = { .port = 4711U } }
        ) == SB_CLI_OK);
        SwitchboardClient_wipe(&local_cli);
    }

    /* Both stations configure dead VPS 1 first, live VPS 2 second! */
    TEST_CHECK(SwitchboardClient_add_server(&ma.sb, vps1_dead) == SB_CLI_OK);
    TEST_CHECK(SwitchboardClient_add_server(&ma.sb, vps2_live) == SB_CLI_OK);
    TEST_CHECK(SwitchboardClient_add_server(&zus.sb, vps1_dead) == SB_CLI_OK);
    TEST_CHECK(SwitchboardClient_add_server(&zus.sb, vps2_live) == SB_CLI_OK);
    TEST_CHECK(SwitchboardClient_uplink_state(&ma.sb, now) == SB_UPLINK_CONNECTING);

    /* 1. t = 1s: Initial tick targets primary VPS 1 (which drops packets) */
    SwitchboardClient_tick(&ma.sb, (SbClientTickParams){ .nonces = make_nonce_pair(&nseq), .now = now });
    SwitchboardClient_tick(&zus.sb, (SbClientTickParams){ .nonces = make_nonce_pair(&nseq), .now = now });
    pump_station_ctrl_to_vps(&ma, vps1_dead, vps2_live, &vps2, now, &nseq);
    pump_station_ctrl_to_vps(&zus, vps1_dead, vps2_live, &vps2, now, &nseq);
    TEST_CHECK(SwitchboardClient_uplink_state(&ma.sb, now) == SB_UPLINK_CONNECTING);
    TEST_CHECK(SwitchboardClient_uplink_state(&zus.sb, now) == SB_UPLINK_CONNECTING);
    TEST_CHECK(ma.sb.active_server_idx == 0U);

    /* 2. t = 5.5s (> 4s retry with never-replied VPS 1): AUTOMATIC FAILOVER TO VPS 2! */
    now.us += 4500000ULL;
    SwitchboardClient_tick(&ma.sb, (SbClientTickParams){ .nonces = make_nonce_pair(&nseq), .now = now });
    SwitchboardClient_tick(&zus.sb, (SbClientTickParams){ .nonces = make_nonce_pair(&nseq), .now = now });
    TEST_CHECK(ma.sb.active_server_idx == 1U);
    TEST_CHECK(zus.sb.active_server_idx == 1U);

    pump_station_ctrl_to_vps(&ma, vps1_dead, vps2_live, &vps2, now, &nseq);
    pump_station_ctrl_to_vps(&zus, vps1_dead, vps2_live, &vps2, now, &nseq);
    TEST_CHECK(SwitchboardClient_uplink_state(&ma.sb, now) == SB_UPLINK_ONLINE);
    TEST_CHECK(SwitchboardClient_uplink_state(&zus.sb, now) == SB_UPLINK_ONLINE);

    /* Trigger Ma's refresh so Ma also fetches Zus's card from VPS 2 */
    ma.sb.immediate_register_needed = true;
    SwitchboardClient_tick(&ma.sb, (SbClientTickParams){ .nonces = make_nonce_pair(&nseq), .now = now });
    pump_station_ctrl_to_vps(&ma, vps1_dead, vps2_live, &vps2, now, &nseq);

    StationId zus_slot_for_ma = {0};
    StationId ma_slot_for_zus = {0};
    TEST_CHECK(IntercomCore_find_peer_by_node_id(&zus.core, ma_id, &zus_slot_for_ma) == CORE_OK);
    TEST_CHECK(IntercomCore_find_peer_by_node_id(&ma.core, zus_id, &ma_slot_for_zus) == CORE_OK);
    TEST_CHECK(IntercomCore_is_peer_online(&zus.core, zus_slot_for_ma, now));
    TEST_CHECK(IntercomCore_is_peer_online(&ma.core, ma_slot_for_zus, now));

    /* 3. Tier 3 — Blind Relay over VPS 2 when CGNAT blocks Direct WAN! */
    TEST_CHECK(SwitchboardClient_active_path(&zus.sb, zus_slot_for_ma, now) == SB_PATH_RELAY_WAN);

    IntercomCore_set_targets(&zus.core, TargetPeerMask_from_station(zus_slot_for_ma));
    IntercomCore_set_ptt(&zus.core, PTT_PRESSED);

    PcmFrame_Owned mic_pcm = {0};
    PcmFrame_Owned silence = {0};
    PcmFrame_Owned spk_out = {0};
    PcmFrame_init_silence(&silence);

    uint16_t max_relayed_peak = 0U;
    size_t relayed_voice_pkts = 0U;
    size_t punched_hb_pkts    = 0U;

    for (uint32_t f = 0U; f < 8U; ++f) {
        now.us += 20000ULL;
        fill_test_tone(&mic_pcm, f);
        IntercomCore_tick_frame(&zus.core, (IntercomTickParams){
            .mic_pcm = PcmFrame_loan(&mic_pcm),
            .now     = now
        }, &spk_out);

        TxEnvelope_Owned env = {0};
        for (size_t g = 0U; g < (size_t)UHURA_TX_OUTBOX_CAPACITY; ++g) {
            if (IntercomCore_pop_tx_move(&zus.core, &env) != CORE_OK) {
                break;
            }
            SbClientRoutedPacket_Owned routed = {0};
            TEST_CHECK(SwitchboardClient_route_v2_tx(&zus.sb, (SbClientRouteTxParams){
                .recipient_slot = zus_slot_for_ma,
                .packet_kind    = env.kind,
                .v2_datagram    = WireDatagram_loan(&env.datagram),
                .now            = now
            }, &routed) == SB_CLI_OK);

            if (env.kind == PACKET_KIND_HEARTBEAT) {
                /* HEARTBEAT probes Direct WAN hole-punch (which CGNAT drops for now!) */
                TEST_CHECK(routed.chosen_path == SB_PATH_DIRECT_WAN);
                TEST_CHECK(routed.destination.ip.addr_be == ma.wan_ep.ip.addr_be);
                punched_hb_pkts += 1U;
                continue; /* Simulate CGNAT dropping direct packet! */
            }

            /* Speech & TALK_START go reliably over Amsterdam Relay! */
            TEST_CHECK(routed.chosen_path == SB_PATH_RELAY_WAN);
            TEST_CHECK(routed.destination.ip.addr_be == vps2_live.ip.addr_be);
            relayed_voice_pkts += 1U;

            SbEngineAction_Owned sact = {0};
            SwitchboardEngine_handle_packet(&vps2, (SbEnginePacketParams){
                .sender_wan           = zus.wan_ep,
                .raw_packet           = SbWirePacket_loan(&routed.wire_packet),
                .reply_nonce          = make_nonce(&nseq),
                .now                  = now,
                .arrival_socket_index = 0U
            }, &sact);
            TEST_CHECK(sact.kind == SB_ACTION_FORWARD_DATAGRAM);
            TEST_CHECK(sact.target_wan.ip.addr_be == ma.wan_ep.ip.addr_be);

            /* Delivered to Ma from vps2_live endpoint */
            IntercomCore_on_rx_datagram(&ma.core, (IntercomRxDatagramParams){
                .raw_datagram = SbWirePacket_loan(&sact.packet),
                .now          = now
            });
            if (StationId_is_valid(ma.core.last_rx_verified_sender)) {
                SwitchboardClient_note_verified_v2_rx(&ma.sb, (SbClientVerifiedRxParams){
                    .slot            = ma.core.last_rx_verified_sender,
                    .source_endpoint = vps2_live,
                    .now             = now
                });
            }
        }

        IntercomCore_tick_frame(&ma.core, (IntercomTickParams){
            .mic_pcm = PcmFrame_loan(&silence),
            .now     = now
        }, &spk_out);
        const uint16_t pk = peak_abs(&spk_out);
        if (pk > max_relayed_peak) {
            max_relayed_peak = pk;
        }
    }

    TEST_CHECK(punched_hb_pkts >= 1U);
    TEST_CHECK(relayed_voice_pkts >= 8U);
    TEST_CHECK(max_relayed_peak > 1000U); /* Relayed Opus speech decoded loud & clear! */
    /* Relayed traffic from vps2 MUST NOT falsely mark Direct WAN on Ma! */
    TEST_CHECK(SwitchboardClient_active_path(&ma.sb, ma_slot_for_zus, now) == SB_PATH_RELAY_WAN);

    /* 4. Tier 2 — Simultaneous Hole-Punch Succeeds!
     *    Ma's direct HEARTBEAT reaches Zus from ma.wan_ep -> Zus promotes Ma to SB_PATH_DIRECT_WAN! */
    now.us += 5100000ULL;
    IntercomCore_tick_frame(&ma.core, (IntercomTickParams){
        .mic_pcm = PcmFrame_loan(&silence),
        .now     = now
    }, &spk_out);

    TxEnvelope_Owned ma_env = {0};
    bool delivered_direct_hb = false;
    for (size_t g = 0U; g < (size_t)UHURA_TX_OUTBOX_CAPACITY; ++g) {
        if (IntercomCore_pop_tx_move(&ma.core, &ma_env) != CORE_OK) {
            break;
        }
        if (ma_env.kind == PACKET_KIND_HEARTBEAT) {
            SbClientRoutedPacket_Owned r = {0};
            TEST_CHECK(SwitchboardClient_route_v2_tx(&ma.sb, (SbClientRouteTxParams){
                .recipient_slot = ma_slot_for_zus,
                .packet_kind    = ma_env.kind,
                .v2_datagram    = WireDatagram_loan(&ma_env.datagram),
                .now            = now
            }, &r) == SB_CLI_OK);
            TEST_CHECK(r.chosen_path == SB_PATH_DIRECT_WAN);

            /* Arrives at Zus directly from ma.wan_ep (NAT hole is open!) */
            IntercomCore_on_rx_datagram(&zus.core, (IntercomRxDatagramParams){
                .raw_datagram = SbWirePacket_loan(&r.wire_packet),
                .now          = now
            });
            TEST_CHECK(zus.core.last_rx_verified_sender.id == zus_slot_for_ma.id);
            SwitchboardClient_note_verified_v2_rx(&zus.sb, (SbClientVerifiedRxParams){
                .slot            = zus.core.last_rx_verified_sender,
                .source_endpoint = ma.wan_ep,
                .now             = now
            });
            delivered_direct_hb = true;
        }
    }
    TEST_CHECK(delivered_direct_hb);
    TEST_CHECK(SwitchboardClient_active_path(&zus.sb, zus_slot_for_ma, now) == SB_PATH_DIRECT_WAN);

    /* 5. Tier 1 — Direct LAN Override: Zus enters Ma's home Wi-Fi -> LAN beats WAN! */
    const SbUdpEndpoint ma_lan = { .ip = { .addr_be = 0xC0A80132U }, .port = { .port = 4711U } };
    SwitchboardClient_note_lan_peer(&zus.sb, (SbClientLanNoteParams){
        .slot         = zus_slot_for_ma,
        .peer_node_id = ma_id,
        .lan_endpoint = ma_lan,
        .now          = now
    });
    TEST_CHECK(SwitchboardClient_active_path(&zus.sb, zus_slot_for_ma, now) == SB_PATH_DIRECT_LAN);

    /* 6. If Switchboard stops replying beyond expiry window, uplink reverts to CONNECTING */
    now.us += (uint64_t)UHURA_SB_PEER_EXPIRY_US + 1000000ULL;
    TEST_CHECK(SwitchboardClient_uplink_state(&ma.sb, now) == SB_UPLINK_CONNECTING);

    SwitchboardClient_wipe(&ma.sb);
    SwitchboardClient_wipe(&zus.sb);
    IntercomCore_wipe(&ma.core);
    IntercomCore_wipe(&zus.core);
    SwitchboardEngine_wipe(&vps2);
    return 0;
}
