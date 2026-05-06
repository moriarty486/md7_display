/*
 * ui_effects_page.h — Sound Effects & Preset Selection Page
 */
#pragma once
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Create the effects page with:
 *   - preset selection grid
 *   - reverb / chorus / delay sliders
 *   - filter cutoff / resonance sliders
 *   - back button to main screen
 */
lv_obj_t *ui_effects_page_create(lv_obj_t *screen);

#ifdef __cplusplus
}
#endif