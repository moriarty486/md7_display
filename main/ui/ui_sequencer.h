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

#ifdef __cplusplus
}
#endif
