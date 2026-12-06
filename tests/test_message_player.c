#include "core/message_player.h"

#include <stdio.h>
#include <string.h>

#define TEST_CHECK(cond)                                                            \
    do {                                                                            \
        if (!(cond)) {                                                              \
            (void)fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            return 1;                                                               \
        }                                                                           \
    } while (0)

enum { FRAMES = 50U, MISSING_SEQ = 10U };

static MessageInbox_Owned  g_in;
static MessagePlayer_Owned g_player;
static OpusEncoder_Owned   g_enc;

/* 500 Hz square-ish tone, 96 samples per period at 48 kHz */
static void tone(PcmFrame_Owned *f) {
    PcmFrame_init_silence(f);
    for (size_t i = 0U; i < (size_t)UHURA_SAMPLES_PER_FRAME; ++i) {
        f->samples[i] = ((i / 48U) % 2U == 0U) ? 8000 : -8000;
    }
}

static int64_t energy(const PcmFrame_Owned *f) {
    int64_t e = 0;
    for (size_t i = 0U; i < (size_t)UHURA_SAMPLES_PER_FRAME; ++i) {
        e += (f->samples[i] < 0) ? -(int64_t)f->samples[i] : (int64_t)f->samples[i];
    }
    return e;
}

static void feed(RxTalkEvent_Owned *ev) {
    MessageInbox_on_rx_event(&g_in, ev, (MonotonicTimeUs){ .us = 1000U });
}

/* Plays the whole message; returns total energy, counts AUDIO frames */
static int64_t play_all(VolumePercent vol, uint32_t *audio_frames, PcmFrame_Owned *last) {
    int64_t e = 0;
    *audio_frames = 0U;
    for (uint32_t i = 0U; i < FRAMES + 5U; ++i) {
        const PlayerFrameResult r = MessagePlayer_next_frame(&g_player, &g_in, vol, last);
        if (r == PLAYER_FRAME_AUDIO) {
            ++*audio_frames;
            e += energy(last);
        } else {
            break;
        }
    }
    return e;
}

int main(void) {
    MessageInbox_init(&g_in, (MessageInboxConfigParams){
        .unanswered_after = { .ms = 60000U }, .conversation_window = { .ms = 120000U } });
    TEST_CHECK(OpusEncoder_init(&g_enc, (OpusEncoderConfigParams){
        .bitrate = { .bps = (uint32_t)UHURA_DEFAULT_BITRATE_BPS }, .fec_mode = FEC_ENABLED }) == CODEC_OK);
    TEST_CHECK(MessagePlayer_init(&g_player) == CODEC_OK);

    /* A real 1.0 s Opus message with one lost frame */
    RxTalkEvent_Owned ev = { .kind = RX_TALK_EVENT_STARTED, .sender = { .id = 2U },
                             .sender_node = { .val = 7U }, .session = { .id = 1U }, .is_valid = true };
    feed(&ev);
    for (uint32_t s = 0U; s < FRAMES; ++s) {
        PcmFrame_Owned pcm;
        tone(&pcm);
        EncodedFrame_Owned enc = {0};
        TEST_CHECK(OpusEncoder_encode_frame(&g_enc, (OpusEncodeParams){
            .pcm_in = PcmFrame_loan(&pcm), .session = { .id = 1U }, .seq = { .num = s } }, &enc) == CODEC_OK);
        if (s == MISSING_SEQ) {
            continue;
        }
        ev = (RxTalkEvent_Owned){ .kind = RX_TALK_EVENT_FRAME, .sender = { .id = 2U },
                                  .sender_node = { .val = 7U }, .session = { .id = 1U },
                                  .seq = { .num = s }, .opus_len = enc.len, .is_valid = true };
        memcpy(ev.opus, enc.bytes, enc.len);
        feed(&ev);
    }
    ev = (RxTalkEvent_Owned){ .kind = RX_TALK_EVENT_ENDED, .sender = { .id = 2U },
                              .sender_node = { .val = 7U }, .session = { .id = 1U }, .is_valid = true };
    feed(&ev);

    MessageHandle h;
    TEST_CHECK(MessageInbox_next_to_play(&g_in, &h));
    PcmFrame_Owned out;

    /* 1. Idle player: silence */
    TEST_CHECK(MessagePlayer_next_frame(&g_player, &g_in, (VolumePercent){ .pct = 100U }, &out) == PLAYER_FRAME_IDLE);
    TEST_CHECK(energy(&out) == 0);

    /* 2. Full playback: 50 frames of audio, the gap concealed, a faded end */
    MessagePlayer_start(&g_player, h);
    TEST_CHECK(MessagePlayer_next_frame(&g_player, &g_in, (VolumePercent){ .pct = 100U }, &out) == PLAYER_FRAME_AUDIO);
    TEST_CHECK(out.samples[0] == 0);                            /* fade-in starts at zero */
    uint32_t frames = 0U;
    const int64_t e100 = play_all((VolumePercent){ .pct = 100U }, &frames, &out) + energy(&out);
    TEST_CHECK(frames == FRAMES - 1U);                          /* + the first one above */
    TEST_CHECK(g_player.plc_frames == 1U);
    TEST_CHECK(!MessagePlayer_is_active(&g_player));
    for (size_t i = (size_t)UHURA_PLAYER_FADE_SAMPLES; i < (size_t)UHURA_SAMPLES_PER_FRAME; ++i) {
        TEST_CHECK(out.samples[i] == 0);                        /* faded out, no click */
    }
    TEST_CHECK(e100 > 1000000);

    /* 3. Volume: 50 % is about half the energy, 0 % is silence */
    MessagePlayer_start(&g_player, h);
    const int64_t e50 = play_all((VolumePercent){ .pct = 50U }, &frames, &out);
    TEST_CHECK((e50 * 100) / e100 >= 40 && (e50 * 100) / e100 <= 60);
    MessagePlayer_start(&g_player, h);
    TEST_CHECK(play_all((VolumePercent){ .pct = 0U }, &frames, &out) == 0);

    /* 4. Live has priority: stop() ends on the next frame, faded */
    MessagePlayer_start(&g_player, h);
    for (uint32_t i = 0U; i < 20U; ++i) {
        TEST_CHECK(MessagePlayer_next_frame(&g_player, &g_in, (VolumePercent){ .pct = 100U }, &out) == PLAYER_FRAME_AUDIO);
    }
    MessagePlayer_stop(&g_player);
    TEST_CHECK(MessagePlayer_next_frame(&g_player, &g_in, (VolumePercent){ .pct = 100U }, &out) == PLAYER_FRAME_FINISHED);
    TEST_CHECK(out.samples[UHURA_SAMPLES_PER_FRAME - 1U] == 0);
    TEST_CHECK(MessagePlayer_next_frame(&g_player, &g_in, (VolumePercent){ .pct = 100U }, &out) == PLAYER_FRAME_IDLE);

    /* 5. Message removed while playing (inbox re-initialised): ends cleanly */
    MessagePlayer_start(&g_player, h);
    MessageInbox_init(&g_in, (MessageInboxConfigParams){
        .unanswered_after = { .ms = 60000U }, .conversation_window = { .ms = 120000U } });
    TEST_CHECK(MessagePlayer_next_frame(&g_player, &g_in, (VolumePercent){ .pct = 100U }, &out) == PLAYER_FRAME_FINISHED);

    (void)printf("test_message_player: all checks passed (energy 100%%: %lld, 50%%: %lld)\n",
                 (long long)e100, (long long)e50);
    return 0;
}
