/*
 * ui_components.h — Reusable LVGL UI Components
 */
#pragma once
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Create a nav-bar at the top of a page with a back button and title.
 *  Returns the container; 'back_cb' is called when back is pressed. */
lv_obj_t *ui_nav_bar_create(lv_obj_t *parent, const char *title,
                             lv_event_cb_t back_cb);

/** Create a status bar showing I²C link status + battery percentage.
 *  Returns the status bar object. Call ui_status_bar_update() to refresh. */
lv_obj_t *ui_status_bar_create(lv_obj_t *parent);
void ui_status_bar_update(lv_obj_t *bar, int battery_mv, int battery_pct);
void ui_status_bar_update_i2c(lv_obj_t *bar, bool motor_ok, bool audio_ok);

/** Create a labelled dropdown. Returns the dropdown object. */
lv_obj_t *ui_labelled_dropdown_create(lv_obj_t *parent, const char *label,
                                       const char *options);

/** Create a labelled slider (int 0–127). Returns the slider object. */
lv_obj_t *ui_labelled_slider_create(lv_obj_t *parent, const char *label,
                                     int32_t min, int32_t max);

/** Create a motor-angle gauge (arc + label). Returns the arc object. */
lv_obj_t *ui_motor_gauge_create(lv_obj_t *parent, const char *motor_label,
                                 lv_color_t color);

/** Create a simple on/off switch with label. */
lv_obj_t *ui_toggle_create(lv_obj_t *parent, const char *label);

/** Create a preset selection grid (3×4 buttons). Returns the container. */
lv_obj_t *ui_preset_grid_create(lv_obj_t *parent, lv_event_cb_t btn_cb);

#ifdef __cplusplus
}
#endif