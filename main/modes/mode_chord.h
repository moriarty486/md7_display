/*
 * mode_chord.h — Chord mode handler (logic only)
 *
 * Redesigned 2026-09: a latched, performance-oriented chord machine.
 *
 *   Keys C..B        → chromatic root selectors.  A press LOCKS that root
 *                      (until the next key press) and plays one chord hit
 *                      that stops on its own.  Releases are ignored.
 *   C_HIGH           → open/close the octave-range window: M0 picks the
 *                      MIN octave, M1 picks the MAX octave (both become
 *                      5-detent knobs while open); press again to close.
 *   M0 (12 clicks)   → chord-quality selector — a 12-detent wheel with NO
 *                      spring return.  Detents in order: MAJOR, MINOR,
 *                      DIM, AUG, 7TH, MIN7, MAJ7, M7B5, DIM7, SUS4,
 *                      POWER, ADD9.  The wheel position IS the quality;
 *                      entering the mode snaps the wheel onto MAJOR.
 *   M1 (spring wheel)→ slide left:  arpeggiator; deeper = more notes
 *                      slide right: strum detents — the detent count equals
 *                      the notes in the range; each detent plays ONLY its
 *                      own note (6/6 = the 6th note alone), one pluck per
 *                      detent change, and the wheel stays where left.
 *                      Sound stops when M1 returns to centre (except in
 *                      auto mode).  With M1 engaged no key press is needed
 *                      to (re)start sound — the locked root is used.
 *   AUX1             → short press: arp BPM +20 (60..240, wraps)
 *                      long press : arp mode UP → DOWN → UP-DN → RND
 *   AUX2             → Sound FX browser (same as Free Play)
 *   AUX3             → toggle auto-strum: M1 motor sweeps through the
 *                      detents, plucking each note in sequence
 * All UI lives in ui/ui_chord_mode.c.
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── Public API ────────────────────────────────── */

/** Enter chord mode — default state (Major, LOW range, no lock), silence
 *  Board C, disable the keyboard bitmask sender, show the chord UI. */
void chord_mode_enter(void);

/** Exit chord mode — stop every sound source, release the auto-strum
 *  motor hold, restore the keyboard bitmask sender, hide the chord UI. */
void chord_mode_exit(void);

/** Poll — call from the octave-poll task (~10 ms): AUX1 press timing,
 *  chord-hit note-offs, arpeggiator, strum rolls, auto-strum swings,
 *  patch push to Board C. */
void chord_mode_poll(void);

/** AUX1 press edge (short = BPM step, long = arp mode) — completed in poll. */
void chord_handle_aux1(void);

/** AUX3 press edge — toggle auto-strum. */
void chord_handle_aux3(void);

/** LED guidance: is the auto-strum currently sweeping? */
bool chord_auto_strum_active(void);

/** C_HIGH press edge — open/close the octave-range window (M0 = MIN
 *  octave, M1 = MAX octave; both wheels turn into 5-detent knobs while
 *  the window is open). */
void chord_handle_c_high(void);

/** Keyboard event router: notes 60..71 lock the chord root (press only). */
void chord_key_event(uint8_t note, uint8_t velocity, bool on);

/** M1 motor angle update (arp depth / strum detents).  M0 is the
 *  12-detent quality wheel and arrives via chord_update_notches(). */
void chord_update_angles(float m0_deg, float m1_deg);

/** M0 notch frame (Board B status, ~5 ms): the detent index under the
 *  wheel IS the chord quality.  Frames are ignored briefly after mode
 *  entry while the wheel snaps onto its detent. */
void chord_update_notches(uint8_t m0_notch, uint8_t m1_notch);

#ifdef __cplusplus
}
#endif
