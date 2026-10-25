/*
 * mode_drum_looper.h — Drum Sequencer (16-step × 7-voice, 3-mode)
 *
 *  ── Voices ──────────────────────────────────
 *  Low C → High C white keys toggle 7 drum voices.
 *  FN + key reassigns that voice's sound.
 *
 *  ── Motors ──────────────────────────────────
 *  M1 = step head  (16 detents = 4 bars at 4/4) — the step authority
 *  M0 = bar head   ( 4 detents = 1 bar)         — slaved 1:1 to M1
 *  Step = M1 notch % 16; M0 is pushed one detent for every M1 detent
 *  (Board B cascade), so one M0 turn always spans one bar.
 *  Jogging either motor fires notes at crossed steps.
 *
 *  ── Modes ───────────────────────────────────
 *  EDIT  – keys toggle voices, motors jog & fire notes
 *  PLAY  – sequencer auto‑runs (Board C beat sync)
 *  PAUSE – frozen, no sound, no auto‑advance
 *
 *  ── Controls ────────────────────────────────
 *  AUX1 = cycle mode (EDIT→PLAY→PAUSE→EDIT)
 *  AUX3 = PLAY: stop / EDIT,PAUSE: start
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LOOPER_STEPS   16
#define LOOPER_VOICES  7    /* C D E F G A B (white keys) */

/* ── Looper mode enum ─────────────────────────── */
typedef enum {
    LOOPER_MODE_EDIT  = 0,
    LOOPER_MODE_PLAY  = 1,
    LOOPER_MODE_PAUSE = 2
} looper_mode_t;

/* ── Drum voice assignments (reassignable) ────── */
extern uint8_t  looper_drum_notes[LOOPER_VOICES];  /* MIDI drum note per voice */
extern const char *looper_drum_names[LOOPER_VOICES]; /* display name */

/* ── Public API ─────────────────────────────── */

void looper_mode_enter(void);

/** Periodic tick: keeps Board C's clock alive while playing. */
void looper_poll(void);
void looper_mode_exit(void);

/** Debug: 6 s trace of M0/M1 angles + notches + the followed step. */
void looper_debug_trace(void);

/** Motor notch handler — implements cascade logic. */
void looper_update_notches(uint8_t m0_notch, uint8_t m1_notch);

/** Cycle mode: EDIT → PLAY → PAUSE → EDIT. */
void looper_handle_aux1(void);

/** Play/stop transport. */
void looper_handle_aux3(void);

/** Cycle BPM through presets: 60→80→100→120→140→160→180→200 */
void looper_cycle_bpm(void);

/** Toggle voice on current step (called from AUX or keyboard). */
void looper_toggle_voice(uint8_t voice_idx);

/** Reassign voice to next drum sound (FN + key). */
void looper_reassign_voice(uint8_t voice_idx);

/** Handle keyboard note on/off in looper mode. */
void looper_handle_note(uint8_t midi_note, bool on);

bool looper_is_playing(void);
uint16_t looper_get_bpm(void);
uint8_t looper_get_step(uint8_t step);
uint8_t looper_get_cur_step(void);
uint8_t looper_get_cur_voice(void);
looper_mode_t looper_get_mode(void);

/** Get the per-preset color for a voice (0-6), for UI and LED use. */
uint32_t looper_get_drum_color(uint8_t voice_idx);

/** Get the brighter highlight color for current-step active cells. */
uint32_t looper_get_drum_highlight(uint8_t voice_idx);

/** Beat sync pulse from Board C (PLAY mode only). */
void looper_on_beat_pulse(uint8_t step, uint8_t total_steps);

/** Board B says the M0 grip started/ended: pause/resume the loop. */
void looper_on_m0_hold(bool held);

#ifdef __cplusplus
}
#endif
