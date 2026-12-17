/* Host tests for main/modes/midi_clock_map.c: make -C test/host */
#include <stdio.h>

#include "midi_clock_map.h"
#include "md7_protocol.h"

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; \
    fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); } } while (0)

int main(void)
{
    /* Start always starts, even while playing: the top of the pattern. */
    CHECK(mclk_transport_act(0xFA, false) == MCLK_START);
    CHECK(mclk_transport_act(0xFA, true) == MCLK_START);
    /* Continue only resumes a page that is stopped. */
    CHECK(mclk_transport_act(0xFB, false) == MCLK_CONTINUE);
    CHECK(mclk_transport_act(0xFB, true) == MCLK_NONE);
    /* Stop only stops a page that is playing. */
    CHECK(mclk_transport_act(0xFC, true) == MCLK_STOP);
    CHECK(mclk_transport_act(0xFC, false) == MCLK_NONE);
    /* Nothing else is transport. */
    for (int b = 0; b < 256; b++) {
        if (b >= 0xFA && b <= 0xFC) continue;
        CHECK(mclk_transport_act((uint8_t)b, true) == MCLK_NONE);
        CHECK(mclk_transport_act((uint8_t)b, false) == MCLK_NONE);
    }

    /* The tempo shown is the host's while following it, else the page's. */
    CHECK(mclk_display_bpm(100, MD7_CLOCK_STATE_LOCKED, 133) == 133);
    CHECK(mclk_display_bpm(100, MD7_CLOCK_STATE_LOST, 133) == 133);
    CHECK(mclk_display_bpm(100, MD7_CLOCK_STATE_LOCKED, 0) == 100);
    CHECK(mclk_display_bpm(100, MD7_CLOCK_STATE_WAIT, 133) == 100);
    CHECK(mclk_display_bpm(100, MD7_CLOCK_STATE_OFF, 133) == 100);

    CHECK(mclk_clean_mode(MD7_CLOCK_INTERNAL) == MD7_CLOCK_INTERNAL);
    CHECK(mclk_clean_mode(MD7_CLOCK_SEND) == MD7_CLOCK_SEND);
    CHECK(mclk_clean_mode(MD7_CLOCK_EXTERNAL) == MD7_CLOCK_EXTERNAL);
    CHECK(mclk_clean_mode(3) == MD7_CLOCK_INTERNAL);
    CHECK(mclk_clean_mode(255) == MD7_CLOCK_INTERNAL);

    if (failures) { fprintf(stderr, "%d of %d checks failed\n", failures, checks); return 1; }
    printf("midi_clock_map: %d checks passed\n", checks);
    return 0;
}
