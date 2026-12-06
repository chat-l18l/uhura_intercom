#include "platform/esp32/bringup_esp32.h"

#include "core/pcm_meter.h"
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "esp_timer.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* =========================================================================
 * Step B4b — Live Encrypted Intercom on the Louder-ESP32
 * (docs/DESIGN_ESP32_BRINGUP.md "Stap B4 — Uitgewerkt ontwerp", B4b)
 *
 * One iteration = one 20 ms microphone block from the I2S capture ring, so
 * the protocol tick runs on the SAME clock as the speaker (no drift between
 * a timer and the codec). Per iteration, all bounded:
 *   1. link: (re)join multicast after (re)connect
 *   2. discovery RX (<= 8): DiscoveryEngine -> peer endpoint + unicast echo
 *   3. audio RX (<= 32): IntercomCore_on_rx_datagram (endpoint -> slot hint)
 *   4. SW4 = push-to-talk (All-Call by default, [1]..[9] select targets)
 *   5. IntercomCore_tick_frame(mic) -> speaker frame -> playback ring
 *   6. TX outbox -> unicast to every recipient's endpoint (Invariant #4)
 *   7. every 5 s: LAN_BEACON per kring to broadcast + multicast
 * B4c Care-Listen (docs/DESIGN_CARE_LISTEN.md): the core opens the 30.0 s window
 * only for a caller on THIS box's allow-list (Invariant #5). This adapter makes
 * it visible ("MIC AAN" lines + countdown), measures far-field sensitivity, and
 * lets the resident abort: SW4 during the window ends it AND answers ONLY the
 * caller (never All-Call, so the rest of the kring never hears her).
 * Speaker loudness: IntercomCore scales PCM digitally (user volume and Care
 * emergency override, same as Linux/Windows); the TAS5805M stays fixed at the
 * supply ceiling, so USB-C power can never exceed -24 dB.
 * ========================================================================= */

enum {
    IC_AUDIO_PORT          = 4711U,
    IC_DEFAULT_VOLUME_PCT  = 80U,
    IC_VOLUME_STEP_PCT     = 10U,
    IC_DISCOVERY_RX_MAX    = 8U,
    IC_AUDIO_RX_MAX        = 32U,
    IC_CAPTURE_POLL_MS     = 5U,
    IC_CAPTURE_MAX_POLLS   = 20U,   /* 100 ms without a mic block = stall */
    IC_PREFILL_FRAMES      = 2U,    /* 40 ms speaker cushion, same as Linux */
    IC_PLAYBACK_MAX_QUEUED = 6U     /* Producer-side cap: never > 120 ms latency */
};

static_assert((uint32_t)IC_PLAYBACK_MAX_QUEUED < (uint32_t)UHURA_SPSC_RING_CAPACITY,
              "Playback cap must fit the ring");

/* ---- helpers ------------------------------------------------------------ */

NODISCARD static MonotonicTimeUs now_us(void) {
    const int64_t t = esp_timer_get_time();
    return (MonotonicTimeUs){ .us = (t > 0) ? (uint64_t)t : 0ULL };
}

NODISCARD static RandomNonce24 fresh_nonce(void) {
    RandomNonce24 n;
    esp_fill_random(n.bytes, sizeof(n.bytes)); /* RF is on: true random */
    return n;
}

NODISCARD static DiscoveryLocalInfo local_info(BringupTaskContext_Owned *ctx) {
    const IdentityNvs_Owned *id = &ctx->rt->identity;
    return (DiscoveryLocalInfo){
        .keyring          = &ctx->rt->intercom.keyring,
        .local_node_id    = id->keypair.node_id,
        .local_pubkey     = id->keypair.public_key,
        .local_boot_salt  = ctx->rt->intercom.boot_salt,
        .local_audio_port = { .port = (uint16_t)IC_AUDIO_PORT },
        .station_name     = id->config.name.text
    };
}

NODISCARD static bool capture_next(BringupTaskContext_Owned *ctx, PcmFrame_Owned *out) {
    for (uint32_t poll = 0U; poll < IC_CAPTURE_MAX_POLLS; ++poll) {
        if (SpscPcmRing_pop_move(&ctx->sram_audio->capture_ring, out) == RING_OK) {
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(IC_CAPTURE_POLL_MS));
    }
    return false;
}

static void drain_capture(BringupTaskContext_Owned *ctx) {
    PcmFrame_Owned junk = {0};
    for (uint32_t i = 0U; i < (uint32_t)UHURA_SPSC_RING_CAPACITY + 2U; ++i) {
        if (SpscPcmRing_pop_move(&ctx->sram_audio->capture_ring, &junk) != RING_OK) {
            break;
        }
    }
}

NODISCARD static const char *duplex_name(DuplexState st) {
    switch (st) {
        case DUPLEX_STATE_LISTENING:     return "luisteren";
        case DUPLEX_STATE_TRANSMITTING:  return "spreken";
        case DUPLEX_STATE_HANGOVER:      return "nagalm";
        case DUPLEX_STATE_AUTO_REPLY_TX: return "LUISTERVENSTER";
        default:                         return "?";
    }
}

/* AGC factor in hundredths (256 = 1.00x) */
NODISCARD static uint32_t q8_to_centi(uint16_t q8) {
    return ((uint32_t)q8 * 100U) / 256U;
}

static void reset_care_window(B4Intercom_Owned *ic) {
    ic->window_mic_peak_db    = -(int16_t)PCM_METER_FLOOR_DB;
    ic->window_mic_rms_min_db = 0;
    ic->window_mic_rms_max_db = -(int16_t)PCM_METER_FLOOR_DB;
    ic->window_agc_max_q8     = 0U;
}

/* Prints Care-Listen open/close transitions (the serial "MIC AAN" indicator) */
static void track_care_state(BringupTaskContext_Owned *ctx, IntercomCore_Owned *core) {
    B4Intercom_Owned *ic = &ctx->rt->intercom;
    const DuplexState st = DuplexGate_state(&core->duplex_gate);
    if (st == ic->last_duplex) {
        return;
    }
    const int64_t t = esp_timer_get_time();
    if (st == DUPLEX_STATE_AUTO_REPLY_TX) {
        ic->care_opened_us = t;
        ic->care_listener  = core->authorized_listener;
        const PeerInfo *pi = StationId_is_valid(ic->care_listener) ? &core->peers[ic->care_listener.id - 1U] : NULL;
        printf("\n[B4 CARE] *** MIC AAN *** welzijnsoproep van #%u \"%s\" (%s): 30,0 s luistervenster OPEN,\n"
               "          speaker uit, far-field AGC tot +24 dB, audio ALLEEN naar deze beller. SW4/[x] = afbreken.\n",
               (unsigned)ic->care_listener.id, (pi != NULL) ? pi->name : "?",
               (pi != NULL) ? CryptoIdentity_format_node_code(pi->node_id).chars : "?");
    } else if (ic->last_duplex == DUPLEX_STATE_AUTO_REPLY_TX) {
        const int64_t open_ms = (t - ic->care_opened_us) / 1000;
        printf("[B4 CARE] *** MIC UIT *** luistervenster DICHT na %" PRId64 ".%02" PRId64 " s -> %s\n",
               open_ms / 1000, (open_ms % 1000) / 10, duplex_name(st));
        ic->care_listener = (StationId){ .id = 0U };
    }
    ic->last_duplex = st;
}

