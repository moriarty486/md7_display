/*
 * mode_sequencer.h — Sequencer mode (1-bar core, Figma "Sequencer UI")
 *
 * Controls (per locked design):
 *   M0  = depends on ROLE, cycled by C-HIGH tap:
 *           OCTAVE  — 5-detent octave knob (2..6, default 4)
 *           SAMPLE  — scrolls user WAV slots 258-359 (patch sampler)
 *           DRUM    — idle (free spin); white keys = GM drum kit
 *   M1  = playhead (16 detents).  Playing: driven by Board C beat
 *         pulses (one step per pulse, motor moved to the step angle).
 *         Stopped: notches scrub the cursor.
 *   Keys= current role's instrument; while REC, notes are captured
 *         quantized to the 16th-note grid, held length = note length.
 *   AUX1 tap    = play / stop (start waits for the next pulse on the
 *                 cursor step — on-grid entry)
 *   AUX1 hold   = BPM +20 (60..240 wrap)
 *   AUX3 tap    = REC toggle (starting REC while stopped also starts
 *                 the transport)
 *   AUX3 hold   = clear song (wipe all steps)
 *   AUX2        = global SFX patch picker (handled in synthesizer_app)
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Steps per bar (v1 = one bar) */
#define SEQ_STEPS        16

/* M0 role (tapped through with C-HIGH) */
typedef enum {
    SEQ_ROLE_OCTAVE = 0,   /* M0 = octave 2-6, keys = current synth patch   */
    SEQ_ROLE_SAMPLE = 1,   /* M0 = scroll user WAV slots, keys = that sample */
    SEQ_ROLE_DRUM   = 2,   /* M0 idle, white keys = GM drum kit              */
    SEQ_ROLE_COUNT
} seq_role_t;

/* ── Lifecycle ── */
void seq_mode_enter(void);
void seq_mode_exit(void);

/* ── Event inputs ── */
void seq_update_notches(uint8_t m0_notch, uint8_t m1_notch);
void seq_on_beat_pulse(uint8_t step, uint8_t total_steps);
void seq_key_event(uint8_t note, uint8_t velocity, bool on);
void seq_cycle_role(void);        /* C-HIGH tap */
void seq_aux1_press(void);        /* AUX1 press edge (hold detected inside) */
void seq_aux3_press(void);        /* AUX3 press edge */
void seq_poll(void);              /* called from the app poll task (10 ms) */
void seq_request_motor_resync(void);  /* force M0 role re-apply (SFX exit) */

/* ── UI getters ── */
bool       seq_is_playing(void);
bool       seq_is_recording(void);
uint16_t   seq_get_bpm(void);
seq_role_t seq_get_role(void);
int16_t    seq_get_octave(void);
uint16_t   seq_get_sample_slot(void);
uint8_t    seq_get_step(void);        /* playhead (playing) or cursor (stopped) */
bool       seq_step_has_note(uint8_t step);
bool       seq_step_has_drum(uint8_t step);
uint8_t    seq_step_activity(uint8_t step);   /* 0..3 busy level for the step map */
/** Format the content of the current step, e.g. "E4 G4 B4" or "KICK". */
void       seq_format_step_info(char *buf, size_t n);

#ifdef __cplusplus
}
#endif
