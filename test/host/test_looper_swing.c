/* Host tests for main/modes/looper_swing.h: make -C test/host */
#include <stdio.h>

#include "looper_swing.h"

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; \
    fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); } } while (0)

int main(void)
{
    /* First of each pair on time, second late: 125 ms steps at 120 BPM. */
    CHECK(looper_swing_delay_us(0, 120, 60) == 0);
    CHECK(looper_swing_delay_us(1, 120, 60) == 25000);
    CHECK(looper_swing_delay_us(14, 120, 60) == 0);
    CHECK(looper_swing_delay_us(15, 120, 60) == 25000);
    CHECK(looper_swing_delay_us(1, 60, 75) == 125000);
    /* Straight never waits, nor does a tempo of nothing. */
    CHECK(looper_swing_delay_us(1, 120, 50) == 0);
    CHECK(looper_swing_delay_us(1, 120, 0) == 0);
    CHECK(looper_swing_delay_us(1, 0, 60) == 0);
    CHECK(looper_swing_delay_us(1, 120, 255) == looper_swing_delay_us(1, 120, 75));
    /* 75 ms steps at 200 BPM: 75% would leave 37.5 ms for the next. */
    CHECK(looper_swing_delay_us(1, 200, 75) == 25000);
    /* The next step always keeps its gap, and past 300 BPM it is straight. */
    for (uint16_t bpm = 30; bpm <= 400; bpm++) {
        uint32_t step = 15000000u / bpm, last = 0;
        for (uint8_t pct = LOOPER_SWING_MIN; pct <= LOOPER_SWING_MAX; pct++) {
            uint32_t late = looper_swing_delay_us(1, bpm, pct);
            CHECK(late == 0 || step - late >= LOOPER_SWING_MIN_GAP_US);
            CHECK(late >= last);
            last = late;
        }
        if (bpm >= 300) CHECK(last == 0);
    }

    CHECK(looper_swing_nudge(50, 1) == 52);
    CHECK(looper_swing_nudge(50, -1) == 50);
    CHECK(looper_swing_nudge(74, 1) == 75);
    CHECK(looper_swing_nudge(75, 1) == 75);
    CHECK(looper_swing_nudge(75, -1) == 74);
    CHECK(looper_swing_nudge(74, -1) == 72);
    /* An odd one from the editor. */
    CHECK(looper_swing_nudge(61, 1) == 62);
    CHECK(looper_swing_nudge(61, -1) == 60);

    CHECK(looper_swing_next_step(0, 0, 16) == 1);
    CHECK(looper_swing_next_step(15, 0, 16) == 0);
    /* Still travelling to 1 when the next pulse comes: this one is for 2. */
    CHECK(looper_swing_next_step(0, 1, 16) == 2);
    CHECK(looper_swing_next_step(15, 1, 16) == 1);
    /* Held: it moves on from where it is. */
    CHECK(looper_swing_next_step(4, 2, 16) == 5);
    CHECK(looper_swing_next_step(4, 255, 16) == 5);

    printf("looper_swing: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
