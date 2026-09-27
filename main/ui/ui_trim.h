/*
 * ui_trim.h — Waveform Trim editor page (Beat & Sampler · FX loader)
 *
 * Opened by HOLDING AUX1 on the FX loader.  Shows the WAV's min/max
 * envelope, M0 = START / M1 = END cursors (teal / amber), the cut
 * regions shaded out, time readouts and ZOOM.  AUX1 saves the range to
 * Board C's load_info.json, AUX2 backs out.
 *
 * Pure view — all state lives in mode_beat_sampler.c.
 */
#pragma once

#include "lvgl.h"
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t slot;
    const char *name;        /* WAV file name (header right side) */
    uint32_t rate;           /* Hz, 0 = unknown */
    uint32_t frames;         /* whole-file length, 0 = unknown */
    float    start_f;        /* trim start (frames, float for smoothness) */
    float    end_f;          /* trim end (frames; == frames → whole file) */
    float    view0, view1;   /* visible frame window (zoom viewport) */
    uint8_t  zoom;           /* 1, 2, 4, 8 */
    uint8_t  cursor;         /* 0 = start last moved, 1 = end */
    bool     info_ok;        /* slot info arrived */
    bool     info_failed;    /* no WAV in this slot */
    bool     wave_ready;     /* envelope available */
    bool     wave_failed;    /* envelope could not be built */
    const int8_t *wmin;      /* envelope buckets (valid when wave_ready) */
    const int8_t *wmax;
    uint8_t  buckets;
    bool     saving;         /* save in flight */
    bool     save_failed;    /* last save failed — retry */
} trim_view_t;

/** Create the page under `parent` (called once from create_ui). */
void trim_page_create(lv_obj_t *parent);

/** Switch the header to a slot before the first update() arrives. */
void trim_page_show(uint16_t slot, const char *name);

/** Repaint from a view snapshot (takes the LVGL lock itself). */
void trim_page_update(const trim_view_t *view);

#ifdef __cplusplus
}
#endif
