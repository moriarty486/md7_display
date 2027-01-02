/*
 * ui_dj_browser.h — single-list track picker for the Turntable page
 *
 * Pure view — all state lives in mode_dj_mixer.c.  The mode fills a
 * dj_browser_view_t (a 6-row window over its track list) and calls
 * dj_browser_page_update().
 */
#pragma once

#include "lvgl.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DJ_BROWSER_ROWS 6

typedef struct {
    const char *rows[DJ_BROWSER_ROWS]; /* window over the file names      */
    uint8_t     cursor_row;            /* highlighted row 0..5            */
    int8_t      loaded_row;            /* row holding the loaded file, -1 */
    uint8_t     count;                 /* total tracks found              */
    bool        loading;               /* load request in flight          */
    bool        loaded;                /* selected row is the loaded file */
    bool        card_present;          /* SD card seated (Board C IO8)    */
} dj_browser_view_t;

void dj_browser_page_create(lv_obj_t *parent);
void dj_browser_page_update(const dj_browser_view_t *view);

#ifdef __cplusplus
}
#endif
