/*
 * mode_chord.h — Chord mode handler (extracted from synthesizer_app.c)
 *
 * Motor 0 selects chord quality; Motor 1 selects octave shift.
 * Piano keys trigger the selected chord.
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ── Shared state (LVGL label used by sampler too) ─ */
extern lv_obj_t *s_chord_label;
extern bool      s_chord_active;

/* ── Public API ────────────────────────────────── */

/** Motor notch handler — update quality + octave from knob positions. */
void chord_update_notches(uint8_t m0_notch, uint8_t m1_notch);

/** Trigger chord playback on key press. */
void chord_note_on(uint8_t note, uint8_t velocity);

/** Stop chord on key release. */
void chord_note_off(void);

#ifdef __cplusplus
}
#endif
