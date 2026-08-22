/*
 * mode_chord.h — Chord mode handler (logic only)
 *
 * White keys (C–B) trigger chords on their root note.
 * C_HIGH button cycles the accidental: Natural → Sharp → Flat.
 * Black keys toggle chord colours:
 *   C#: 3rd (Maj ↔ Min)       D#: 7th (Dom7 → Maj7 → Off)
 *   F#: 5th (b5 → #5 → P5)    G#: Sus (Sus2 → Sus4 → Off)
 *   A#: Ext (Add9 → #9 → Off)
 * Motor 1 (disc) shifts the octave.  Motor 0 is unused in this mode.
 * All UI lives in ui/ui_chord_mode.c — nothing shared with Free Play.
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── Public API ────────────────────────────────── */

/** Motor notch handler — M0 ignored, M1 selects octave shift. */
void chord_update_notches(uint8_t m0_notch, uint8_t m1_notch);

/** Keyboard event router:
 *  white key press  → play chord rooted at that key
 *  white key release→ stop when all white keys are up
 *  black key press  → cycle that key's modifier (release ignored) */
void chord_key_event(uint8_t note, uint8_t velocity, bool on);

/** C_HIGH button: cycle the accidental state Natural → Sharp → Flat. */
void chord_accidental_toggle(void);

/** AUX1 button: cycle the M0 role (bottom-left placeholder chip). */
void chord_cycle_m0_role(void);

/** AUX3 button: cycle the M1 role (bottom-right placeholder chip). */
void chord_cycle_m1_role(void);

/** Enter chord mode — reset to default (Major triad, Natural), silence
 *  Board C, disable the keyboard bitmask sender, and show the chord UI. */
void chord_mode_enter(void);

/** Exit chord mode — stop any active chord, restore the keyboard bitmask
 *  sender, and hide the chord UI. */
void chord_mode_exit(void);

#ifdef __cplusplus
}
#endif
