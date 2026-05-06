/*
 * ui_main_screen.h — Main Keyboard & Motor Dashboard Screen
 */
#pragma once
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Create the main screen on the given LVGL display.
 *  This screen shows:
 *   - status bar (I²C link + battery)
 *   - motor gauges (0 & 1) with torque/speed readouts
 *   - preset quick‑select strip
 *   - navigation buttons to Effects / Motor / Settings pages
 */
lv_obj_t *ui_main_screen_create(lv_obj_t *screen);

/** Refresh live data on the main screen.
 *  Called from a periodic LVGL timer (~100 ms). */
void ui_main_screen_refresh(void);

#ifdef __cplusplus
}
#endif