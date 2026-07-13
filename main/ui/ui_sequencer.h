/*
 * ui_sequencer.h — Drum Sequencer LVGL page
 */
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Create the sequencer page under `parent`. */
void sequencer_page_create(lv_obj_t *parent);

/** Refresh the sequencer display with current pattern state. */
void sequencer_page_refresh(void);

/** Called when the sequencer page is shown — forces a full grid repaint. */
void sequencer_page_enter(void);

/** Request a deferred refresh (safe from any task/stack). */
void sequencer_request_refresh(void);

/** Call from main loop: process deferred refresh if requested. */
void sequencer_process_deferred(void);

#ifdef __cplusplus
}
#endif
