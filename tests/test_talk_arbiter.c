#include "core/talk_arbiter.h"

#include <stdio.h>

#define TEST_CHECK(cond)                                                            \
    do {                                                                            \
        if (!(cond)) {                                                              \
            (void)fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            return 1;                                                               \
        }                                                                           \
    } while (0)

static const TalkButtonId k_sw4 = { .source = TALK_BUTTON_SW4 };
static const TalkCareState k_no_care = { .window_open = false };

static TalkButtonId panel(uint8_t i) {
    return (TalkButtonId){ .source = TALK_BUTTON_PANEL, .panel_button = { .index = i } };
}

static TalkPressParams person(uint8_t button, uint8_t station, bool online) {
    return (TalkPressParams){ .button = panel(button), .kind = TALK_TO_PERSON,
                              .person = { .id = station }, .person_online = online };
}

static TalkPressParams everyone(TalkButtonId b) {
    return (TalkPressParams){ .button = b, .kind = TALK_TO_TARGETS, .targets = TargetPeerMask_all() };
}

int main(void) {
    TalkArbiter_Owned a;
    TalkArbiter_init(&a);
    TalkAction act;

    /* 1. Person button: only that person; release stops */
    act = TalkArbiter_on_press(&a, person(0U, 2U, true), k_no_care);
    TEST_CHECK(act.kind == TALK_ACTION_START);
    TEST_CHECK(act.targets.bits == TargetPeerMask_from_station((StationId){ .id = 2U }).bits);
    TEST_CHECK(!act.abort_care_window);
    TEST_CHECK(TalkArbiter_is_talking(&a));
    act = TalkArbiter_on_release(&a, panel(0U));
    TEST_CHECK(act.kind == TALK_ACTION_STOP && !TalkArbiter_is_talking(&a));

    /* 2. Unassigned and offline persons are rejected, microphone never opens */
    act = TalkArbiter_on_press(&a, person(1U, 0U, false), k_no_care);
    TEST_CHECK(act.kind == TALK_ACTION_REJECT_UNREACHABLE && act.reject == TALK_REJECT_NOT_ASSIGNED);
    TEST_CHECK(!TalkArbiter_is_talking(&a));
    TEST_CHECK(TalkArbiter_on_release(&a, panel(1U)).kind == TALK_ACTION_NONE);
    act = TalkArbiter_on_press(&a, person(1U, 3U, false), k_no_care);
    TEST_CHECK(act.kind == TALK_ACTION_REJECT_UNREACHABLE && act.reject == TALK_REJECT_OFFLINE);
    TEST_CHECK(TalkArbiter_on_release(&a, panel(1U)).kind == TALK_ACTION_NONE);

    /* 3. First button wins; the second press and its release do nothing */
    act = TalkArbiter_on_press(&a, person(2U, 4U, true), k_no_care);
    TEST_CHECK(act.kind == TALK_ACTION_START);
    act = TalkArbiter_on_press(&a, everyone(k_sw4), k_no_care);
    TEST_CHECK(act.kind == TALK_ACTION_IGNORED_BUSY);
    TEST_CHECK(TalkArbiter_on_release(&a, k_sw4).kind == TALK_ACTION_NONE);
    TEST_CHECK(TalkArbiter_is_talking(&a)); /* Still the person button */
    TEST_CHECK(TalkArbiter_on_press(&a, person(2U, 4U, true), k_no_care).kind == TALK_ACTION_NONE);
    TEST_CHECK(TalkArbiter_on_release(&a, panel(2U)).kind == TALK_ACTION_STOP);

    /* 4. SW4 / everyone button: the given mask */
    act = TalkArbiter_on_press(&a, everyone(k_sw4), k_no_care);
    TEST_CHECK(act.kind == TALK_ACTION_START && act.targets.bits == TargetPeerMask_all().bits);
    TEST_CHECK(TalkArbiter_on_release(&a, k_sw4).kind == TALK_ACTION_STOP);
    const TalkPressParams sw4_selected = { .button = k_sw4, .kind = TALK_TO_TARGETS,
                                           .targets = { .bits = 0x0006U } };
    act = TalkArbiter_on_press(&a, sw4_selected, k_no_care);
    TEST_CHECK(act.kind == TALK_ACTION_START && act.targets.bits == 0x0006U);
    TEST_CHECK(TalkArbiter_on_release(&a, k_sw4).kind == TALK_ACTION_STOP);

    /* 5. Care window: ANY button answers only the caller, also an offline person's button */
    const TalkCareState care = { .window_open = true, .caller = { .id = 2U } };
    const uint16_t caller_mask = TargetPeerMask_from_station((StationId){ .id = 2U }).bits;
    act = TalkArbiter_on_press(&a, person(4U, 0U, false), care);
    TEST_CHECK(act.kind == TALK_ACTION_START && act.abort_care_window && act.targets.bits == caller_mask);
    TEST_CHECK(TalkArbiter_is_answering_caller(&a));
    TEST_CHECK(TalkArbiter_on_release(&a, panel(4U)).kind == TALK_ACTION_STOP);
    TEST_CHECK(!TalkArbiter_is_answering_caller(&a));
    act = TalkArbiter_on_press(&a, everyone(k_sw4), care);
    TEST_CHECK(act.kind == TALK_ACTION_START && act.abort_care_window && act.targets.bits == caller_mask);
    TEST_CHECK(TalkArbiter_on_release(&a, k_sw4).kind == TALK_ACTION_STOP);
    /* ...and the next normal press is a normal press again (All-Call restored) */
    act = TalkArbiter_on_press(&a, everyone(k_sw4), k_no_care);
    TEST_CHECK(act.kind == TALK_ACTION_START && !act.abort_care_window &&
               act.targets.bits == TargetPeerMask_all().bits);
    TEST_CHECK(TalkArbiter_on_release(&a, k_sw4).kind == TALK_ACTION_STOP);

    /* 6. Fail-safe: panel lost stops a panel talk, never a SW4 talk */
    TEST_CHECK(TalkArbiter_on_press(&a, person(0U, 2U, true), k_no_care).kind == TALK_ACTION_START);
    TEST_CHECK(TalkArbiter_on_panel_lost(&a).kind == TALK_ACTION_STOP);
    TEST_CHECK(!TalkArbiter_is_talking(&a));
    TEST_CHECK(TalkArbiter_on_release(&a, panel(0U)).kind == TALK_ACTION_NONE); /* late release */
    TEST_CHECK(TalkArbiter_on_press(&a, everyone(k_sw4), k_no_care).kind == TALK_ACTION_START);
    TEST_CHECK(TalkArbiter_on_panel_lost(&a).kind == TALK_ACTION_NONE);
    TEST_CHECK(TalkArbiter_is_talking(&a));
    TEST_CHECK(TalkArbiter_on_release(&a, k_sw4).kind == TALK_ACTION_STOP);

    /* 7. Panel buttons are told apart by index */
    TEST_CHECK(TalkArbiter_on_press(&a, person(0U, 2U, true), k_no_care).kind == TALK_ACTION_START);
    TEST_CHECK(TalkArbiter_on_release(&a, panel(1U)).kind == TALK_ACTION_NONE);
    TEST_CHECK(TalkArbiter_on_release(&a, panel(0U)).kind == TALK_ACTION_STOP);

    (void)printf("test_talk_arbiter: all checks passed\n");
    return 0;
}
