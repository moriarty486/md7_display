/*
 * ui_mode_nav.h — Fn mode-navigation overlay (Board A)
 *
 * Hold Fn → overlay lists the menu modes (see s_nav_modes[] in the .c).
 * M0 disc (Board B) traverses the list; releasing Fn jumps to
 * the highlighted mode.  Modes left out of that list are unreachable
 * from the menu even though they keep their enum value.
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

/** Move the highlight by ±1 menu entry with wrap-around. */
void mode_nav_step(int8_t dir);

/** Number of entries actually shown in the menu. */
uint8_t mode_nav_visible_count(void);

/** Mode shown at menu position 0..mode_nav_visible_count()-1. */
synth_mode_t mode_nav_mode_at(uint8_t index);

/** Menu position of a mode, or -1 when the mode is hidden from the menu. */
int8_t mode_nav_index_of(synth_mode_t mode);

/** Live M0 angle (degrees, 0..360) — the selection bar follows the disc
 *  continuously, snapped to a detent or not.  Call from the poll task. */
void mode_nav_track_angle(float m0_deg);

/* Live M1 disc angle (degrees, 0..360) for the volume needle.  Ignored while
 * the highlighted mode has no volume, so the needle stays parked. */
void mode_nav_track_volume_angle(float m1_deg);

/** Harness hook: log the next `samples` selection-bar tracking updates. */
void mode_nav_debug_glide(uint16_t samples);

/** Harness hook: log the next `samples` needle ticks (interval + angle). */
void mode_nav_debug_needle(uint16_t samples);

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
