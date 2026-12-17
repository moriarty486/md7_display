/*
 * mode_settings.h — Settings mode (motor-driven menu navigation)
 * Extracted from synthesizer_app.c
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef SETTINGS_ITEM_COUNT
#define SETTINGS_ITEM_COUNT 7
#endif

/* ── Shared state (extern for synthesizer_app.c + board_led.c) ── */
extern int   s_settings_cursor;
extern bool  s_calibration_active;
extern uint8_t s_setting_brightness;

/* ── UI objects set by create_ui ──────────────── */
extern struct _lv_obj_t *s_settings_labels[SETTINGS_ITEM_COUNT];
extern struct _lv_obj_t *s_settings_title;

/* ── Public API ─────────────────────────────────── */

/** Create settings page UI objects under the given parent. */
void settings_page_create(struct _lv_obj_t *parent);

/** Enter settings mode — initialise state from NVS. */
void settings_mode_enter(void);

/** Refresh the settings UI display. */
void settings_refresh_ui(void);

/** A setting was changed from outside this page: repaint it, and move M1
 *  onto the new LED brightness if that row is selected. */
void settings_value_changed(bool led);

/** Motor notch handler (M0=select item, M1=change value). */
void settings_update_notches(uint8_t m0_notch, uint8_t m1_notch);

/** Handle Fn short press in settings mode.
 *  Returns true if the event was consumed (don't cycle modes). */
bool settings_handle_fn_short_press(void);

/** Handle C_HIGH key in settings mode (start calibration). */
void settings_handle_c_high(void);

/** Handle C# piano key in settings mode (alias for the row action). */
void settings_handle_c_sharp(void);

/** Handle AUX1 — the page's one action button: toggles a switch row or opens
 *  the highlighted sub-page (Disc Notch Zero / Diagnostics / Firmware). */
void settings_handle_aux1(void);

/** Returns true if calibration is currently active. */
bool settings_is_calibrating(void);

#ifdef __cplusplus
}
#endif
