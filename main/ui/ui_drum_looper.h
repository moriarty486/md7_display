/*
 * ui_drum_looper.h — Drum Sequencer LVGL page
 */
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Create the sequencer page under `parent`. */
void sequencer_page_create(lv_obj_t *parent);

/** Refresh the sequencer display with current pattern state.
 *  Returns false if the LVGL lock was busy — retry later. */
bool sequencer_page_refresh(void);

/** Called when the sequencer page is shown — forces a full grid repaint. */
void sequencer_page_enter(void);

/** Force full grid repaint (voice reassign, pattern change, etc.). */
void sequencer_force_full_refresh(void);

/** Repaint one step's cells after an edit away from the current step. */
void sequencer_column_refresh(uint8_t col);

/** Repaint only the AUX1 sound menu (cheap: it covers the grid). */
void sequencer_assign_refresh(void);

/** Request a deferred refresh (safe from any task/stack). */
void sequencer_request_refresh(void);

/** Call from main loop: process deferred refresh if requested. */
void sequencer_process_deferred(void);

#ifdef __cplusplus
}
#endif
