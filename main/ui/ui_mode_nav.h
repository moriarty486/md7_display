/*
 * ui_mode_nav.h — Fn mode-navigation overlay (Board A)
 *
 * Hold Fn → overlay lists all 7 synth modes.
 * M0 disc (Board B) traverses the list; releasing Fn jumps to
 * the highlighted mode.
 */
#pragma once

#include "core/synthesizer_app.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Create the overlay UI objects under the given parent (called with LVGL lock held). */
void mode_nav_page_create(lv_obj_t *parent);

/** Show the overlay with the given mode highlighted. */
void mode_nav_open(synth_mode_t initial);

/** Hide the overlay. */
void mode_nav_close(void);

/** True while the overlay is visible (Fn held). */
bool mode_nav_is_active(void);

/** Currently highlighted mode. */
synth_mode_t mode_nav_get_selection(void);

/** Move the highlight by ±1 with wrap-around. */
void mode_nav_step(int8_t dir);

/** Set the highlighted mode directly (absolute M0 notch mapping). */
void mode_nav_set_selection(synth_mode_t mode);

typedef enum {
	NAV_VOLUME_SPK = 0,
	NAV_VOLUME_HP,
	NAV_VOLUME_USB,
} nav_volume_kind_t;

/** Update the right-side volume display for the active output. */
void mode_nav_update_volume(uint8_t vol, nav_volume_kind_t kind);

/** Show "—" for modes without a dedicated volume (Sequencer / Settings). */
void mode_nav_update_volume_none(void);

#ifdef __cplusplus
}
#endif
