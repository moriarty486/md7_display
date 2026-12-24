/*
 * mode_sequencer.h — 4-track sequencer (redesign)
 *
 * Four tracks play at the same time; each has its own loop length
 * (1..99 bars) and its own track head (M1).  A track is one of:
 *   NOTES   — one factory patch for the whole track + octave shift
 *   SAMPLER — per-key sound: user WAV slot (258-359) or built-in drum
 *
 * Controls:
 *   M0  — left 180°: select track (4 zones); right 180°: select FX
 *         parameter (ATK/LPF/HPF/PITCH/REL/PAN, 6 zones), 24 detents.
 *   M1  — track head: one detent per step.  Driven by the 16th-note
 *         grid (step = one 16th note at the master BPM); can be nudged
 *         at any time.  STOP = edit cursor, PLAY/REC = playhead.
 *   Keys— play the selected track live; in REC they are recorded into
 *         the selected track's loop; in STOP they toggle events at the
 *         cursor step.
 *   AUX1 tap = mute/unmute selected track · double-tap = FX popup ·
 *        hold = clear selected track
 *   AUX2 tap  = PLAY/STOP toggle · double-tap = Track Settings popup
 *   AUX3 tap  = REC toggle · double-tap = Master Settings popup ·
 *        hold = clear all tracks
 *
 * Popups: M0 selects the item, M1 adjusts the value.  FX popup:
 * M0 selects ATK/LPF/HPF/PITCH/REL/PAN, M1 changes the value.
 */
#pragma once

#include "midi_clock_map.h"
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SEQ_TRACKS       4
#define SEQ_KEYS         13      /* C4..B4 + C-HIGH */
#define SEQ_FX_COUNT     6       /* ATK, LPF, HPF, PITCH, REL, PAN */
#define SEQ_BARS_MAX     99
#define SEQ_TS_COUNT     18      /* 1-3/2, 1-6/4, 1-9/8 */

/* FX parameter indexes (M0 FX half order) */
#define SEQ_FX_ATK    0
#define SEQ_FX_LPF    1
#define SEQ_FX_HPF    2
#define SEQ_FX_PITCH  3
#define SEQ_FX_REL    4
#define SEQ_FX_PAN    5

typedef enum {
    SEQ_TRANSPORT_STOP = 0,
    SEQ_TRANSPORT_PLAY,
    SEQ_TRANSPORT_REC
} seq_transport_t;

typedef enum {
    SEQ_POPUP_NONE = 0,
    SEQ_POPUP_FX,       /* M0 = FX type, M1 = value */
    SEQ_POPUP_TRACK,    /* M0 = item, M1 = value (incl. KEYS assignment) */
    SEQ_POPUP_MASTER    /* M0 = item, M1 = value */
} seq_popup_t;

/* ── Lifecycle ── */
void seq_mode_enter(void);
void seq_mode_exit(void);

/* ── Event inputs ── */
void seq_update_notches(uint8_t m0_notch, uint8_t m1_notch);
void seq_on_beat_pulse(uint8_t step, uint8_t total_steps);
/** A MIDI host started, continued or stopped (receive task; see midi_clock.c). */
void seq_midi_transport(mclk_act_t act);
void seq_key_event(uint8_t note, uint8_t velocity, bool on);
void seq_aux1_press(void);
void seq_aux2_press(void);
void seq_aux3_press(void);
void seq_poll(void);
void seq_request_motor_resync(void);

/* ── UI getters: transport / master ── */
seq_transport_t seq_get_transport(void);
/** REC pressed, waiting for the first key press to start the take. */
bool     seq_rec_is_armed(void);
uint16_t seq_get_bpm(void);
uint8_t  seq_get_ts_index(void);
void     seq_get_ts_str(char *buf, size_t n);
bool     seq_sampling_is_free(void);

/* ── UI getters: M0 selection ── */
uint8_t  seq_get_selected_track(void);
uint8_t  seq_get_selected_fx(void);
bool     seq_m0_in_fx_zone(void);

