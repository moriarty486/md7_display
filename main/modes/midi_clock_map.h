/*
 * midi_clock_map.h — what MIDI transport and clock mean for a page
 *
 * Pure rules, no ESP-IDF: see test/host. The clock itself runs on Board C;
 * Board A only maps Start, Continue and Stop onto the page that is playing,
 * and picks the tempo to show.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MCLK_NONE = 0,
    MCLK_START,       /* from the top */
    MCLK_CONTINUE,    /* from where it stopped */
    MCLK_STOP,
} mclk_act_t;

/** A real-time byte from a host (FA, FB, FC) for a page that is, or is not,
 *  playing. Start restarts a page that is already playing; Continue and
 *  Stop change nothing when there is nothing to change. */
mclk_act_t mclk_transport_act(uint8_t byte, bool playing);

/** The tempo to show: Board C's when it reports one (state is
 *  MD7_CLOCK_STATE_LOCKED or _LOST, bpm > 0), else the page's own. */
uint16_t mclk_display_bpm(uint16_t own, uint8_t state, uint16_t reported);

/** A stored or received mode as one of MD7_CLOCK_*: anything else is internal. */
uint8_t mclk_clean_mode(uint8_t mode);

#ifdef __cplusplus
}
#endif