static void push_speaker(BringupTaskContext_Owned *ctx, PcmFrame_Owned *frame) {
    SpscPcmRing_Owned *ring = &ctx->sram_audio->playback_ring;
    if (SpscPcmRing_available_slots(ring).count >= IC_PLAYBACK_MAX_QUEUED ||
        SpscPcmRing_push_move(ring, frame) != RING_OK) {
        ++ctx->rt->intercom.playback_full; /* Bounded latency: drop rather than queue */
    }
}

static void print_endpoint(SbUdpEndpoint ep) {
    printf("%u.%u.%u.%u:%u",
           (unsigned)((ep.ip.addr_be >> 24U) & 0xFFU), (unsigned)((ep.ip.addr_be >> 16U) & 0xFFU),
           (unsigned)((ep.ip.addr_be >> 8U) & 0xFFU), (unsigned)(ep.ip.addr_be & 0xFFU),
           (unsigned)ep.port.port);
}

static void print_targets(bool all_call, TargetPeerMask m) {
    if (all_call) {
        printf("ALLEN (All-Call)");
        return;
    }
    if (m.bits == 0U) {
        printf("niemand");
        return;
    }
    for (uint8_t id = 1U; id <= (uint8_t)UHURA_MAX_PEERS; ++id) {
        if (TargetPeerMask_contains(m, (StationId){ .id = id })) {
            printf("#%u ", (unsigned)id);
        }
    }
}

/* ---- per-iteration steps ----------------------------------------------- */

static void handle_discovery(BringupTaskContext_Owned *ctx, IntercomCore_Owned *core, MonotonicTimeUs now) {
    B4Intercom_Owned *ic = &ctx->rt->intercom;
    for (uint32_t i = 0U; i < IC_DISCOVERY_RX_MAX; ++i) {
        NetRxBuffer_Owned buf;
        SbUdpEndpoint src = {0};
        if (NetUdp_recv_discovery(&ic->net, &buf, &src) != NET_UDP_OK) {
            break;
        }
        DiscoveryRxResult res;
        const DiscoveryRxStatus st = DiscoveryEngine_on_datagram(core, local_info(ctx), (DiscoveryRxParams){
            .datagram    = { .data = buf.bytes, .len = buf.len },
            .sender      = src,
            .reply_nonce = fresh_nonce(),
            .now         = now
        }, &res);
        if (st != DISCOVERY_RX_PEER_UPDATED) {
            continue;
        }
        NetUdp_set_peer(&ic->net, res.slot, res.audio_endpoint);
        if (res.send_reply) {
            NetUdp_send_discovery_to(&ic->net, src, LanBeaconPacket_loan(&res.reply));
        }
        const uint16_t bit = (uint16_t)(1U << (res.slot.id - 1U));
        if ((ic->known_peers & bit) == 0U) {
            ic->known_peers = (uint16_t)(ic->known_peers | bit);
            printf("[B4 POST] #%u \"%s\" code %s via ", (unsigned)res.slot.id, res.station_name,
                   CryptoIdentity_format_node_code(res.peer_node_id).chars);
            print_endpoint(res.audio_endpoint);
            printf(" -> GEVONDEN\n");
        }
    }
}

static void handle_audio_rx(BringupTaskContext_Owned *ctx, IntercomCore_Owned *core, MonotonicTimeUs now) {
    B4Intercom_Owned *ic = &ctx->rt->intercom;
    for (uint32_t i = 0U; i < IC_AUDIO_RX_MAX; ++i) {
        NetRxBuffer_Owned buf;
        SbUdpEndpoint src = {0};
        if (NetUdp_recv_audio(&ic->net, &buf, &src) != NET_UDP_OK) {
            break;
        }
        IntercomCore_on_rx_datagram(core, (IntercomRxDatagramParams){
            .raw_datagram  = { .data = buf.bytes, .len = buf.len },
            .now           = now,
            .hinted_sender = NetUdp_station_for(&ic->net, src)
        });
    }
}

static void drain_tx(BringupTaskContext_Owned *ctx, IntercomCore_Owned *core) {
    TxEnvelope_Owned env = {0};
    for (uint32_t g = 0U; g < (uint32_t)UHURA_TX_OUTBOX_CAPACITY; ++g) {
        if (IntercomCore_pop_tx_move(core, &env) != CORE_OK) {
            break;
        }
        NetUdp_send_audio(&ctx->rt->intercom.net, env.recipients, WireDatagram_loan(&env.datagram));
    }
}

static void send_beacons(BringupTaskContext_Owned *ctx) {
    B4Intercom_Owned *ic = &ctx->rt->intercom;
    for (uint8_t k = 0U; k < ic->keyring.count; ++k) {
        LanBeaconPacket_Owned pkt;
        if (DiscoveryEngine_build_beacon(local_info(ctx), (DiscoveryBeaconParams){
                .kring_index = k, .nonce = fresh_nonce() }, &pkt) == BEACON_OK) {
            NetUdp_send_beacon(&ic->net, LanBeaconPacket_loan(&pkt));
        }
    }
}

/* ---- public ------------------------------------------------------------- */

/* ---- B5c: talk arbiter (SW4 + panel) and panel LEDs ------------------- */

static void print_talk_source(TalkButtonId b) {
    if (b.source == TALK_BUTTON_SW4) {
        printf("SW4");
    } else {
        printf("knop %u", (unsigned)(b.panel_button.index + 1U));
    }
}

/* Person channel -> station via the LOCAL binding (Besluit 4); id 0 = none */
NODISCARD static StationId resolve_channel(BringupTaskContext_Owned *ctx, IntercomCore_Owned *core, uint8_t ch) {
    NodeId node = {0};
    if (!NodeConfig_channel_node(&ctx->rt->identity.config, (PersonChannel){ .index = ch }, &node)) {
        return (StationId){ .id = 0U };
    }
    StationId st = { .id = 0U };
    if (IntercomCore_find_peer_by_node_id(core, node, &st) != CORE_OK) {
        return (StationId){ .id = 0U }; /* Bound, but not discovered since boot */
    }
    return st;
}

