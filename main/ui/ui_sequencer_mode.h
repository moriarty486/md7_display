/*
 * ui_sequencer_mode.h — Sequencer page (Figma "Sequencer UI" layout)
 *
 * Visual design (428×142):
 *   Header  — SEQUENCER title, PLAY/STOP chip, M0-role chip,
 *             "BAR n BEAT n STEP n", BPM
 *   Step map — 16 mini squares, brightness = step activity
 *   Grid    — NOTE row (teal) + DRUM row (amber), 16 step cells,
 *             white 2px border = playhead (cyan when stopped)
 *   Footer  — "S9: E4 G4 B4" + "LEN 1 BAR"
 *   Hint    — control legend
 */
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Create the Sequencer page under `parent`. */
void sequencer_mode_page_create(lv_obj_t *parent);

/** Request a repaint from any task (flag only — painted by
 *  seq_page_process_deferred() inside the app poll task). */
void seq_page_request_refresh(void);

/** Refresh health for the `rf` console hook (any output may be NULL). */
void seq_ui_stats(uint32_t *calls, uint32_t *deferrals, uint32_t *max_gap_ms,
                  uint32_t *busy_ms, bool reset);
/** Microseconds spent in hdr/rows/strips/readout/popups since the last reset. */
void seq_ui_section_stats(uint32_t (*sec_us)[5]);

/** Try-lock paint; keeps the request pending if LVGL is busy. */
void seq_page_process_deferred(void);

#ifdef __cplusplus
}
#endif
