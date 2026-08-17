/*
 * ui_chord_mode.h — Chord mode UI (individual file, not shared with Free Play)
 *
 * Contains the patch chip (same design as Free Play's engine chip) and the
 * centered chord display.  Chord mode no longer touches Free Play objects.
 */
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Create chord UI (patch chip + chord display) under the page.
 *  Called once from synthesizer_app create_ui with the PAGE_MAIN container. */
void chord_ui_create(lv_obj_t *parent);

/** Show chord UI (mode entered) — refreshes the patch chip from the
 *  current patch state and hides Free Play's shared chip/octave label. */
void chord_ui_enter(void);

/** Hide chord UI (mode exited) — restores Free Play's shared objects. */
void chord_ui_exit(void);

/** Update the centered chord display text (e.g. "Cmaj C5"). */
void chord_ui_set_chord_text(const char *text);

#ifdef __cplusplus
}
#endif