/* ---- Messages phase 1 (docs/DESIGN_MESSAGES.md) ---------------------- */

NODISCARD static const char *peer_name(const IntercomCore_Owned *core, NodeId node) {
    StationId st = { .id = 0U };
    if ((IntercomCore_find_peer_by_node_id(core, node, &st) == CORE_OK) && StationId_is_valid(st)) {
        return core->peers[st.id - 1U].name;
    }
    return "?";
}

/* Our own talk START/STOP -> inbox (conversation rule), using the NodeIds of the
 * stations we actually talk to. A talk always stops message playback. */
static void note_local_talk(BringupTaskContext_Owned *ctx, IntercomCore_Owned *core,
                            LocalTalkPhase phase, TargetPeerMask requested) {
    B4Intercom_Owned *ic = &ctx->rt->intercom;
    if (!ic->messages_ready) {
        return;
    }
    if (phase == LOCAL_TALK_STARTED) {
        const TargetPeerMask sel = IntercomCore_selected_targets(core);
        ic->talk_everyone   = (requested.bits == TargetPeerMask_all().bits);
        ic->talk_node_count = 0U;
        for (uint8_t id = 1U; id <= (uint8_t)UHURA_MAX_PEERS; ++id) {
            const PeerInfo *pi = &core->peers[id - 1U];
            if (TargetPeerMask_contains(sel, (StationId){ .id = id }) && pi->is_configured) {
                ic->talk_nodes[ic->talk_node_count] = pi->node_id;
                ic->talk_node_count = (uint8_t)(ic->talk_node_count + 1U);
            }
        }
        MessagePlayer_stop(&ctx->psram_messages->player);
    }
    MessageInbox_on_local_talk(&ctx->psram_messages->inbox, (LocalTalkParams){
        .phase    = phase,
        .targets  = { .ids = ic->talk_nodes, .count = ic->talk_node_count },
        .everyone = ic->talk_everyone,
        .now      = now_us()
    });
}

NODISCARD static bool live_audio_busy(const IntercomCore_Owned *core) {
    return (IntercomCore_active_talkers(core).bits != 0U) ||
           (DuplexGate_state(&core->duplex_gate) != DUPLEX_STATE_LISTENING);
}

/* Messages button short press / [m]: oldest unheard, else replay the newest */
static void play_next_message(BringupTaskContext_Owned *ctx, IntercomCore_Owned *core) {
    B4Intercom_Owned *ic = &ctx->rt->intercom;
    EspPsramMessagesArena_Owned *msg = ctx->psram_messages;
    if (!ic->messages_ready) {
        return;
    }
    if (live_audio_busy(core)) {
        printf("[BERICHT] er is live geluid: live gaat voor, later opnieuw proberen\n");
        return;
    }
    MessageHandle h;
    MessageInfo info;
    if (!MessageInbox_next_to_play(&msg->inbox, &h) || !MessageInbox_info(&msg->inbox, h, &info)) {
        DuplexGate_trigger_unreachable_chime(&core->duplex_gate);
        printf("[BERICHT] geen berichten -> bonk\n");
        return;
    }
    MessagePlayer_start(&msg->player, h);
    MessageInbox_mark_heard(&msg->inbox, h);
    ic->playing_node = info.sender;
    const uint64_t age_s = (now_us().us - info.started.us) / 1000000ULL;
    printf("[BERICHT] speelt af: %s (%s), %u.%02u s, %" PRIu64 " s geleden%s%s\n",
           peer_name(core, info.sender), CryptoIdentity_format_node_code(info.sender).chars,
           (unsigned)(info.frames.count / 50U), (unsigned)((info.frames.count % 50U) * 2U), age_s,
           info.all_call ? ", aan iedereen" : "", info.incomplete ? ", onvolledig" : "");
}

static void mark_all_seen(BringupTaskContext_Owned *ctx) {
    if (!ctx->rt->intercom.messages_ready) {
        return;
    }
    MessageInbox_mark_all_seen(&ctx->psram_messages->inbox);
    printf("[BERICHT] alles gezien: geen knipperende lampjes meer\n");
}

static void list_messages(BringupTaskContext_Owned *ctx, IntercomCore_Owned *core) {
    const MessageInbox_Owned *in = &ctx->psram_messages->inbox;
    if (!ctx->rt->intercom.messages_ready) {
        printf("  Berichten niet actief.\n");
        return;
    }
    const uint64_t now = now_us().us;
    printf("\n[l] Berichten (oudste eerst), onbeantwoord: %u persoon/personen, buffer %" PRIu32 "/%u KB\n",
           (unsigned)MessageInbox_unanswered_count(in), MessageInbox_pool_used_bytes(in) / 1024U,
           (unsigned)(UHURA_INBOX_POOL_BYTES / 1024U));
    MessageInfo info;
    uint8_t i = 0U;
    for (; MessageInbox_info_at(in, i, &info); ++i) {
        printf("  %u. %-16s %u.%02u s  %4" PRIu64 " s geleden  %s%s%s%s%s\n", (unsigned)(i + 1U),
               peer_name(core, info.sender), (unsigned)(info.frames.count / 50U),
               (unsigned)((info.frames.count % 50U) * 2U), (now - info.started.us) / 1000000ULL,
               info.opener ? "opent gesprek" : "antwoord",
               info.heard ? ", beluisterd" : ", NIEUW", info.all_call ? ", aan iedereen" : "",
               info.audio_available ? "" : ", audio overschreven", info.incomplete ? ", onvolledig" : "");
    }
    if (i == 0U) {
        printf("  (geen berichten)\n");
    }
    for (uint8_t k = 0U; k < (uint8_t)UHURA_INBOX_MAX_PEERS; ++k) {
        const InboxPeerState *p = &in->peers[k];
        if (p->in_use && p->unanswered) {
            printf("  ONBEANTWOORD: %s (%s) wacht op antwoord\n", peer_name(core, p->node),
                   CryptoIdentity_format_node_code(p->node).chars);
        }
    }
}

/* After the core tick: received talks -> inbox, deadlines, gestures, playback.
 * Playback is mixed into this frame's speaker output; live audio always wins. */
