/*
 * mode_chord.h — Chord mode handler (logic only)
 *
 * Motor 0 selects chord quality; Motor 1 selects octave shift.
 * Piano keys trigger the selected chord.
 * All UI lives in ui/ui_chord_mode.c — nothing shared with Free Play.
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── Public API ────────────────────────────────── */

/** Motor notch handler — update quality + octave from knob positions. */
void chord_update_notches(uint8_t m0_notch, uint8_t m1_notch);

/** Trigger chord playback on key press. */
void chord_note_on(uint8_t note, uint8_t velocity);

/** Stop chord on key release. */
void chord_note_off(void);

/** Enter chord mode — reset state, silence Board C, disable the keyboard
 *  bitmask sender, and show the chord UI (patch chip + chord display). */
void chord_mode_enter(void);

/** Exit chord mode — stop any active chord, restore the keyboard bitmask
 *  sender, and hide the chord UI. */
void chord_mode_exit(void);

#ifdef __cplusplus
}
#endif
