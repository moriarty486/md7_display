/*
 * mode_looper.h — Drum Sequencer (8-step × 4-voice grid)
 *
 * M0 = step select (notches 0-7)
 * M1 = drum voice select (Kick/Snare/CHH/OHH)
 * AUX1 = toggle step on/off
 * AUX3 = play/stop transport
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LOOPER_STEPS   8
#define LOOPER_VOICES  4

/* ── Drum voice MIDI notes ──────────────────── */
extern const uint8_t looper_drum_notes[LOOPER_VOICES];
extern const char *looper_drum_names[LOOPER_VOICES];

/* ── Public API ─────────────────────────────── */

/** Enter looper mode — initialise pattern, set motor modes. */
void looper_mode_enter(void);

/** Exit looper mode — stop transport, save pattern. */
void looper_mode_exit(void);

/** Motor notch handler. */
void looper_update_notches(uint8_t m0_notch, uint8_t m1_notch);

/** Handle AUX1 press (toggle current step). */
void looper_handle_aux1(void);

/** Handle AUX3 press (play/stop). */
void looper_handle_aux3(void);

/** Returns true if sequencer is playing. */
bool looper_is_playing(void);

/** Get current BPM (from M0 knob position or default). */
uint16_t looper_get_bpm(void);

/** Get pattern byte for a step (bitmask of voices). */
uint8_t looper_get_step(uint8_t step);

#ifdef __cplusplus
}
#endif