static void messages_iteration(BringupTaskContext_Owned *ctx, IntercomCore_Owned *core,
                               MonotonicTimeUs now, PcmFrame_Owned *spk) {
    B4Intercom_Owned *ic = &ctx->rt->intercom;
    EspPsramMessagesArena_Owned *msg = ctx->psram_messages;
    if (!ic->messages_ready) {
        return;
    }
    RxTalkEvent_Owned ev;
    while (IntercomCore_pop_rx_event(core, &ev)) {
        MessageInbox_on_rx_event(&msg->inbox, &ev, now);
    }
    const uint8_t before = MessageInbox_unanswered_count(&msg->inbox);
    MessageInbox_tick(&msg->inbox, now);
    if (MessageInbox_unanswered_count(&msg->inbox) > before) {
        printf("[BERICHT] onbeantwoord: iemand zocht contact en wacht op antwoord (lampje pulseert) -> [l]\n");
    }
    if (PanelGesture_tick(&ic->msg_gesture, now) == GESTURE_LONG_PRESS) {
        mark_all_seen(ctx);
    }

    if (!MessagePlayer_is_active(&msg->player)) {
        return;
    }
    if (live_audio_busy(core)) {
        MessagePlayer_stop(&msg->player); /* Fades out on this frame */
    }
    PcmFrame_Owned play;
    const PlayerFrameResult r = MessagePlayer_next_frame(&msg->player, &msg->inbox,
                                                         IntercomCore_effective_volume(core), &play);
    if (r == PLAYER_FRAME_IDLE) {
        return;
    }
    for (size_t i = 0U; i < (size_t)UHURA_SAMPLES_PER_FRAME; ++i) {
        const int32_t m = (int32_t)spk->samples[i] + (int32_t)play.samples[i];
        spk->samples[i] = (int16_t)((m > 32767) ? 32767 : ((m < -32768) ? -32768 : m));
    }
    if (r == PLAYER_FRAME_FINISHED) {
        printf("[BERICHT] afspelen klaar (PLC-frames %" PRIu32 ")\n", msg->player.plc_frames);
    }
}

static void apply_talk(BringupTaskContext_Owned *ctx, IntercomCore_Owned *core, TalkButtonId b,
                       TalkAction act, bool was_answering) {
    switch (act.kind) {
        case TALK_ACTION_START: {
            if (act.abort_care_window) {
                const StationId caller = core->authorized_listener;
                IntercomCore_abort_care_listen(core);
                printf("[B4 CARE] ");
                print_talk_source(b);
                printf(": luistervenster afgebroken, antwoord gaat ALLEEN naar #%u\n", (unsigned)caller.id);
            }
            IntercomCore_set_targets(core, act.targets);
            IntercomCore_set_ptt_command(core, (PttCommandParams){ .button = PTT_PRESSED,
                                                                   .call_kind = CALL_KIND_NORMAL_PTT });
            note_local_talk(ctx, core, LOCAL_TALK_STARTED, act.targets);
            printf("[B4 PTT] >>> SPREKEN (");
            print_talk_source(b);
            printf(") -> doel: ");
            print_targets(act.targets.bits == TargetPeerMask_all().bits, IntercomCore_selected_targets(core));
            printf("\n");
            return;
        }
        case TALK_ACTION_STOP:
            IntercomCore_set_ptt_command(core, (PttCommandParams){ .button = PTT_RELEASED,
                                                                   .call_kind = CALL_KIND_NORMAL_PTT });
            note_local_talk(ctx, core, LOCAL_TALK_ENDED, TargetPeerMask_none());
            printf("[B4 PTT] luisteren (");
            print_talk_source(b);
            printf(" los)%s\n", was_answering ? " -> antwoord aan beller klaar, volgende druk weer normaal" : "");
            return;
        case TALK_ACTION_REJECT_UNREACHABLE:
            DuplexGate_trigger_unreachable_chime(&core->duplex_gate);
            printf("[B5 KNOP] ");
            print_talk_source(b);
            printf(": niet bereikbaar (%s) -> bonk, microfoon blijft dicht\n", TalkRejectReason_name(act.reject));
            return;
        case TALK_ACTION_IGNORED_BUSY:
            printf("[B5 KNOP] ");
            print_talk_source(b);
            printf(" genegeerd: er wordt al gesproken (eerste knop wint)\n");
            return;
        case TALK_ACTION_NONE:
        default:
            return;
    }
}

static void talk_release(BringupTaskContext_Owned *ctx, IntercomCore_Owned *core, TalkButtonId b) {
    B4Intercom_Owned *ic = &ctx->rt->intercom;
    const bool was_answering = TalkArbiter_is_answering_caller(&ic->talk);
    apply_talk(ctx, core, b, TalkArbiter_on_release(&ic->talk, b), was_answering);
}

NODISCARD static TalkCareState care_state(const IntercomCore_Owned *core) {
    return (TalkCareState){
        .window_open = (DuplexGate_state(&core->duplex_gate) == DUPLEX_STATE_AUTO_REPLY_TX),
        .caller      = core->authorized_listener
    };
}

static void handle_sw4(BringupTaskContext_Owned *ctx, IntercomCore_Owned *core) {
    B4Intercom_Owned *ic = &ctx->rt->intercom;
    const PttButtonState btn = BoardSafeBoot_read_onboard_ptt(&ctx->rt->safe_boot, ctx->board);
    if (btn == ic->ptt) {
        return;
    }
    ic->ptt = btn;
    const TalkButtonId sw4 = { .source = TALK_BUTTON_SW4 };
    if (btn == PTT_PRESSED) {
        /* All-Call is re-applied per press: the core masks with the peers known NOW */
        const TalkPressParams press = { .button = sw4, .kind = TALK_TO_TARGETS,
                                        .targets = ic->all_call ? TargetPeerMask_all() : ic->sw4_targets };
        apply_talk(ctx, core, sw4, TalkArbiter_on_press(&ic->talk, press, care_state(core)), false);
    } else {
        talk_release(ctx, core, sw4);
    }
}

