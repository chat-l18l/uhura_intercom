#ifndef UHURA_CORE_TALK_ARBITER_H
#define UHURA_CORE_TALK_ARBITER_H

#include "core/panel_map.h"
#include "core/types.h"

/* =========================================================================
 * Talk Arbiter: who talks to whom, from SW4 and every panel button (B5c)
 * Pure and host-tested; the platform only executes the returned action.
 *
 * Rules (DESIGN_ESP32_BRINGUP.md "Stap B5c", approved 2026-12-05):
 *   - The FIRST pressed button owns the talk until it is released; other
 *     presses meanwhile are ignored (and their releases do nothing).
 *   - Person button: only that person, and only if assigned + online;
 *     otherwise the press is rejected (platform plays the "unreachable"
 *     chime, the microphone stays closed).
 *   - Everyone button / SW4: the targets the platform passes in.
 *   - ANY button while a Care-Listen window is open: abort the window and
 *     answer ONLY the caller (DESIGN_CARE_LISTEN.md: any button press).
 *   - Panel lost while a panel button talks: stop (fail-safe). SW4 is not
 *     affected by the panel.
 * ========================================================================= */

typedef enum {
    TALK_BUTTON_SW4   = 0,
    TALK_BUTTON_PANEL = 1
} TalkButtonSource;

typedef struct {
    TalkButtonSource source;
    PanelButtonIndex panel_button; /* PANEL only */
} TalkButtonId;

typedef enum {
    TALK_TO_TARGETS = 0, /* Everyone / SW4: the given mask (core masks unknown peers) */
    TALK_TO_PERSON  = 1  /* One assigned person */
} TalkTargetKind;

typedef struct {
    TalkButtonId   button;
    TalkTargetKind kind;
    TargetPeerMask targets;       /* TALK_TO_TARGETS */
    StationId      person;        /* TALK_TO_PERSON: id 0 = not assigned / not discovered */
    bool           person_online; /* TALK_TO_PERSON */
} TalkPressParams;

typedef struct {
    bool      window_open; /* DuplexGate in AUTO_REPLY_TX */
    StationId caller;      /* Exclusive recipient of that window */
} TalkCareState;

typedef enum {
    TALK_ACTION_NONE = 0,
    TALK_ACTION_START,              /* Set targets, then PTT pressed */
    TALK_ACTION_STOP,               /* PTT released */
    TALK_ACTION_REJECT_UNREACHABLE, /* Play the unreachable chime, microphone stays closed */
    TALK_ACTION_IGNORED_BUSY        /* Another button owns the talk */
} TalkActionKind;

typedef enum {
    TALK_REJECT_NONE = 0,
    TALK_REJECT_NOT_ASSIGNED,       /* Button has no person, or that person was never discovered */
    TALK_REJECT_OFFLINE
} TalkRejectReason;

typedef struct {
    TalkActionKind   kind;
    TargetPeerMask   targets;           /* START */
    bool             abort_care_window; /* START: end the window first, answer the caller */
    TalkRejectReason reject;            /* REJECT_UNREACHABLE */
} TalkAction;

typedef struct {
    TalkButtonId owner;
    bool         talking;
    bool         answering_caller;
    bool         is_initialized;
} TalkArbiter_Owned;

void TalkArbiter_init(TalkArbiter_Owned *ctx);

NODISCARD TalkAction TalkArbiter_on_press(TalkArbiter_Owned *ctx, TalkPressParams press, TalkCareState care);

NODISCARD TalkAction TalkArbiter_on_release(TalkArbiter_Owned *ctx, TalkButtonId button);

/* Panel unreadable: stops a talk owned by a panel button */
NODISCARD TalkAction TalkArbiter_on_panel_lost(TalkArbiter_Owned *ctx);

NODISCARD bool TalkArbiter_is_talking(const TalkArbiter_Owned *ctx);
NODISCARD bool TalkArbiter_is_answering_caller(const TalkArbiter_Owned *ctx);

NODISCARD const char *TalkRejectReason_name(TalkRejectReason reason);

#endif /* UHURA_CORE_TALK_ARBITER_H */
