/*
 * mode_drum_looper.h — Drum Sequencer (16-step × 7-voice, 3-mode)
 *
 *  ── Voices ──────────────────────────────────
 *  Low C → High C white keys toggle 7 drum voices.
 *  FN + key cycles that voice through the built-in drum samples.
 *  AUX1 opens the sound picker: the voice (last one played) can take any
 *  user WAV patch loaded in Beat & Sampler (slots 258..359); AUX3 in the
 *  picker restores the built-in sample.
 *
 *  ── Motors ──────────────────────────────────
 *  M1 = step head  (16 detents = 16 sixteenth-note steps = 1 bar at 4/4)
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
 *  AUX1 = sound menu: M0 browses (12 built-in drums + Beat & Sampler user
 *         patches), M1 picks the voice, AUX1 assigns, AUX3 = factory drum
 *  AUX2 = tap: next BPM preset · hold: BPM editor (M0, 50..180)
 *  AUX3 = PLAY: stop · PAUSE: start
 */
#pragma once

#include "midi_clock_map.h"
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

/* ── Sound menu (AUX1) ───────────────────────
 * M0 browses the built-in drums + populated Beat & Sampler user slots,
 * M1 selects the voice being replaced.  The UI renders the list. */
bool looper_assign_is_open(void);

/** True while the menu's PITCH/PAN page is showing (AUX2 toggled it). */
bool looper_assign_mix_open(void);

/** Harness hook: toggle the PITCH/PAN page (AUX2 in the menu). */
void looper_debug_mix_toggle(void);

/* Per-voice mixer readouts (0..127 volume, 0..127 pan, -12..+12 semitones). */
uint8_t looper_voice_volume(uint8_t v);
uint8_t looper_voice_pan(uint8_t v);
int8_t  looper_voice_pitch(uint8_t v);
uint8_t looper_assign_voice(void);
uint8_t looper_assign_sel(void);
const char *looper_assign_voice_name(void);
const char *looper_assign_item_tag(uint8_t i);
const char *looper_assign_item_name(uint8_t i);

/** True while AUX2 hold has M0 editing the tempo. */
bool looper_is_bpm_edit(void);

/** Swing in percent (looper_swing.h). C# and D# step it, except in the sound
 *  menu; the title and those keys' lights show it for a moment, and all the
 *  time AUX2 hold has the tempo open. */
uint8_t looper_get_swing(void);
bool looper_swing_is_shown(void);

/** Harness hook: enter/leave the BPM editor without a button press. */
void looper_debug_bpm_edit(bool on);

/** Play/stop transport. */
void looper_handle_aux3(void);

/** Queue an AUX button action from a non-UI task (console test hooks).
 *  1 = AUX1 sound menu, 2 = AUX2 preset tap, 3 = AUX3 play/pause. */
void looper_request_aux(uint8_t which);

/** Queue a voice toggle from a non-UI task (console test hook). */
void looper_request_sim_voice(uint8_t voice_idx);

/** Cycle BPM to the next preset: 60→80→100→120→140→160→180→60 */
void looper_cycle_bpm(void);

/** Toggle voice on current step (called from AUX or keyboard). */
void looper_toggle_voice(uint8_t voice_idx);

/** Reassign voice to next drum sound (FN + key). */
void looper_reassign_voice(uint8_t voice_idx);

/** Handle keyboard note on/off in looper mode. */
void looper_handle_note(uint8_t midi_note, bool on);

bool looper_is_playing(void);
/** A MIDI host started, continued or stopped (receive task; see midi_clock.c). */
void looper_midi_transport(mclk_act_t act);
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

/** A value of the editor's Drum Looper page (MD7_LOOPER_*), and setting one
 *  already in range.  A value the player has in hand, or that can't be used,
 *  stays as it was.  App task, and only while the mode is showing. */
int16_t looper_host_get(uint8_t id);
void looper_host_set(uint8_t id, int16_t value);

/** The card changed: forget the loaded sample banks. */
void looper_card_changed(void);

#ifdef __cplusplus
}
#endif