static void handle_panel(BringupTaskContext_Owned *ctx, IntercomCore_Owned *core, MonotonicTimeUs now) {
    B4Intercom_Owned *ic = &ctx->rt->intercom;
    bool lost = false;
    const PanelButtonEvents ev = BringupB5_sample(ctx, &lost);
    if (lost) {
        const TalkAction act = TalkArbiter_on_panel_lost(&ic->talk);
        PanelGesture_cancel(&ic->msg_gesture);
        if (act.kind == TALK_ACTION_STOP) {
            printf("[B5 PANEEL] paneel kwijt tijdens spreken: microfoon dicht (fail-safe)\n");
            IntercomCore_set_ptt_command(core, (PttCommandParams){ .button = PTT_RELEASED,
                                                                   .call_kind = CALL_KIND_NORMAL_PTT });
            note_local_talk(ctx, core, LOCAL_TALK_ENDED, TargetPeerMask_none());
        }
        return;
    }
    const PanelPinMap *map = ctx->board->panel_map;
    if ((map == NULL) || ((ev.pressed.bits | ev.released.bits) == 0U)) {
        return;
    }
    /* Releases first, so switching buttons within one sample works */
    for (uint8_t i = 0U; i < map->button_count; ++i) {
        if (!PanelButtonMask_contains(ev.released, (PanelButtonIndex){ .index = i })) {
            continue;
        }
        if (map->buttons[i].role == PANEL_BUTTON_ROLE_MESSAGES) {
            if (PanelGesture_on_release(&ic->msg_gesture, now) == GESTURE_SHORT_PRESS) {
                play_next_message(ctx, core);
            }
            continue;
        }
        talk_release(ctx, core, (TalkButtonId){ .source = TALK_BUTTON_PANEL, .panel_button = { .index = i } });
    }
    for (uint8_t i = 0U; i < map->button_count; ++i) {
        if (!PanelButtonMask_contains(ev.pressed, (PanelButtonIndex){ .index = i })) {
            continue;
        }
        const TalkButtonId id = { .source = TALK_BUTTON_PANEL, .panel_button = { .index = i } };
        const PanelButtonDef *def = &map->buttons[i];
        if (def->role == PANEL_BUTTON_ROLE_MESSAGES) {
            PanelGesture_on_press(&ic->msg_gesture, now); /* Not a talk button */
            continue;
        }
        TalkPressParams press = { .button = id, .kind = TALK_TO_TARGETS, .targets = TargetPeerMask_all() };
        if (def->role == PANEL_BUTTON_ROLE_PERSON) {
            const StationId st = resolve_channel(ctx, core, def->person_channel);
            press = (TalkPressParams){
                .button = id, .kind = TALK_TO_PERSON, .person = st,
                .person_online = StationId_is_valid(st) && IntercomCore_is_peer_online(core, st, now)
            };
        }
        apply_talk(ctx, core, id, TalkArbiter_on_press(&ic->talk, press, care_state(core)), false);
    }
}

/* LEDs follow the intercom: green = online, yellow = audible now, blue = network,
 * red = microphone open (TRANSMITTING or AUTO_REPLY_TX). Called after the tick,
 * before the packets of this frame are sent. */
static void update_panel_leds(BringupTaskContext_Owned *ctx, IntercomCore_Owned *core,
                              MonotonicTimeUs now, WifiStatus link) {
    B4Intercom_Owned *ic = &ctx->rt->intercom;
    const TargetPeerMask heard = IntercomCore_audible_talkers(core);
    PanelLedStatus st = { .pulse_level = PanelLeds_pulse_level(now) };
    const bool playing = ic->messages_ready && MessagePlayer_is_active(&ctx->psram_messages->player);
    for (uint8_t ch = 0U; ch < (uint8_t)NODE_PERSON_CHANNELS_MAX; ++ch) {
        NodeId node = {0};
        if (NodeConfig_channel_node(&ctx->rt->identity.config, (PersonChannel){ .index = ch }, &node)) {
            /* By NodeId: also pulses while that person is offline */
            if (ic->messages_ready && MessageInbox_is_unanswered(&ctx->psram_messages->inbox, node)) {
                st.unanswered.bits = (uint16_t)(st.unanswered.bits | (1U << ch));
            }
            if (playing && (ic->playing_node.val == node.val)) {
                st.talking.bits = (uint16_t)(st.talking.bits | (1U << ch)); /* Her message plays */
            }
        }
        const StationId station = resolve_channel(ctx, core, ch);
        if (!StationId_is_valid(station)) {
            continue;
        }
        if (IntercomCore_is_peer_online(core, station, now)) {
            st.online.bits = (uint16_t)(st.online.bits | (1U << ch));
        }
        if (TargetPeerMask_contains(heard, station)) {
            st.talking.bits = (uint16_t)(st.talking.bits | (1U << ch));
        }
    }
    st.network_up = (link.state == WIFI_STATE_CONNECTED) && (ic->net.joined_ip.addr_be != 0U);
    const DuplexState d = DuplexGate_state(&core->duplex_gate);
    BringupB5_show(ctx, st, (d == DUPLEX_STATE_TRANSMITTING) || (d == DUPLEX_STATE_AUTO_REPLY_TX));
}

void BringupB4_intercom_print_menu(void) {
    printf("=== STAP B4b INTERCOM ACTIEF ===============================================\n");
    printf("  SW4 ingedrukt houden = spreken naar het doel (standaard ALLEN)\n");
    printf("  Paneel: persoonknop = alleen die persoon ([b] koppelen), iedereen-knop = ALLEN;\n");
    printf("          elke knop tijdens een luistervenster = alleen de beller antwoorden\n");
    printf("  Berichten: [m] volgende afspelen   [M] alles gezien   [l] lijst  (paneel: berichtenknop)\n");
    printf("  [0] iedereen   [1]-[9] post aan/uit als doel   [p] posten   [+]/[-] volume\n");
    printf("  [x] luistervenster afbreken   [i] info   [F] fabrieksreset   [t] intercom stoppen\n");
    printf("  Tests: [R] Wi-Fi verbreken+herstel meten   [N] NVS-write tijdens audio meten\n");
    printf("============================================================================\n");
}

NODISCARD bool BringupB4_intercom_is_active(const BringupTaskContext_Owned *ctx) {
    assert(ctx != NULL);
    return ctx->rt->intercom.active;
}

