/*
 * ui_beat_sampler.h — Beat & Sampler page: 13-key kit map
 *
 * Pure view — all state lives in mode_beat_sampler.c.  The mode fills a
 * beat_sampler_view_t and calls beat_sampler_page_update().
 */
#pragma once

#include "lvgl.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 13 playable inputs: 12 piano keys C4..B4 + the C-HIGH button (C5,
 * MIDI 72).  Keep in sync with the motor-table detent count (13) in
 * motor_table.h! */
#define BS_KEY_COUNT 13

#define BS_SLOT_EMPTY 0xFFFF   /* no FX slot assigned to this key */

typedef struct {
    uint16_t slot[BS_KEY_COUNT];  /* FX slot 0..359, BS_SLOT_EMPTY = none */
    const char *label[BS_KEY_COUNT]; /* short pad text: file name / #slot / — */
    uint8_t  cursor;              /* key index 0..12 (0 = C4) */
    int8_t   octave;              /* -2..+2 (M1) */
    const char *name;             /* long name of the cursor key's slot */
    const char *fmt;              /* "44.1k STEREO 0.28s" | "-" (no info) */
    bool     fmt_trimmed;         /* amber when a trim range is active */
} beat_sampler_view_t;

/** Create the Beat & Sampler page under `parent` (called once from create_ui). */
void beat_sampler_page_create(lv_obj_t *parent);

/** Repaint the page from a view snapshot (takes the LVGL lock itself). */
void beat_sampler_page_update(const beat_sampler_view_t *view);

#ifdef __cplusplus
}
#endif
