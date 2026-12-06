/*
 * mode_fw_page.h — Board firmware versions (Settings → Firmware)
 *
 * A read-only page, opened from its own row in the Settings menu next to
 * Diagnostics.  Shows the build id of all three boards:
 *
 *   Board A Firmware ver: 1.0.0     (this board, compile-time)
 *   Board B Firmware ver: 1.0.0     (CMD_FW_VERSION over the motor link)
 *   Board C Firmware ver: 1.0.0     (CMD_FW_VERSION over the sound link)
 *
 * A board that does not answer shows "---", so a reflashed or unplugged board
 * is visible rather than silently stale.  Opening the page re-asks.
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

struct _lv_obj_t;

/** Create the page UI under the given parent (called once from create_ui). */
void fw_page_create(struct _lv_obj_t *parent);

/** Open from Settings: shows the page and asks Board B/C for their builds. */
void fw_page_open(void);

/** Close and return to the Settings page. */
void fw_page_close(void);

/** True while the page is up — the app routes buttons here instead of the
 *  mode actions, like it does for the diagnostics page. */
bool fw_page_is_active(void);

/** Button levels while the page is open.  AUX2 (and Fn) go back. */
void fw_page_update_buttons(bool fn, bool aux1, bool aux2, bool aux3);

/** 10 ms periodic service — poll the replies and retry until both answer. */
void fw_page_tick(void);

#ifdef __cplusplus
}
#endif
