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

/** Live M0 disc angle (degrees, 0..360), called ~50 Hz from the octave-poll
 *  task so the selection bar can glide with the disc between detents. */
void settings_track_angle(float m0_deg);

/** Handle Fn short press in settings mode.
 *  Returns true if the event was consumed (don't cycle modes). */
bool settings_handle_fn_short_press(void);

/** Handle C_HIGH key in settings mode (start calibration). */
void settings_handle_c_high(void);

/** Handle C# piano key in settings mode (alias for the row action). */
void settings_handle_c_sharp(void);

/** Handle AUX1 — the page's one action button: toggles a switch row or opens
 *  the highlighted sub-page (Set Disc Zero Point / Diagnostics / Firmware /
 *  Developer).  Inside the Developer sub-page it changes the highlighted
 *  row's value. */
void settings_handle_aux1(void);

/** Returns true if calibration is currently active. */
bool settings_is_calibrating(void);

/** Console harness query (`sx?`): log cursor / bar state. */
void settings_debug_dump(void);

/* ── Developer sub-page (Settings → Developer) ────
 * Two rows: MIDI Clock and Debug Mode ON/OFF.  Debug Mode OFF leaves the
 * Power In port as USB MIDI (MIDI hosts and the MD-7 editor see the device);
 * ON stops USB MIDI so Board A's USB-Serial-JTAG console (COM port) stays
 * visible for VS Code and the web updater. */

/** True while the Developer sub-page is open. */
bool settings_developer_is_active(void);

/** Open the Developer sub-page (two rows, M0 gets two detents). */
void settings_developer_open(void);

/** Close the Developer sub-page and park M0 back on the Developer row. */
void settings_developer_close(void);

/** True while the Developer page's M0 snap is still moving the disc. */
bool settings_developer_snap_active(void);

/** Button routing while the Developer sub-page is open (called from
 *  btn_gpio_poll): AUX1 changes the highlighted value, AUX2 or Fn goes back. */
void settings_developer_update_buttons(bool fn, bool aux1, bool aux2,
                                       bool aux3);

/** 10 ms service — refreshes the MIDI Clock value when an external clock
 *  locks, drops or changes tempo. */
void settings_developer_tick(void);

#ifdef __cplusplus
}
#endif
