/*
 * ui_mic.h — USB mic recorder page (Beat & Sampler · FX loader AUX3)
 *
 * Layout mirrors the Figma mock "FX Loader — USB mic record" (node 6:76):
 *   teal title "USB MIC -> #slot" · REC dot + state · big MM:SS timer
 *   "/ 0:30 max" · take file name · 24-segment level meter (teal = level,
 *   amber = peak hold) · input/assign hints · action row.
 *
 * Pure view — all state lives in mode_beat_sampler.c.
 */
#pragma once

#include "lvgl.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Create the page under `parent` (called once from create_ui). */
void mic_page_create(lv_obj_t *parent);

/** Prepare the header for a target slot before the first update(). */
void mic_page_show(uint16_t slot);

/** Repaint from a status snapshot (takes the LVGL lock itself).
 *  state/level/peak/secs/name come from sound_comm_poll_mic(). */
void mic_page_update(uint8_t state, uint8_t level, uint8_t peak,
                     uint16_t secs, const char *name, uint16_t slot);

/** Show the USB mic input gain (0-100) on the input line (M1 knob). */
void mic_page_set_volume(uint8_t vol);

#ifdef __cplusplus
}
#endif