NODISCARD bool BringupB4_intercom_start(BringupTaskContext_Owned *ctx) {
    assert(ctx != NULL);
    EspInternalRuntime_Owned *rt = ctx->rt;
    B4Intercom_Owned *ic = &rt->intercom;
    IntercomCore_Owned *core = &ctx->psram_app->primary_core;

    if (ic->active) {
        return true;
    }
    if (!rt->identity.is_initialized || !rt->amp.is_playing) {
        printf("  ! Intercom kan niet starten: identiteit of versterker niet gereed.\n");
        return false;
    }

    const CoreError ierr = IntercomCore_init(core, (IntercomConfigParams){
        .local_station   = { .id = 1U },
        .opus_bitrate    = { .bps = UHURA_DEFAULT_BITRATE_BPS },
        .fec_mode        = FEC_ENABLED,
        .encoder_profile = ENCODER_PROFILE_MCU_SPEECH_FAST,
        .jitter_prefetch = { .count = UHURA_DEFAULT_PREFETCH_SLOTS },
        .hangover_frames = { .count = UHURA_DEFAULT_HANGOVER_FRAMES },
        .chime_mode      = CHIME_ENABLED
    });
    ic->boot_salt = (BootSessionSalt){ .val = esp_random() | 1U }; /* Zero-wall-clock (Inv. #2) */
    NodeKeypair_Owned kp_copy = rt->identity.keypair;              /* enable_crypto moves + wipes */
    const CoreError cerr = (ierr == CORE_OK) ? IntercomCore_enable_crypto(core, &kp_copy, ic->boot_salt) : ierr;
    NodeKeypair_wipe(&kp_copy);
    if (cerr != CORE_OK) {
        printf("  ! IntercomCore init/crypto fout %d\n", (int)cerr);
        IntercomCore_wipe(core);
        return false;
    }
    IntercomCore_set_user_volume(core, (VolumePercent){ .pct = (uint8_t)IC_DEFAULT_VOLUME_PCT });
    /* IntercomCore masks targets with the peers it knows; All-Call is therefore a
     * mode of this adapter, re-applied at every PTT press (like Windows' [0]). */
    ic->all_call = true;
    ic->sw4_targets = TargetPeerMask_none();
    TalkArbiter_init(&ic->talk);
    PanelGesture_init(&ic->msg_gesture, (DurationMs){ .ms = UHURA_GESTURE_DEFAULT_LONG_MS });
    if (!ic->messages_ready) {
        /* Once per boot: messages survive [t]/[T]; RAM only, gone after power loss */
        MessageInbox_init(&ctx->psram_messages->inbox, (MessageInboxConfigParams){
            .unanswered_after    = { .ms = UHURA_INBOX_DEFAULT_UNANSWERED_MS },
            .conversation_window = { .ms = UHURA_INBOX_DEFAULT_CONVERSATION_MS } });
        ic->messages_ready = (MessagePlayer_init(&ctx->psram_messages->player) == CODEC_OK);
        if (!ic->messages_ready) {
            printf("  ! Berichtenspeler: Opus-decoder init mislukt, berichten uit\n");
        }
    }
    ic->window_rx_base     = NetUdp_stats(&ic->net).audio_rx;
    ic->window_spk_peak_db = -(int16_t)PCM_METER_FLOOR_DB;
    ic->window_heard       = 0U;
    ic->last_duplex        = DUPLEX_STATE_LISTENING;
    ic->care_listener      = (StationId){ .id = 0U };
    ic->wifi_test_started_us = 0;
    reset_care_window(ic);

    const NodeConfig_Owned *cfg = &rt->identity.config;
    KringKeyring_init(&ic->keyring);
    for (uint8_t k = 0U; k < cfg->kring_count; ++k) {
        (void)KringKeyring_add_kring(&ic->keyring, (ByteSlice_Loaned){
            .data = (const uint8_t *)cfg->kringen[k].text, .len = strlen(cfg->kringen[k].text) });
    }
    /* Local privacy authority (Invariant #5): only this box's own NVS list */
    for (uint8_t a = 0U; a < cfg->allow_count; ++a) {
        (void)IntercomCore_set_node_listen_permission(core, (NodeListenPermissionParams){
            .peer_node_id = cfg->allow_listen[a], .permission = LISTEN_PERM_ALLOWED });
    }

    if (!ic->net.is_open && NetUdp_open(&ic->net, (UdpPort){ .port = (uint16_t)IC_AUDIO_PORT }) != NET_UDP_OK) {
        printf("  ! UDP-sockets 4711/4710 openen mislukt\n");
        IntercomCore_wipe(core);
        KringKeyring_wipe(&ic->keyring);
        return false;
    }

    /* Amp fixed at the supply ceiling; loudness is digital in IntercomCore */
    PowerSenseReading pwr = {0};
    (void)PowerSense_read(&rt->power_sense, &pwr);
    (void)Tas5805mAmp_set_volume(&rt->amp, (Tas5805mVolumeRequest){
        .requested = pwr.recommended_max_volume, .ceiling = pwr.recommended_max_volume });
    if (rt->amp.mute == AMP_MUTED) {
        (void)Tas5805mAmp_set_mute(&rt->amp, AMP_UNMUTED);
    }

    for (uint32_t i = 0U; i < IC_PREFILL_FRAMES; ++i) {
        PcmFrame_Owned silence;
        PcmFrame_init_silence(&silence);
        push_speaker(ctx, &silence);
    }
    drain_capture(ctx);
    AudioI2s_set_capture(&rt->audio_i2s, CAPTURE_GATE_ON);

    ic->ptt            = PTT_RELEASED;
    ic->last_beacon_us = 0;
    ic->known_peers    = 0U;
    ic->frames         = 0U;
    ic->window_frames  = 0U;
    ic->cpu_sum_us     = 0U;
    ic->cpu_max_us     = 0U;
    ic->active         = true;

    printf("\n[B4b] INTERCOM GESTART: \"%s\" code %s | kring \"%s\" | audio UDP %u, discovery UDP %u\n",
           cfg->name.text, IdentityNvs_node_code(&rt->identity).chars, cfg->kringen[0].text,
           (unsigned)IC_AUDIO_PORT, (unsigned)UHURA_LAN_DISCOVERY_PORT);
    BringupB4_intercom_print_menu();
    return true;
}

void BringupB4_intercom_stop(BringupTaskContext_Owned *ctx) {
    assert(ctx != NULL);
    B4Intercom_Owned *ic = &ctx->rt->intercom;
    if (!ic->active) {
        return;
    }
    IntercomCore_set_ptt(&ctx->psram_app->primary_core, PTT_RELEASED);
    AudioI2s_set_capture(&ctx->rt->audio_i2s, CAPTURE_GATE_OFF);
    vTaskDelay(pdMS_TO_TICKS(UHURA_FRAME_DURATION_MS + 5U));
    drain_capture(ctx);
    IntercomCore_wipe(&ctx->psram_app->primary_core); /* Session keys */
    KringKeyring_wipe(&ic->keyring);
    ic->active = false;
    BringupB5_dark(ctx);
    printf("[B4b] Intercom gestopt (geen bakens meer). Testmenu weer actief; [T] = opnieuw starten.\n");
}

