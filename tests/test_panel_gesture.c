#include "core/panel_gesture.h"

#include <stdio.h>

#define TEST_CHECK(cond)                                                            \
    do {                                                                            \
        if (!(cond)) {                                                              \
            (void)fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            return 1;                                                               \
        }                                                                           \
    } while (0)

static MonotonicTimeUs ms(uint64_t v) {
    return (MonotonicTimeUs){ .us = v * 1000U };
}

int main(void) {
    PanelGesture_Owned g;
    PanelGesture_init(&g, (DurationMs){ .ms = UHURA_GESTURE_DEFAULT_LONG_MS });

    /* 1. Short press */
    PanelGesture_on_press(&g, ms(1000U));
    TEST_CHECK(PanelGesture_tick(&g, ms(1500U)) == GESTURE_NONE);
    TEST_CHECK(PanelGesture_on_release(&g, ms(1300U + 500U)) == GESTURE_SHORT_PRESS);
    TEST_CHECK(PanelGesture_on_release(&g, ms(2000U)) == GESTURE_NONE); /* no double report */

    /* 2. Long press fires once WHILE held; the release reports nothing */
    PanelGesture_on_press(&g, ms(10000U));
    TEST_CHECK(PanelGesture_tick(&g, ms(11999U)) == GESTURE_NONE);
    TEST_CHECK(PanelGesture_tick(&g, ms(12000U)) == GESTURE_LONG_PRESS);
    TEST_CHECK(PanelGesture_tick(&g, ms(13000U)) == GESTURE_NONE);
    TEST_CHECK(PanelGesture_on_release(&g, ms(14000U)) == GESTURE_NONE);

    /* 3. Released at the limit without a tick in between: long */
    PanelGesture_on_press(&g, ms(20000U));
    TEST_CHECK(PanelGesture_on_release(&g, ms(22000U)) == GESTURE_LONG_PRESS);

    /* 4. Panel lost while held: no gesture at all */
    PanelGesture_on_press(&g, ms(30000U));
    PanelGesture_cancel(&g);
    TEST_CHECK(PanelGesture_tick(&g, ms(40000U)) == GESTURE_NONE);
    TEST_CHECK(PanelGesture_on_release(&g, ms(40001U)) == GESTURE_NONE);

    (void)printf("test_panel_gesture: all checks passed\n");
    return 0;
}
