/*
 * mode_sfx.h — Sound FX browser (global AUX2 overlay)
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

/* Slot model: 258 playable patches + reserved slots up to 360
 * (M0 has 360 detents — one per degree, future user-defined FX). */
#define SFX_NUM_FX     258
#define SFX_NUM_SLOTS  360

/* M0 is a 36-detent knob and each click steps exactly one slot.  Also used
 * by the browser UI to convert the continuous angle into a list offset, so
 * the row block follows the knob instead of only moving per click. */
#define SFX_M0_CLICK_DETENTS  36

#ifdef __cplusplus
extern "C" {
#endif

/** Enter SFX browser mode — save previous state, switch M0 to free spin. */
void sfx_mode_enter(void);

/** Enter SFX browser in PASSIVE mode (Beat & Sampler slot views):
 *  the disc still browses slots, but scrolling never pushes the patch to
 *  Board C and exit applies/persists nothing. */
void sfx_mode_enter_passive(void);

/** Exit SFX browser — restore previous mode, apply selected FX. */
void sfx_mode_exit(void);

/** Jump the selection to `slot` (0..359) — used by the Beat & Sampler
 *  loader / assign views to start on a useful slot.  Moves M0 onto the
 *  slot angle (1 slot = 1°) and re-baselines the tracker. */
void sfx_mode_set_fx(uint16_t slot);

/** Restrict the browsable slot range (the B&S FX loader sets this to
 *  the user slots 258..359 — factory patches can't be changed there).
 *  Reset to the full range by every sfx_mode_enter(). */
void sfx_mode_set_slot_range(uint16_t min_slot, uint16_t max_slot);

/** Current browsable slot range (for the UI row rendering). */
void sfx_mode_get_slot_range(uint16_t *min_slot, uint16_t *max_slot);

/** Poll M0 angle for browsing — call from main loop. */
void sfx_mode_poll(void);

/** Returns true if SFX browser is currently active. */
bool sfx_mode_is_active(void);

/** Replay SFX motor configuration and rebaseline on the next fresh status. */
void sfx_mode_restore_motor_state(void);

/** Get the currently selected FX ID (0-257). */
uint16_t sfx_get_current_fx(void);

/** Record a patch chosen elsewhere (MIDI), so the browser opens on it and
 *  sfx_save_to_nvs() keeps it.  Sends nothing to Board C. */
void sfx_set_current_fx(uint16_t slot);

/** Get the patch name for a given FX ID. */
const char *sfx_get_patch_name(uint16_t fx_id);

/* ── Pitch tune view (freeplay SFX page, user slots 258..359) ── */

/** True while the pitch-tune view is open. */
bool sfx_tune_is_active(void);

/** AUX3 handler: opens the tune view for the browsed user slot (no-op
 *  for factory patches); toggles SEMI <-> FINE while the view is open. */
void sfx_tune_handle_aux3(void);

/** AUX1 handler (view open): save the tune to Board C (load_info.json). */
void sfx_tune_handle_aux1(void);

/** AUX2 handler (view open): back to the patch browser. */
void sfx_tune_handle_aux2(void);

/** Load persisted FX from NVS (call at boot). */
void sfx_load_from_nvs(void);

/** Save current FX to NVS (call on exit). */
void sfx_save_to_nvs(void);

#ifdef __cplusplus
}
#endif
