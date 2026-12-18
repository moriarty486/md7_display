/*
 * ui_sd_browser.h — single-list SD file picker page (FX loader flow)
 *
 * Pure view — all state lives in mode_beat_sampler.c.  The mode fills an
 * sd_browser_view_t (a 6-row window over its dir+file list) and calls
 * sd_browser_page_update().  Folders navigate (enter/exit layers).
 */
#pragma once

#include "lvgl.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_BROWSER_ROWS 6

typedef struct {
    const char *rows[BS_BROWSER_ROWS]; /* window over the names           */
    uint8_t     cursor_row;            /* highlighted row 0..5            */
    uint16_t    count;                 /* total items found               */
    bool        loading;               /* load request in flight          */
    bool        failed;                /* last load attempt failed        */
    uint16_t    slot;                  /* target slot (title "LOAD → #n") */
    const char *path;                  /* current dir ("" = card root)    */
    bool        card_present;          /* SD card seated (Board C IO8)    */
} sd_browser_view_t;

/** Create the SD picker page under `parent` (called once from create_ui). */
void sd_browser_page_create(lv_obj_t *parent);

/** Repaint the page from a view snapshot (takes the LVGL lock itself). */
void sd_browser_page_update(const sd_browser_view_t *view);

/** TEMP DEBUG: log the label texts the page currently holds. */
extern void sd_browser_debug_dump(void);

#ifdef __cplusplus
}
#endif
