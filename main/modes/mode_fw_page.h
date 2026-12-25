/*
 * mode_fw_page.h — Board firmware versions (Settings → Firmware)
 *
 * A read-only page, opened from its own row in the Settings menu next to
 * Diagnostics.  Three large colored tiles show the build id of all three
 * boards in big text:
 *
 *   BOARD A  1.0.0    dark green — this board, compile-time
 *   BOARD B  1.0.0    yellow     — CMD_FW_VERSION over the motor link
 *   BOARD C  1.0.0    blue       — CMD_FW_VERSION over the sound link
 *
 * A board that stops answering shows "---" in its tile, so a reflashed or
 * unplugged board is visible rather than silently stale.  While the page is
 * open, B and C are polled every 1 s so versions update live; polling stops
 * on exit.  The two WS2812 LEDs flanking AUX2 softly alternate white while
 * this page is open as the back cue.
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

struct _lv_obj_t;

/** Create the page UI under the given parent (called once from create_ui). */
void fw_page_create(struct _lv_obj_t *parent);

/** Open from Settings: shows the page and starts 1 s live B/C polling. */
void fw_page_open(void);

/** Close and return to the Settings page. */
void fw_page_close(void);

/** True while the page is up — the app routes buttons here instead of the
 *  mode actions, like it does for the diagnostics page. */
bool fw_page_is_active(void);

/** Button levels while the page is open.  AUX2 (and Fn) go back. */
void fw_page_update_buttons(bool fn, bool aux1, bool aux2, bool aux3);

/** 10 ms periodic service — collect replies and re-poll every 1 s while open. */
void fw_page_tick(void);

#ifdef __cplusplus
}
#endif
