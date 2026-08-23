/*
 * ui_sfx.h — Sound FX browser UI overlay
 */
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Create the SFX browser page under `parent` (nav-style list rows +
 *  right-hand slot info column). */
void sfx_page_create(lv_obj_t *parent);

/** Repaint the list window for slot `fx_id` (0..359). */
void sfx_page_update(uint16_t fx_id, const char *name);

#ifdef __cplusplus
}
#endif
