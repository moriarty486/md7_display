/*
 * mode_chord.h — Chord mode handler (logic only)
 *
 * Redesigned 2026-09: a latched, performance-oriented chord machine.
 *
 *   Keys C..B        → chromatic root selectors.  A press LOCKS that root
 *                      (until the next key press) and plays one chord hit
 *                      that stops on its own.  Releases are ignored.
 *   C_HIGH           → LATCH the octave under the highlight: the MIN
 *                      octave while M0 is deflected ≤90° right, the MAX
 *                      octave beyond 90°.
 *   M0 (spring wheel)→ slide left: chord type list
 *                        MINOR → SUS → ADD9 → 7TH → 5TH → MAJOR (wraps)
 *                      slide right: octave selector — the highlighted
 *                        octave sweeps the row (2..6) with the deflection;
 *                        C_HIGH confirms it as MIN (≤90°) or MAX (>90°)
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

/** C_HIGH press edge — latch the octave under the highlight: the MIN
 *  octave while M0 is deflected ≤90° right, the MAX octave beyond 90°.
 *  Nothing re-voices until this confirms (latches) the selection. */
void chord_confirm_range(void);

/** Keyboard event router: notes 60..71 lock the chord root (press only). */
void chord_key_event(uint8_t note, uint8_t velocity, bool on);

/** Motor angle update (both spring wheels).
 *  M0: slide left steps the type list, slide right moves the octave
 *      highlight (≤90° = MIN octave, >90° = MAX; C_HIGH latches it).
 *  M1: slide left = arp depth, slide right = strum detents. */
void chord_update_angles(float m0_deg, float m1_deg);

#ifdef __cplusplus
}
#endif