/* ── UI getters: popups ── */
seq_popup_t seq_get_popup(void);
uint8_t  seq_get_popup_item(void);
const char *seq_fx_name(uint8_t fx);
uint8_t  seq_get_fx_value(uint8_t track, uint8_t fx);
int8_t   seq_get_fx_pitch_semi(uint8_t track);
/** Sampler KEYS sub-mode: currently selected key (0..12) or -1. */
int8_t   seq_get_assign_key(void);
void     seq_get_key_sound_name(uint8_t track, uint8_t key, char *buf,
                                size_t n);
/** Long form for the settings popup: number *and* name, e.g. "WAV 270 bd_808". */
void     seq_get_key_sound_desc(uint8_t track, uint8_t key, char *buf,
                                size_t n);

/* ── UI getters: tracks ── */
uint8_t  seq_get_track_type(uint8_t track);      /* SEQ_TRACK_NOTES/SAMPLER */
/** What the track actually plays, for the N/S/D letter on the page: a NOTES
 *  track, a WAV-slot sampler, or a drum kit (a sampler whose keys hold drum
 *  samples only). */
typedef enum {
    SEQ_TRACK_KIND_NOTES = 0,
    SEQ_TRACK_KIND_SAMPLER,
    SEQ_TRACK_KIND_DRUM,
} seq_track_kind_t;
seq_track_kind_t seq_get_track_kind(uint8_t track);
/** A track's colour, and its brighter "under the head" variant.  These are
 *  the Drum Looper's voice-bank hues for voices 1..4, so the page, the
 *  WS2812s and the loop grid all speak the same colour language. */
uint32_t seq_get_track_colour(uint8_t track);
uint32_t seq_get_track_highlight(uint8_t track);
uint8_t  seq_get_track_bars(uint8_t track);
int8_t   seq_get_track_octave(uint8_t track);
uint16_t seq_get_track_patch(uint8_t track);
uint8_t  seq_get_track_volume(uint8_t track);   /* 0..127 */
bool     seq_track_is_muted(uint8_t track);
/** Mute/unmute a track: its Board C mixer bus is forced to zero gain (so a
 *  ringing note stops at once) and the fader value is kept for unmute. */
void     seq_track_set_mute(uint8_t track, bool muted);
void     seq_toggle_track_mute(uint8_t track);
uint8_t  seq_get_kit_count(uint8_t track);
uint16_t seq_get_track_head(uint8_t track);      /* current step in loop */
uint16_t seq_get_track_loop_steps(uint8_t track);
void     seq_get_track_desc(uint8_t track, char *buf, size_t n);
/** 0..3 activity level of a loop step (aggregated for the mini grid). */
uint8_t  seq_track_step_activity(uint8_t track, uint16_t step);
bool     seq_track_step_red(uint8_t track, uint16_t step);
/** Format the events at the selected track's head, e.g. "E4 G4" / "KICK". */
void     seq_format_step_info(char *buf, size_t n);
/** Keys stored on the step under each track's head, as bit k = key k (0..12).
 *  `all_tracks` unions every track's head step (they play together); false
 *  returns the selected track's keys only.  Keys of muted tracks come back in
 *  `muted` instead of `active`.  Drives the key LEDs. */
void seq_head_key_masks(bool all_tracks, uint16_t *active, uint16_t *muted);

/* ── Debug helpers (USB console) ── */
void seq_debug_dump_pattern(void);
void seq_debug_log_pulses(uint8_t count);
void seq_debug_log_notches(uint8_t count);
void seq_debug_log_events(uint8_t count);
void seq_debug_inject_m1(int m1_notch);
void seq_debug_inject_m0(int m0_notch);
void seq_debug_notch(int value, bool relative);
void seq_debug_m0_notch(int value, bool relative);
void seq_debug_cycle_bars(void);
void seq_debug_set_bars(int bars);
void seq_debug_set_volume(uint8_t track, uint8_t volume);
void seq_debug_dump_tracks(void);
void seq_debug_clear_all(void);
void seq_debug_set_key(uint8_t key_idx);
/** Open a settings popup the way the AUX double-tap does (0 = none,
 *  1 = FX, 2 = track, 3 = master).  Bench hook: the popups cannot be
 *  reached from the console otherwise. */
void seq_debug_open_popup(uint8_t which);

/** The card changed: forget the loaded sample banks. */
void seq_card_changed(void);

#ifdef __cplusplus
}
#endif
