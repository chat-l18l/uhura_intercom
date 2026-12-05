#include "core/talk_arbiter.h"

#include <string.h>

static const TalkAction k_none = { .kind = TALK_ACTION_NONE };

NODISCARD static bool same_button(TalkButtonId a, TalkButtonId b) {
    if (a.source != b.source) {
        return false;
    }
    return (a.source == TALK_BUTTON_SW4) || (a.panel_button.index == b.panel_button.index);
}

void TalkArbiter_init(TalkArbiter_Owned *ctx) {
    assert(ctx != NULL);
    memset(ctx, 0, sizeof(*ctx));
    ctx->is_initialized = true;
}

NODISCARD TalkAction TalkArbiter_on_press(TalkArbiter_Owned *ctx, TalkPressParams press, TalkCareState care) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);
    assert((press.button.source != TALK_BUTTON_PANEL) ||
           (press.button.panel_button.index < UHURA_PANEL_MAX_BUTTONS));

    if (ctx->talking) {
        /* First button wins; a repeated press of the owner changes nothing */
        return same_button(ctx->owner, press.button) ? k_none
                                                     : (TalkAction){ .kind = TALK_ACTION_IGNORED_BUSY };
    }

    if (care.window_open && StationId_is_valid(care.caller)) {
        /* Any button during a Care-Listen window: end it, answer only the caller */
        ctx->owner            = press.button;
        ctx->talking          = true;
        ctx->answering_caller = true;
        return (TalkAction){
            .kind              = TALK_ACTION_START,
            .targets           = TargetPeerMask_from_station(care.caller),
            .abort_care_window = true
        };
    }

    if (press.kind == TALK_TO_PERSON) {
        if (!StationId_is_valid(press.person)) {
            return (TalkAction){ .kind = TALK_ACTION_REJECT_UNREACHABLE, .reject = TALK_REJECT_NOT_ASSIGNED };
        }
        if (!press.person_online) {
            return (TalkAction){ .kind = TALK_ACTION_REJECT_UNREACHABLE, .reject = TALK_REJECT_OFFLINE };
        }
        ctx->owner   = press.button;
        ctx->talking = true;
        return (TalkAction){ .kind = TALK_ACTION_START, .targets = TargetPeerMask_from_station(press.person) };
    }

    ctx->owner   = press.button;
    ctx->talking = true;
    return (TalkAction){ .kind = TALK_ACTION_START, .targets = press.targets };
}

NODISCARD TalkAction TalkArbiter_on_release(TalkArbiter_Owned *ctx, TalkButtonId button) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);
    if (!ctx->talking || !same_button(ctx->owner, button)) {
        return k_none; /* Release of an ignored or rejected button */
    }
    ctx->talking          = false;
    ctx->answering_caller = false;
    return (TalkAction){ .kind = TALK_ACTION_STOP };
}

NODISCARD TalkAction TalkArbiter_on_panel_lost(TalkArbiter_Owned *ctx) {
    assert(ctx != NULL);
    assert(ctx->is_initialized);
    if (!ctx->talking || (ctx->owner.source != TALK_BUTTON_PANEL)) {
        return k_none;
    }
    ctx->talking          = false;
    ctx->answering_caller = false;
    return (TalkAction){ .kind = TALK_ACTION_STOP };
}

NODISCARD bool TalkArbiter_is_talking(const TalkArbiter_Owned *ctx) {
    assert(ctx != NULL);
    return ctx->talking;
}

NODISCARD bool TalkArbiter_is_answering_caller(const TalkArbiter_Owned *ctx) {
    assert(ctx != NULL);
    return ctx->answering_caller;
}

NODISCARD const char *TalkRejectReason_name(TalkRejectReason reason) {
    switch (reason) {
        case TALK_REJECT_NONE:         return "-";
        case TALK_REJECT_NOT_ASSIGNED: return "knop niet toegewezen of persoon nog niet gezien";
        case TALK_REJECT_OFFLINE:      return "persoon offline";
        default:                       return "?";
    }
}
