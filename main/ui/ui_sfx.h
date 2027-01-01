/*
 * ui_sfx.h — Sound FX browser UI overlay
 *
 * One 360-slot browser with three views:
 *   PATCH  — Free Play FX selection (default)
 *   LOADER — Beat & Sampler FX loader (user slots show their WAV name)
 *   ASSIGN — Beat & Sampler "ASSIGN SLOT → <key>" picker (row markers)
 */
#pragma once

#include "lvgl.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SFX_VIEW_PATCH = 0,   /* Free Play patch browser (default)       */
    SFX_VIEW_LOADER,      /* Beat & Sampler FX loader                 */
    SFX_VIEW_ASSIGN,      /* Beat & Sampler slot → key assign picker  */
    SFX_VIEW_TUNE,        /* Free Play pitch tune (user slots 258+)   */
} sfx_view_t;

/** WAV name loaded in a user slot: "" = empty, NULL = slot has no
 *  WAV bank.  Only consulted outside SFX_VIEW_PATCH. */
typedef const char *(*sfx_slot_name_fn)(uint16_t slot);

/** Row marker for an assigned slot (e.g. "◀ C4"); NULL = no marker.
 *  Only consulted in SFX_VIEW_ASSIGN. */
typedef const char *(*sfx_slot_marker_fn)(uint16_t slot);

/** Create the SFX browser page under `parent` (nav-style list rows +
 *  right-hand slot info column). */
void sfx_page_create(lv_obj_t *parent);

/** Select the layout variant + header texts.  title/hint NULL = the
 *  PATCH-view defaults ("Sound FX" / "M0 select · AUX2 exit"). */
void sfx_page_set_view(sfx_view_t view, const char *title, const char *hint);

/** Update only the header hint without repainting the list window. */
void sfx_page_set_hint(const char *hint);

/** Right-column action lines ("AUX1 = LOAD FILE" …); NULL = hidden.
 *  Line 1 is accent-coloured when the current selection can take it. */
void sfx_page_set_actions(const char *a1, const char *a2, const char *a3);

/** Install the Beat & Sampler hooks (called at mode enter). */
void sfx_page_set_hooks(sfx_slot_name_fn name_fn, sfx_slot_marker_fn marker_fn);

/** Repaint the list window for slot `fx_id` (0..359). */
void sfx_page_update(uint16_t fx_id, const char *name);


/** Pitch-tune view contents (SFX_VIEW_TUNE): the active value big on the
 *  left + both values below + the slot's name in the right column. */
void sfx_page_set_tune(uint16_t slot, const char *name, int8_t semi,
                       int8_t cents, bool fine_active, bool have_values);

#ifdef __cplusplus
}
#endif
