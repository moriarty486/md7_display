/*
 * ui_chord_mode.h — Chord mode UI (individual file, not shared with Free Play)
 *
 * Contains the patch chip (same design as Free Play's engine chip), the
 * chord name display, the accidental indicator (C_HIGH) and the five
 * black-key status chips.  Chord mode no longer touches Free Play objects.
 */
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Create chord UI under the page.
 *  Called once from synthesizer_app create_ui with the PAGE_MAIN container. */
void chord_ui_create(lv_obj_t *parent);

/** Show chord UI (mode entered) — refreshes the patch chip from the
 *  current patch state and hides Free Play's shared chip/octave label. */
void chord_ui_enter(void);

/** Hide chord UI (mode exited) — restores Free Play's shared objects. */
void chord_ui_exit(void);

/** Push the whole machine state to the screen:
 *  name    — chord symbol (e.g. "Gm7", "Dsus4", "Bdim")
 *  acc     — 0=Natural, 1=Sharp, 2=Flat (C_HIGH state)
 *  third   — 0=Maj, 1=Min          (C# key)
 *  seventh — 0=Off, 1=Dom7, 2=Maj7  (D# key)
 *  fifth   — 0=P5, 1=b5, 2=#5       (F# key)
 *  sus     — 0=Off, 1=Sus2, 2=Sus4  (G# key)
 *  ext     — 0=Off, 1=Add9, 2=#9    (A# key)
 *  m0_role — M0 role index (AUX1, bottom-left chip y=88..107)
 *  m1_role — M1 role index (AUX3, bottom-right chip y=88..107) */
void chord_ui_update(const char *name, uint8_t acc, uint8_t third,
                     uint8_t seventh, uint8_t fifth, uint8_t sus,
                     uint8_t ext, uint8_t m0_role, uint8_t m1_role);

#ifdef __cplusplus
}
#endif