void BringupB4_intercom_iteration(BringupTaskContext_Owned *ctx) {
    assert(ctx != NULL);
    B4Intercom_Owned *ic = &ctx->rt->intercom;
    IntercomCore_Owned *core = &ctx->psram_app->primary_core;
    if (!ic->active) {
        return;
    }

    PcmFrame_Owned mic;
    if (!capture_next(ctx, &mic)) {
        PcmFrame_init_silence(&mic);
        ++ic->capture_stalls;
    }
    const int64_t t0 = esp_timer_get_time();
    const MonotonicTimeUs now = now_us();

    const WifiStatus link = WifiStation_status(&ctx->rt->wifi);
    NetUdp_on_link(&ic->net, link);
    if (ic->wifi_test_started_us != 0 && link.state == WIFI_STATE_CONNECTED &&
        (t0 - ic->wifi_test_started_us) > 200000) {
        printf("[B4 TEST R] Wi-Fi weer VERBONDEN na %" PRId64 " ms (multicast opnieuw aangemeld: %" PRIu32 "x totaal)\n",
               (t0 - ic->wifi_test_started_us) / 1000, ic->net.stats.mcast_joins);
        ic->wifi_test_started_us = 0;
    }
    handle_discovery(ctx, core, now);
    handle_audio_rx(ctx, core, now);

    /* B5c: SW4 and the panel go through one arbiter (first button wins) */
    handle_sw4(ctx, core);
    handle_panel(ctx, core, now);

    /* B4c: microphone level after the board pre-gain, before the core's AGC */
    const PcmLevels mic_lv = PcmMeter_measure(PcmFrame_loan(&mic));
    ic->window_mic_peak_db    = (mic_lv.peak.db > ic->window_mic_peak_db) ? mic_lv.peak.db : ic->window_mic_peak_db;
    ic->window_mic_rms_min_db = (mic_lv.rms.db < ic->window_mic_rms_min_db) ? mic_lv.rms.db : ic->window_mic_rms_min_db;
    ic->window_mic_rms_max_db = (mic_lv.rms.db > ic->window_mic_rms_max_db) ? mic_lv.rms.db : ic->window_mic_rms_max_db;

    PcmFrame_Owned spk;
    IntercomCore_tick_frame(core, (IntercomTickParams){ .mic_pcm = PcmFrame_loan(&mic), .now = now }, &spk);
    ic->window_agc_max_q8 = (core->audio_dsp.agc_gain_q8 > ic->window_agc_max_q8)
                                ? core->audio_dsp.agc_gain_q8 : ic->window_agc_max_q8;
    track_care_state(ctx, core);
    /* Diagnostics: what does the speaker REALLY play, and whom does the core hear? */
    const DbfsLevel spk_peak = PcmMeter_measure(PcmFrame_loan(&spk)).peak;
    ic->window_spk_peak_db = (spk_peak.db > ic->window_spk_peak_db) ? spk_peak.db : ic->window_spk_peak_db;
    ic->window_heard = (uint16_t)(ic->window_heard | IntercomCore_audible_talkers(core).bits);
    messages_iteration(ctx, core, now, &spk);
    push_speaker(ctx, &spk);
    update_panel_leds(ctx, core, now, link); /* Red lamp on before this frame's packets leave */
    drain_tx(ctx, core);

    if (ic->last_beacon_us == 0 || (t0 - ic->last_beacon_us) >= (int64_t)UHURA_LAN_BEACON_INTERVAL_US) {
        if (ic->net.joined_ip.addr_be != 0U) {
            send_beacons(ctx);
            ic->last_beacon_us = t0;
        }
    }

    const uint64_t dt = (uint64_t)(esp_timer_get_time() - t0);
    ic->cpu_sum_us += dt;
    ic->cpu_max_us  = (dt > ic->cpu_max_us) ? dt : ic->cpu_max_us;
    ++ic->window_frames;
    ++ic->frames;
}

void BringupB4_intercom_status(BringupTaskContext_Owned *ctx) {
    assert(ctx != NULL);
    B4Intercom_Owned *ic = &ctx->rt->intercom;
    IntercomCore_Owned *core = &ctx->psram_app->primary_core;
    const MonotonicTimeUs now = now_us();
    uint32_t online = 0U;
    for (uint8_t id = 1U; id <= (uint8_t)UHURA_MAX_PEERS; ++id) {
        if (IntercomCore_is_peer_online(core, (StationId){ .id = id }, now)) {
            ++online;
        }
    }
    const NetUdpStats ns = NetUdp_stats(&ic->net);
    const AudioI2sStats as = AudioI2s_stats(&ctx->rt->audio_i2s);
    const WifiStatus ws = WifiStation_status(&ctx->rt->wifi);
    const uint64_t avg = (ic->window_frames > 0U) ? ic->cpu_sum_us / ic->window_frames : 0U;
    printf("[B4b %4" PRIu64 "s] Wi-Fi %s %d dBm | posten online %" PRIu32 " | audio rx %" PRIu32
           " tx %" PRIu32 " (fout %" PRIu32 ") | baken tx %" PRIu32 " rx %" PRIu32
           " | CPU gem %" PRIu64 " us piek %" PRIu64 " us | mic-overrun %" PRIu32
           " stall %" PRIu32 " | spk-drop %" PRIu32 " | heap %u KB\n",
           now.us / 1000000ULL, WifiStation_state_name(ws.state), (int)ws.rssi.dbm, online,
           ns.audio_rx, ns.audio_tx, ns.audio_tx_errors, ns.beacon_tx, ns.beacon_rx,
           avg, ic->cpu_max_us, as.cap_overruns, ic->capture_stalls, ic->playback_full,
           (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024U));
    printf("           rx deze 5 s: %" PRIu32 " | speaker-piek %d dBFS%s | hoort: ",
           ns.audio_rx - ic->window_rx_base, (int)ic->window_spk_peak_db,
           (ic->window_spk_peak_db > -60) ? " (GELUID)" : " (stil)");
    print_targets(false, (TargetPeerMask){ .bits = ic->window_heard });
    printf("\n");
    const DuplexState dst = DuplexGate_state(&core->duplex_gate);
    const uint32_t agc_c  = q8_to_centi(ic->window_agc_max_q8);
    printf("           mic (na +%u dB pre-gain, voor AGC): piek %d | rms %d..%d dBFS | AGC max x%" PRIu32
           ".%02" PRIu32 " (%s) | volume %u%% | %s",
           (unsigned)ctx->board->mic_pre_gain.db, (int)ic->window_mic_peak_db,
           (int)ic->window_mic_rms_min_db, (int)ic->window_mic_rms_max_db, agc_c / 100U, agc_c % 100U,
           (core->audio_dsp.capture_mode == CAPTURE_MODE_FAR_FIELD_CARE) ? "far-field" : "normaal",
           (unsigned)IntercomCore_effective_volume(core).pct, duplex_name(dst));
    if (dst == DUPLEX_STATE_AUTO_REPLY_TX) {
        const SlotCount left = DuplexGate_auto_reply_remaining(&core->duplex_gate);
        printf(" nog %u.%02u s -> #%u", (unsigned)(left.count / 50U), (unsigned)((left.count % 50U) * 2U),
               (unsigned)ic->care_listener.id);
    }
    printf("\n");
    if (ic->messages_ready) {
        const MessageInbox_Owned *in = &ctx->psram_messages->inbox;
        MessageInfo mi;
        uint8_t n = 0U;
        while (MessageInbox_info_at(in, n, &mi)) {
            ++n;
        }
        printf("           berichten %u, onbeantwoord %u, buffer %" PRIu32 " KB | overschreven %" PRIu32
               " | te kort %" PRIu32 " | rij vol %" PRIu32 "%s\n", (unsigned)n,
               (unsigned)MessageInbox_unanswered_count(in), MessageInbox_pool_used_bytes(in) / 1024U,
               in->evicted_audio, in->discarded_short, IntercomCore_rx_events_dropped(core),
               MessagePlayer_is_active(&ctx->psram_messages->player) ? " | SPEELT AF" : "");
    }
    BringupB5_status(ctx);
    reset_care_window(ic);
    ic->window_rx_base     = ns.audio_rx;
    ic->window_spk_peak_db = -(int16_t)PCM_METER_FLOOR_DB;
    ic->window_heard       = 0U;
    ic->cpu_sum_us    = 0U;
    ic->cpu_max_us    = 0U;
    ic->window_frames = 0U;
}

