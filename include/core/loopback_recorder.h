#ifndef UHURA_CORE_LOOPBACK_RECORDER_H
#define UHURA_CORE_LOOPBACK_RECORDER_H

#include "core/duplex_gate.h"
#include "core/types.h"

/* =========================================================================
 * Bounded "Record & Play Back" State Machine (Rule 1, 2, 4 & 5)
 *
 * IDLE -> RECORDING (hold trigger, max UHURA_LOOPBACK_MAX_FRAMES = 2.0 s)
 *      -> PLAYING (every recorded frame exactly once) -> IDLE.
 * Releasing the trigger stops recording at the very next frame, so the
 * microphone never stays open longer than the button is held. Captured frames
 * are moved in (source invalidated). Pure: no clock, no I/O; host-tested.
 *
 * Storage is ~192 KB: on ESP32 the owner lives in PSRAM (EXT_RAM_BSS_ATTR),
 * which is allowed because only the bring-up task touches it (no ISR / DMA).
 * ========================================================================= */

enum {
    UHURA_LOOPBACK_MAX_FRAMES = 100U /* 100 x 20 ms = 2.0 s hard cap */
};

typedef enum {
    RECORDER_IDLE = 0,
    RECORDER_RECORDING,
    RECORDER_PLAYING
} RecorderState;

typedef enum {
    RECORDER_EVENT_NONE = 0,        /* Frame stored, still recording */
    RECORDER_EVENT_STOPPED_RELEASE, /* Trigger released: playback ready */
    RECORDER_EVENT_STOPPED_FULL,    /* 2.0 s cap reached: playback ready */
    RECORDER_EVENT_EMPTY,           /* Released before any frame: back to IDLE */
    RECORDER_EVENT_IGNORED          /* Not recording: frame dropped */
} RecorderEvent;

typedef struct { uint16_t index; } RecorderFrameIndex;

typedef struct {
    PcmFrame_Owned frames[UHURA_LOOPBACK_MAX_FRAMES];
    uint16_t       recorded;
    uint16_t       played;
    RecorderState  state;
    bool           is_initialized;
} LoopbackRecorder_Owned;

void LoopbackRecorder_init(LoopbackRecorder_Owned *ctx);

/* IDLE -> RECORDING (previous recording discarded). Returns false if busy. */
NODISCARD bool LoopbackRecorder_start(LoopbackRecorder_Owned *ctx);

/* Offers one captured 20 ms frame. With trigger PTT_PRESSED the frame is moved
 * in (*frame_in invalidated); with PTT_RELEASED recording stops first. */
NODISCARD RecorderEvent LoopbackRecorder_push_capture(
    LoopbackRecorder_Owned * restrict ctx,
    PcmFrame_Owned * restrict         frame_in,
    PttButtonState                    trigger
);

/* PLAYING: copies the next recorded frame into *out; after the last one the
 * recorder returns to IDLE. Returns false when nothing is left to play. */
NODISCARD bool LoopbackRecorder_pop_playback(
    LoopbackRecorder_Owned * restrict ctx,
    PcmFrame_Owned * restrict         out
);

/* Mutable view of a recorded frame (only while PLAYING and before it is played),
 * e.g. to transcode the recording through Opus in place. */
NODISCARD PcmMonoSliceMut_Loaned LoopbackRecorder_loan_frame_mut(
    LoopbackRecorder_Owned *ctx,
    RecorderFrameIndex      idx
);

NODISCARD RecorderState LoopbackRecorder_state(const LoopbackRecorder_Owned *ctx);
NODISCARD FrameCount LoopbackRecorder_recorded(const LoopbackRecorder_Owned *ctx);

#endif /* UHURA_CORE_LOOPBACK_RECORDER_H */
