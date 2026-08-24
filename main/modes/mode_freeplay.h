/*
 * mode_freeplay.h — Free Play mode handler (extracted from synthesizer_app.c)
 *
 * M0 tracks pressed notes (auto-positioning + cycling).
 * M1 provides expression control (bend/mod/filter/resonance).
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stdatomic.h>
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ── Shared state (extern for synthesizer_app.c + motor_comm.c) ─ */
extern atomic_bool s_m0_manual_override;
extern int   s_held_note_count;
extern int64_t s_last_cycle_us;
extern int64_t s_m0_cycle_dwell_us;
extern int   s_m0_cycle_idx;
extern lv_obj_t *s_fp_engine_label;
extern lv_obj_t *s_fp_octave_label;
extern lv_obj_t *s_fp_pitch_label;

/* ── Public API ────────────────────────────────── */

/** Send current patch to Board C if changed, update display. */
void freeplay_update(float m0_deg, float m1_deg, int8_t octave);

/** M0 cycling timer check (called from octave poll task). */
void freeplay_cycle_tick(void);

/** Record a key press for M0 tracking + send immediate SET_ANGLE. */
void freeplay_note_on(uint8_t note, int8_t octave);

/** Record a key release for M0 tracking. */
void freeplay_note_off(uint8_t idx);

/** Browse to next patch (AUX2 button). */
void freeplay_patch_next(void);

/** Browse to previous patch. */
void freeplay_patch_prev(void);

/** Get current patch index. */
uint16_t freeplay_get_current_patch(void);

/** Get current patch name string. */
const char *freeplay_get_patch_name(void);

/** Set the current patch index (sync from SFX browser / NVS). */
void freeplay_set_patch(uint16_t fx_id);

/** Cycle M1 expression role (AUX3 button). */
void m1_cycle_role(void);

/** Replay active Free Play motor overrides after Board B reconnects. */
void freeplay_restore_motor_state(void);

/* ── UI lifecycle (vibrant Free Play decoration) ── */

/** Create Free Play UI objects under the page (called with LVGL lock held). */
void freeplay_ui_create(lv_obj_t *parent);

/** Show Free Play UI (mode entered). */
void freeplay_ui_enter(void);

/** Hide Free Play UI (mode exited). */
void freeplay_ui_exit(void);

/** Hide/show Free Play's always-visible shared objects (patch chip +
 *  octave label) so other modes sharing PAGE_MAIN can own the space. */
void freeplay_ui_hide_shared(bool hidden);

#ifdef __cplusplus
}
#endif
