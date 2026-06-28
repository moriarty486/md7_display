/*
 * ui_sfx.h — Sound FX browser UI overlay
 */
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Create the SFX browser page under `parent`. */
void sfx_page_create(lv_obj_t *parent);

/** Update the SFX browser display with the current FX name. */
void sfx_page_update(uint16_t fx_id, const char *name);

#ifdef __cplusplus
}
#endif
