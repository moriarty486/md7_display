/*
 * ui_chord_mode.h — Chord mode UI (individual file, not shared with Free Play)
 *
 * 2026-09 redesign: patch chip (same design as Free Play's engine chip),
 * big latched-chord display, type/range chip, ARP and STRUM status chips,
 * and a hint line.  Owns its objects — nothing shared with mode_freeplay.c.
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

/* Chord machine state pushed to the screen (2026-09 redesign, rev 2). */
typedef struct {
    const char *chord_name;   /* e.g. "C#m" */
    const char *root_name;    /* "C#" — always shown */
    const char *type_name;    /* "MAJOR", "SUS", … */
    const char *range_text;   /* "C4-G5" — root octave → top-note octave */
    bool        range_high;   /* unused (kept for ABI calm) */
    bool        root_locked;  /* a key press has locked the root */
    bool        arp_on;
    uint16_t    arp_bpm;
    const char *arp_mode;     /* "UP", "DOWN", "UP-DN", "RND" */
    uint8_t     arp_notes;    /* notes cycling in the arp */
    bool        strum_on;
    uint8_t     strum_notes;  /* notes the strum plays (k) */
    uint8_t     strum_max;    /* notes in the range = detent count (N) */
    bool        auto_on;      /* AUX3 auto-strum active */

    /* Octave selector strip — M0 → right highlight, latched with C_HIGH */
    uint8_t     oct_low;      /* latched MIN octave (flash display) */
    uint8_t     oct_high;     /* latched MAX octave (flash display) */
    uint8_t     oct_sel;      /* octave under the highlight */
    uint8_t     oct_min;      /* first octave in the row (2) */
    uint8_t     oct_max;      /* last octave in the row (6) */
    bool        oct_zone_max; /* highlight edits the MAX octave */
    bool        oct_show;     /* show the strip (sliding / flash) */
    bool        oct_flash;    /* result flash after C_HIGH */
} chord_view_t;

void chord_ui_update(const chord_view_t *view);

#ifdef __cplusplus
}
#endif