static void print_peers(BringupTaskContext_Owned *ctx) {
    IntercomCore_Owned *core = &ctx->psram_app->primary_core;
    const MonotonicTimeUs now = now_us();
    const TargetPeerMask targets = ctx->rt->intercom.sw4_targets;
    printf("\n[p] Posten (SW4-doel: ");
    print_targets(ctx->rt->intercom.all_call, targets);
    printf(")\n");
    uint32_t n = 0U;
    for (uint8_t id = 1U; id <= (uint8_t)UHURA_MAX_PEERS; ++id) {
        const PeerInfo *pi = &core->peers[id - 1U];
        if (!pi->is_configured) {
            continue;
        }
        ++n;
        const StationId st = { .id = id };
        printf("  #%-2u %-16s %s  %s  ", (unsigned)id, pi->name,
               CryptoIdentity_format_node_code(pi->node_id).chars,
               IntercomCore_is_peer_online(core, st, now) ? "ONLINE " : "offline");
        if (ctx->rt->intercom.net.peer_known[id]) {
            print_endpoint(ctx->rt->intercom.net.peers[id]);
        }
        printf("%s\n", (ctx->rt->intercom.all_call || TargetPeerMask_contains(targets, st)) ? "  <- doel" : "");
    }
    if (n == 0U) {
        printf("  (nog geen posten gevonden; zelfde kring en hetzelfde netwerk?)\n");
    }
}

void BringupB4_intercom_handle_key(BringupTaskContext_Owned *ctx, B4Network_Owned *b4, ConsoleKey key) {
    assert(ctx != NULL);
    IntercomCore_Owned *core = &ctx->psram_app->primary_core;
    if (key.ch >= '1' && key.ch <= '9') {
        const StationId st = { .id = (uint8_t)(key.ch - '0') };
        B4Intercom_Owned *ic = &ctx->rt->intercom;
        const TargetPeerMask base = ic->all_call ? TargetPeerMask_none() : ic->sw4_targets;
        ic->all_call = false;
        IntercomCore_set_targets(core, TargetPeerMask_contains(base, st)
                                           ? TargetPeerMask_without_station(base, st)
                                           : TargetPeerMask_with_station(base, st));
        ic->sw4_targets = IntercomCore_selected_targets(core); /* Masked to known peers */
        printf("  Doel: ");
        print_targets(false, IntercomCore_selected_targets(core));
        if (IntercomCore_selected_targets(core).bits == 0U) {
            printf(" (post #%c nog niet gevonden: zie [p])", key.ch);
        }
        printf("\n");
        return;
    }
    switch (key.ch) {
        case '0':
            ctx->rt->intercom.all_call = true;
            IntercomCore_set_targets(core, TargetPeerMask_all());
            printf("  Doel: ALLEN (All-Call)\n");
            return;
        case 'p': case 'P':
            print_peers(ctx);
            return;
        case 'm':
            play_next_message(ctx, core);
            return;
        case 'M':
            mark_all_seen(ctx);
            return;
        case 'l': case 'L':
            list_messages(ctx, core);
            return;
        case '+': case '=': case '-': case '_': {
            const bool up = (key.ch == '+' || key.ch == '=');
            const uint32_t cur = IntercomCore_effective_volume(core).pct;
            uint32_t next = up ? cur + IC_VOLUME_STEP_PCT : ((cur > IC_VOLUME_STEP_PCT) ? cur - IC_VOLUME_STEP_PCT : 0U);
            next = (next > 100U) ? 100U : next;
            IntercomCore_set_user_volume(core, (VolumePercent){ .pct = (uint8_t)next });
            printf("  Volume %u%% (digitaal; versterker vast op voedingsplafond %u%%)\n",
                   (unsigned)next, (unsigned)ctx->rt->amp.ceiling.pct);
            return;
        }
        case 't': case 'T':
            BringupB4_intercom_stop(ctx);
            return;
        case 'x': case 'X':
            if (DuplexGate_state(&core->duplex_gate) == DUPLEX_STATE_AUTO_REPLY_TX) {
                IntercomCore_abort_care_listen(core);
                printf("[B4 CARE] [x]: luistervenster lokaal afgebroken\n");
            } else {
                printf("  Geen luistervenster actief.\n");
            }
            return;
        case 'R': {
            ctx->rt->intercom.wifi_test_started_us = esp_timer_get_time();
            printf("[B4 TEST R] Wi-Fi verbinding bewust verbroken; meet herstel...\n");
            WifiStation_force_reconnect(&ctx->rt->wifi);
            return;
        }
        case 'N': {
            /* Invariant #3 measurement: a flash write stalls every task */
            const AudioI2sStats a0 = AudioI2s_stats(&ctx->rt->audio_i2s);
            const int64_t t_start = esp_timer_get_time();
            uint32_t max_us = 0U;
            const IdentityNvsError e = IdentityNvs_write_probe(20U, &max_us);
            const int64_t total_us = esp_timer_get_time() - t_start;
            vTaskDelay(pdMS_TO_TICKS(100U)); /* Let the audio task catch up before reading */
            const AudioI2sStats a1 = AudioI2s_stats(&ctx->rt->audio_i2s);
            printf("[B4 TEST N] 20x NVS-write tijdens audio: %s | totaal %" PRId64 " ms, langste write %" PRIu32
                   " us\n           audio: stilteblokken +%" PRIu32 ", audio->stilte +%" PRIu32
                   ", mic-overruns +%" PRIu32 ", I/O-fouten +%" PRIu32 "\n",
                   IdentityNvs_error_text(e), total_us / 1000, max_us,
                   a1.tx_silence_blocks - a0.tx_silence_blocks, a1.audio_to_silence - a0.audio_to_silence,
                   a1.cap_overruns - a0.cap_overruns, a1.io_errors - a0.io_errors);
            return;
        }
        case 'i': case 'I': case 'F':
            (void)BringupB4_handle_key(ctx, b4, key);
            return;
        case 'h': case 'H': case '?':
            BringupB4_intercom_print_menu();
            return;
        case '\r': case '\n': case ' ':
            return;
        default:
            printf("  Intercom actief: [t] stoppen voor test- en instelmenu's ([h] help)\n");
            return;
    }
}
