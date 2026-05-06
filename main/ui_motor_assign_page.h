/*
 * ui_motor_assign_page.h — Motor Channel Assignment Page
 */
#pragma once
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Create the motor‑assignment page with:
 *   - two dropdowns (sound‑engine layers → motor 0/1)
 *   - motor test buttons (vibrate each motor)
 *   - torque‑limit sliders per motor
 *   - back button to main screen
 */
lv_obj_t *ui_motor_assign_page_create(lv_obj_t *screen);

#ifdef __cplusplus
}
#endif