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

/** Get the patch name for a given FX ID. */
const char *sfx_get_patch_name(uint16_t fx_id);

/** Load persisted FX from NVS (call at boot). */
void sfx_load_from_nvs(void);

/** Save current FX to NVS (call on exit). */
void sfx_save_to_nvs(void);

#ifdef __cplusplus
}
#endif
