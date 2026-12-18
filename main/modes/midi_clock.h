/*
 * midi_clock.h — the MIDI clock setting, and Start/Stop for the sequencer and
 * the drum looper (Board A)
 *
 * Board C runs the clock (see md7_protocol.h, CMD_MIDI_CLOCK_MODE): in
 * External it follows a host and the beat pulses Board A already receives
 * follow with it. This file keeps the setting, tells Board C, and starts and
 * stops the page that is playing when the host does, or tells Board C when
 * the page starts and stops so a host can follow it.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** MD7_CLOCK_INTERNAL, _SEND or _EXTERNAL. Stored; Internal by default. */
uint8_t midi_clock_mode(void);
void midi_clock_set_mode(uint8_t mode);
/** Settings row: next / previous mode. */
void midi_clock_cycle(int delta);
/** Text for the Settings row; valid until the next call. */
const char *midi_clock_label(void);

/** Call from the app task: sends the mode to Board C when it changed or
 *  Board C restarted. */
void midi_clock_poll(void);

/** CMD_MIDI_CLOCK_STATE from Board C (receive task). */
void midi_clock_on_state(uint8_t state, uint16_t bpm);
/** A real-time byte from a host (receive task). Returns true when it was a
 *  transport byte for this page and has been dealt with. */
bool midi_clock_in_transport(uint8_t byte);

/** The tempo a page shows: the followed one in External, else `own`. */
uint16_t midi_clock_bpm(uint16_t own);

/** The page started playing on a step of `align` PPQ-48 ticks, or stopped.
 *  Only tells Board C when the mode is Send. */
void midi_clock_out_start(uint8_t align);
void midi_clock_out_stop(void);

#ifdef __cplusplus
}
#endif
