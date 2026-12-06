#include "core/message_service.h"

#include <string.h>

NODISCARD CodecError MessageService_init(MessageService_Owned *ctx, MessageInboxConfigParams config) {
    assert(ctx != NULL);
    MessageInbox_init(&ctx->inbox, config);
    const CodecError err = MessagePlayer_init(&ctx->player);
    memset(ctx->talk_nodes, 0, sizeof(ctx->talk_nodes));
    ctx->talk_node_count = 0U;
    ctx->talk_everyone   = false;
    ctx->playing_node    = (NodeId){0};
    ctx->is_initialized  = (err == CODEC_OK);
    return err;
}

NODISCARD static bool live_audio_busy(const IntercomCore_Owned *core) {
    return (IntercomCore_active_talkers(core).bits != 0U) ||
           (DuplexGate_state(&core->duplex_gate) != DUPLEX_STATE_LISTENING);
}

NODISCARD MessageServiceTickResult MessageService_after_tick(
    MessageService_Owned * restrict ctx,
    IntercomCore_Owned * restrict   core,
    MonotonicTimeUs                 now,
    PcmFrame_Owned * restrict       speaker_inout
) {
    assert(ctx != NULL);
    assert(core != NULL);
    assert(speaker_inout != NULL);
    MessageServiceTickResult res = {0};
    if (!ctx->is_initialized) {
        return res;
    }

    RxTalkEvent_Owned ev;
    while (IntercomCore_pop_rx_event(core, &ev)) {
        MessageInbox_on_rx_event(&ctx->inbox, &ev, now);
    }
    const uint8_t before = MessageInbox_unanswered_count(&ctx->inbox);
    MessageInbox_tick(&ctx->inbox, now);
    res.became_unanswered = MessageInbox_unanswered_count(&ctx->inbox) > before;

    if (!MessagePlayer_is_active(&ctx->player)) {
        return res;
    }
    if (live_audio_busy(core)) {
        MessagePlayer_stop(&ctx->player); /* Fades out on this very frame */
    }
    PcmFrame_Owned play;
    const PlayerFrameResult r = MessagePlayer_next_frame(&ctx->player, &ctx->inbox,
                                                         IntercomCore_effective_volume(core), &play);
    if (r == PLAYER_FRAME_IDLE) {
        return res;
    }
    for (size_t i = 0U; i < (size_t)UHURA_SAMPLES_PER_FRAME; ++i) {
        const int32_t m = (int32_t)speaker_inout->samples[i] + (int32_t)play.samples[i];
        speaker_inout->samples[i] = (int16_t)((m > 32767) ? 32767 : ((m < -32768) ? -32768 : m));
    }
    if (r == PLAYER_FRAME_FINISHED) {
        res.playback_finished   = true;
        res.playback_plc_frames = ctx->player.plc_frames;
    }
    return res;
}

void MessageService_on_local_ptt(
    MessageService_Owned     *ctx,
    const IntercomCore_Owned *core,
    MessageLocalPttParams     params
) {
    assert(ctx != NULL);
    assert(core != NULL);
    if (!ctx->is_initialized) {
        return;
    }
    if (params.phase == LOCAL_TALK_STARTED) {
        const TargetPeerMask sel = IntercomCore_selected_targets(core);
        ctx->talk_everyone   = (params.requested.bits == TargetPeerMask_all().bits);
        ctx->talk_node_count = 0U;
        for (uint8_t id = 1U; id <= (uint8_t)UHURA_MAX_PEERS; ++id) {
            const PeerInfo *pi = &core->peers[id - 1U];
            if (TargetPeerMask_contains(sel, (StationId){ .id = id }) && pi->is_configured) {
                ctx->talk_nodes[ctx->talk_node_count] = pi->node_id;
                ctx->talk_node_count = (uint8_t)(ctx->talk_node_count + 1U);
            }
        }
        MessagePlayer_stop(&ctx->player); /* Talking always ends playback */
    }
    MessageInbox_on_local_talk(&ctx->inbox, (LocalTalkParams){
        .phase    = params.phase,
        .targets  = { .ids = ctx->talk_nodes, .count = ctx->talk_node_count },
        .everyone = ctx->talk_everyone,
        .now      = params.now
    });
}

NODISCARD MessagePlayResult MessageService_play(
    MessageService_Owned     *ctx,
    const IntercomCore_Owned *core,
    MessageHandle             handle
) {
    assert(ctx != NULL);
    assert(core != NULL);
    if (!ctx->is_initialized) {
        return MSG_PLAY_NONE;
    }
    if (live_audio_busy(core)) {
        return MSG_PLAY_BUSY_LIVE;
    }
    MessageInfo info;
    if (!MessageInbox_info(&ctx->inbox, handle, &info) || !info.audio_available || info.recording) {
        return MSG_PLAY_NONE;
    }
    MessagePlayer_start(&ctx->player, handle);
    MessageInbox_mark_heard(&ctx->inbox, handle);
    ctx->playing_node = info.sender;
    return MSG_PLAY_STARTED;
}

NODISCARD MessagePlayResult MessageService_play_next(
    MessageService_Owned     *ctx,
    const IntercomCore_Owned *core,
    MessageInfo              *out_info
) {
    assert(ctx != NULL);
    MessageHandle h;
    if (!ctx->is_initialized || !MessageInbox_next_to_play(&ctx->inbox, &h)) {
        return MSG_PLAY_NONE;
    }
    if (out_info != NULL) {
        (void)MessageInbox_info(&ctx->inbox, h, out_info);
    }
    return MessageService_play(ctx, core, h);
}

void MessageService_mark_all_seen(MessageService_Owned *ctx) {
    assert(ctx != NULL);
    if (ctx->is_initialized) {
        MessageInbox_mark_all_seen(&ctx->inbox);
    }
}

NODISCARD bool MessageService_delete(MessageService_Owned *ctx, MessageHandle handle) {
    assert(ctx != NULL);
    if (!ctx->is_initialized) {
        return false;
    }
    const MessageHandle playing = MessagePlayer_handle(&ctx->player);
    if (MessagePlayer_is_active(&ctx->player) && (playing.index == handle.index) &&
        (playing.generation == handle.generation)) {
        MessagePlayer_stop(&ctx->player); /* Next frame fades out (message is gone) */
    }
    return MessageInbox_delete(&ctx->inbox, handle);
}

NODISCARD bool MessageService_is_playing(const MessageService_Owned *ctx) {
    assert(ctx != NULL);
    return ctx->is_initialized && MessagePlayer_is_active(&ctx->player);
}

NODISCARD NodeId MessageService_playing_node(const MessageService_Owned *ctx) {
    assert(ctx != NULL);
    return ctx->playing_node;
}

NODISCARD bool MessageService_is_unanswered(const MessageService_Owned *ctx, NodeId node) {
    assert(ctx != NULL);
    return ctx->is_initialized && MessageInbox_is_unanswered(&ctx->inbox, node);
}
