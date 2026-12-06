#include "core/message_service.h"

#include <stdio.h>
#include <string.h>

#define TEST_CHECK(cond)                                                            \
    do {                                                                            \
        if (!(cond)) {                                                              \
            (void)fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            return 1;                                                               \
        }                                                                           \
    } while (0)

/* ~300 KB cores and ~1.25 MB services: static, never on the stack */
static IntercomCore_Owned   g_edwin;
static IntercomCore_Owned   g_ma;
static MessageService_Owned g_svc_edwin;
static MessageService_Owned g_svc_ma;

static uint64_t g_now = 1000000ULL;
static uint32_t g_unanswered_events_ma;
static uint32_t g_unanswered_events_edwin;
static int64_t  g_ma_speaker_energy;

static EntropySeed32 make_seed(uint8_t b) {
    EntropySeed32 s;
    memset(s.bytes, b, sizeof(s.bytes));
    return s;
}

static void tone(PcmFrame_Owned *f, uint32_t n) {
    PcmFrame_init_silence(f);
    for (size_t i = 0U; i < (size_t)UHURA_SAMPLES_PER_FRAME; ++i) {
        f->samples[i] = (((n * UHURA_SAMPLES_PER_FRAME + i) / 48U) % 2U == 0U) ? 7000 : -7000;
    }
}

static int64_t energy(const PcmFrame_Owned *f) {
    int64_t e = 0;
    for (size_t i = 0U; i < (size_t)UHURA_SAMPLES_PER_FRAME; ++i) {
        e += (f->samples[i] < 0) ? -(int64_t)f->samples[i] : (int64_t)f->samples[i];
    }
    return e;
}

static void route(IntercomCore_Owned *from, IntercomCore_Owned *to) {
    TxEnvelope_Owned env = {0};
    while (IntercomCore_pop_tx_move(from, &env) == CORE_OK) {
        IntercomCore_on_rx_datagram(to, (IntercomRxDatagramParams){
            .raw_datagram = WireDatagram_loan(&env.datagram), .now = { .us = g_now } });
    }
}

/* One 20 ms frame for both boxes; mic tones only while that side talks */
static void step(bool edwin_talks, bool ma_talks) {
    static uint32_t n = 0U;
    g_now += 20000ULL;
    ++n;
    const MonotonicTimeUs now = { .us = g_now };
    PcmFrame_Owned mic_e, mic_m, spk_e, spk_m;
    if (edwin_talks) { tone(&mic_e, n); } else { PcmFrame_init_silence(&mic_e); }
    if (ma_talks)    { tone(&mic_m, n); } else { PcmFrame_init_silence(&mic_m); }

    IntercomCore_tick_frame(&g_edwin, (IntercomTickParams){ .mic_pcm = PcmFrame_loan(&mic_e), .now = now }, &spk_e);
    IntercomCore_tick_frame(&g_ma, (IntercomTickParams){ .mic_pcm = PcmFrame_loan(&mic_m), .now = now }, &spk_m);
    route(&g_edwin, &g_ma);
    route(&g_ma, &g_edwin);

    const MessageServiceTickResult re = MessageService_after_tick(&g_svc_edwin, &g_edwin, now, &spk_e);
    const MessageServiceTickResult rm = MessageService_after_tick(&g_svc_ma, &g_ma, now, &spk_m);
    g_unanswered_events_edwin += re.became_unanswered ? 1U : 0U;
    g_unanswered_events_ma    += rm.became_unanswered ? 1U : 0U;
    g_ma_speaker_energy       += energy(&spk_m);
}

static void idle_seconds(uint32_t s) {
    for (uint32_t i = 0U; i < s * 50U; ++i) {
        step(false, false);
    }
}

/* PTT through core + service, exactly as the platforms do */
static void talk(IntercomCore_Owned *core, MessageService_Owned *svc, StationId to, uint32_t frames, bool is_edwin) {
    IntercomCore_set_targets(core, TargetPeerMask_from_station(to));
    IntercomCore_set_ptt_command(core, (PttCommandParams){ .button = PTT_PRESSED, .call_kind = CALL_KIND_NORMAL_PTT });
    MessageService_on_local_ptt(svc, core, (MessageLocalPttParams){
        .phase = LOCAL_TALK_STARTED, .requested = TargetPeerMask_from_station(to), .now = { .us = g_now } });
    for (uint32_t i = 0U; i < frames; ++i) {
        step(is_edwin, !is_edwin);
    }
    IntercomCore_set_ptt_command(core, (PttCommandParams){ .button = PTT_RELEASED, .call_kind = CALL_KIND_NORMAL_PTT });
    MessageService_on_local_ptt(svc, core, (MessageLocalPttParams){
        .phase = LOCAL_TALK_ENDED, .requested = TargetPeerMask_none(), .now = { .us = g_now } });
    for (uint32_t i = 0U; i < 10U; ++i) {
        step(false, false); /* hangover + TALK_END */
    }
}

