#ifndef UHURA_CORE_MESSAGE_SERVICE_H
#define UHURA_CORE_MESSAGE_SERVICE_H

#include "core/intercom_core.h"
#include "core/message_inbox.h"
#include "core/message_player.h"

/* =========================================================================
 * Message Service: the platform-free glue between IntercomCore and the
 * messages modules (docs/DESIGN_MESSAGES.md phase 1/1b). Shared by the ESP32
 * box and uhura.exe, so the rules live in exactly one place:
 *   - received talk events -> inbox, opener deadlines (after every tick)
 *   - our own talks (START/STOP) -> conversation rule, with the NodeIds of
 *     the stations we really talk to; a talk always stops playback
 *   - playback mixed into the speaker frame; LIVE AUDIO ALWAYS WINS
 *     (an active talker or DuplexGate not LISTENING stops playback)
 * Pure: no clock, no I/O, no malloc. ~1.25 MB: platforms keep it in an arena
 * (ESP32 PSRAM, Windows one VirtualAlloc at start), never on a stack.
 * ========================================================================= */

typedef enum {
    MSG_PLAY_STARTED = 0,
    MSG_PLAY_NONE,       /* Nothing to play: platform plays the "bonk" */
    MSG_PLAY_BUSY_LIVE   /* Live audio is running: live has priority */
} MessagePlayResult;

typedef struct {
    bool     became_unanswered; /* Someone new waits for an answer: notify once */
    bool     playback_finished;
    uint32_t playback_plc_frames;
} MessageServiceTickResult;

typedef struct {
    MessageInbox_Owned  inbox;
    MessagePlayer_Owned player;
    NodeId              talk_nodes[UHURA_MAX_PEERS];
    uint8_t             talk_node_count;
    bool                talk_everyone;
    NodeId              playing_node;
    bool                is_initialized;
} MessageService_Owned;

NODISCARD CodecError MessageService_init(MessageService_Owned *ctx, MessageInboxConfigParams config);

/* After IntercomCore_tick_frame(), before the speaker frame is played */
NODISCARD MessageServiceTickResult MessageService_after_tick(
    MessageService_Owned * restrict ctx,
    IntercomCore_Owned * restrict   core,
    MonotonicTimeUs                 now,
    PcmFrame_Owned * restrict       speaker_inout
);

typedef struct {
    LocalTalkPhase  phase;
    TargetPeerMask  requested; /* START: what the user asked for (all = everyone) */
    MonotonicTimeUs now;
} MessageLocalPttParams;

/* Call right AFTER IntercomCore_set_ptt_command() (START uses the core's
 * selected targets, already masked to known peers) */
void MessageService_on_local_ptt(
    MessageService_Owned     *ctx,
    const IntercomCore_Owned *core,
    MessageLocalPttParams     params
);

/* Oldest unheard message, else the newest (replay). out_info may be NULL. */
NODISCARD MessagePlayResult MessageService_play_next(
    MessageService_Owned     *ctx,
    const IntercomCore_Owned *core,
    MessageInfo              *out_info
);

/* Plays one specific message (e.g. a click on its row) */
NODISCARD MessagePlayResult MessageService_play(
    MessageService_Owned     *ctx,
    const IntercomCore_Owned *core,
    MessageHandle             handle
);

void MessageService_mark_all_seen(MessageService_Owned *ctx);

/* [x] in a GUI: stops it if it is playing, removes it and wipes its audio */
NODISCARD bool MessageService_delete(MessageService_Owned *ctx, MessageHandle handle);

NODISCARD bool MessageService_is_playing(const MessageService_Owned *ctx);
NODISCARD NodeId MessageService_playing_node(const MessageService_Owned *ctx);
NODISCARD bool MessageService_is_unanswered(const MessageService_Owned *ctx, NodeId node);

#endif /* UHURA_CORE_MESSAGE_SERVICE_H */