int main(void) {
    NodeKeypair_Owned kp_e = CryptoIdentity_keypair_from_seed(make_seed(10U));
    NodeKeypair_Owned kp_m = CryptoIdentity_keypair_from_seed(make_seed(20U));
    const NodeId id_e = kp_e.node_id, id_m = kp_m.node_id;
    const NodePublicKey pub_e = kp_e.public_key, pub_m = kp_m.public_key;
    const BootSessionSalt salt_e = { .val = 0x1111U }, salt_m = { .val = 0x2222U };

    const IntercomConfigParams cfg = {
        .local_station = { .id = 1U }, .opus_bitrate = { .bps = 32000U }, .fec_mode = FEC_ENABLED,
        .jitter_prefetch = { .count = 2U }, .hangover_frames = { .count = 2U }, .chime_mode = CHIME_DISABLED
    };
    TEST_CHECK(IntercomCore_init(&g_edwin, cfg) == CORE_OK);
    TEST_CHECK(IntercomCore_init(&g_ma, cfg) == CORE_OK);
    TEST_CHECK(IntercomCore_enable_crypto(&g_edwin, &kp_e, salt_e) == CORE_OK);
    TEST_CHECK(IntercomCore_enable_crypto(&g_ma, &kp_m, salt_m) == CORE_OK);

    StationId ma_at_edwin = {0}, edwin_at_ma = {0};
    TEST_CHECK(IntercomCore_upsert_discovered_peer(&g_edwin, (DiscoveredPeerParams){
        .peer_node_id = id_m, .peer_pubkey = pub_m, .peer_boot_salt = salt_m,
        .station_name = "Ma", .now = { .us = g_now } }, &ma_at_edwin) == CORE_OK);
    TEST_CHECK(IntercomCore_upsert_discovered_peer(&g_ma, (DiscoveredPeerParams){
        .peer_node_id = id_e, .peer_pubkey = pub_e, .peer_boot_salt = salt_e,
        .station_name = "Edwin", .now = { .us = g_now } }, &edwin_at_ma) == CORE_OK);

    const MessageInboxConfigParams icfg = {
        .unanswered_after = { .ms = UHURA_INBOX_DEFAULT_UNANSWERED_MS },
        .conversation_window = { .ms = UHURA_INBOX_DEFAULT_CONVERSATION_MS } };
    TEST_CHECK(MessageService_init(&g_svc_edwin, icfg) == CODEC_OK);
    TEST_CHECK(MessageService_init(&g_svc_ma, icfg) == CODEC_OK);

    /* 1. Edwin opens a conversation, Ma is out of the room -> unanswered at Ma only */
    talk(&g_edwin, &g_svc_edwin, ma_at_edwin, 60U, true);
    idle_seconds(59U);
    TEST_CHECK(!MessageService_is_unanswered(&g_svc_ma, id_e));
    idle_seconds(2U);
    TEST_CHECK(MessageService_is_unanswered(&g_svc_ma, id_e));
    TEST_CHECK(g_unanswered_events_ma == 1U);
    TEST_CHECK(g_unanswered_events_edwin == 0U);
    MessageInfo info;
    TEST_CHECK(MessageInbox_info_at(&g_svc_ma.inbox, 0U, &info));
    TEST_CHECK(info.sender.val == id_e.val && info.opener && info.frames.count >= 55U);

    /* 2. Ma plays it back: real decoded audio on Ma's speaker, then finished */
    g_ma_speaker_energy = 0;
    TEST_CHECK(MessageService_play_next(&g_svc_ma, &g_ma, &info) == MSG_PLAY_STARTED);
    TEST_CHECK(MessageService_is_playing(&g_svc_ma));
    TEST_CHECK(MessageService_playing_node(&g_svc_ma).val == id_e.val);
    idle_seconds(2U);
    TEST_CHECK(!MessageService_is_playing(&g_svc_ma));
    TEST_CHECK(g_ma_speaker_energy > 1000000);
    TEST_CHECK(MessageService_is_unanswered(&g_svc_ma, id_e)); /* Listening is not answering */

    /* 3. Ma answers within the conversation: cleared at Ma, and NO notification at
     *    Edwin (Ma's answer is a reply: the last speaker leaves nothing behind) */
    talk(&g_ma, &g_svc_ma, edwin_at_ma, 50U, false);
    TEST_CHECK(!MessageService_is_unanswered(&g_svc_ma, id_e));
    idle_seconds(70U);
    TEST_CHECK(!MessageService_is_unanswered(&g_svc_edwin, id_m));
    TEST_CHECK(g_unanswered_events_edwin == 0U);
    TEST_CHECK(MessageInbox_info_at(&g_svc_edwin.inbox, 0U, &info) && !info.opener); /* stored as reply */

    /* 4. Live always wins: Edwin talks while Ma plays a message -> playback stops */
    TEST_CHECK(MessageService_play_next(&g_svc_ma, &g_ma, NULL) == MSG_PLAY_STARTED);
    step(false, false);
    TEST_CHECK(MessageService_is_playing(&g_svc_ma));
    IntercomCore_set_targets(&g_edwin, TargetPeerMask_from_station(ma_at_edwin));
    IntercomCore_set_ptt_command(&g_edwin, (PttCommandParams){ .button = PTT_PRESSED, .call_kind = CALL_KIND_NORMAL_PTT });
    for (uint32_t i = 0U; i < 10U && MessageService_is_playing(&g_svc_ma); ++i) {
        step(true, false);
    }
    TEST_CHECK(!MessageService_is_playing(&g_svc_ma));
    TEST_CHECK(MessageService_play_next(&g_svc_ma, &g_ma, NULL) == MSG_PLAY_BUSY_LIVE);
    IntercomCore_set_ptt_command(&g_edwin, (PttCommandParams){ .button = PTT_RELEASED, .call_kind = CALL_KIND_NORMAL_PTT });
    idle_seconds(3U);

    /* 5. Own talk also stops playback; "alles gezien" clears */
    TEST_CHECK(MessageService_play_next(&g_svc_ma, &g_ma, NULL) == MSG_PLAY_STARTED);
    talk(&g_ma, &g_svc_ma, edwin_at_ma, 5U, false);
    TEST_CHECK(!MessageService_is_playing(&g_svc_ma));
    MessageService_mark_all_seen(&g_svc_ma);
    TEST_CHECK(!MessageService_is_unanswered(&g_svc_ma, id_e));

    (void)printf("test_message_service: all checks passed\n");
    return 0;
}
