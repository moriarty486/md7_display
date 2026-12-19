/*
 * screen_stream.h — which parts of the screen still have to go to the host,
 * and how fast they may go.  No ESP-IDF dependencies: see test/host.
 *
 * The screen is a grid of SCREEN_CELL × SCREEN_CELL cells.  The LVGL flush
 * copies each redrawn area into a shadow frame and then marks its cells
 * dirty; the encoder task takes dirty cells (clearing them first), reads
 * their pixels from the shadow and sends them as one tile.  A cell redrawn
 * again before it is sent stays one dirty bit, so a busy screen merges its
 * redraws instead of queuing them.  A cell redrawn while it is being read is
 * marked again after the copy, so it goes once more: nothing torn stays on
 * the host.
 *
 * Marking may run on another core than taking: the bits are atomic.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "mirror/screen_tile.h"

#define SCREEN_CELL         16
#define SCREEN_COLS         ((SCREEN_W + SCREEN_CELL - 1) / SCREEN_CELL)   /* 27 */
#define SCREEN_ROWS         ((SCREEN_H + SCREEN_CELL - 1) / SCREEN_CELL)   /* 9  */
#define SCREEN_CELLS        (SCREEN_COLS * SCREEN_ROWS)
#define SCREEN_GRID_WORDS   ((SCREEN_CELLS + 31) / 32)
/* Most cells side by side in one tile. */
#define SCREEN_MERGE_MAX    8
_Static_assert(SCREEN_CELL * SCREEN_CELL * SCREEN_MERGE_MAX <= SCREEN_TILE_PX_MAX,
               "a merged tile fits the encoder");

/* The stream's share of the A -> C UART (460 800 baud, about 46 KB/s): UART
 * bytes a second, frame overhead included, and the most it saves up.  It
 * also sends nothing within SCREEN_QUIET_US of any other frame to Board C,
 * and only when the line is idle, so a key's note waits at most one piece. */
#define SCREEN_RATE         15000
#define SCREEN_BURST        1024
#define SCREEN_QUIET_US     5000

typedef struct {
    uint32_t dirty[SCREEN_GRID_WORDS];
    uint16_t cursor;     /* where the next search starts: take turns */
    uint16_t frame;      /* the next tile's number, 0-16383 */
} screen_stream_t;

typedef struct {
    uint16_t x, y, w, h;
} screen_rect_t;

void screen_stream_reset(screen_stream_t *s);

/** Marks every cell that the area (inclusive corners, clipped) touches. */
void screen_stream_mark(screen_stream_t *s, int x1, int y1, int x2, int y2);

void screen_stream_mark_all(screen_stream_t *s);

bool screen_stream_pending(const screen_stream_t *s);

/**
 * Takes the next run of dirty cells in one row, at most `cells` of them,
 * clears their bits and returns their area.  False if nothing is dirty.
 */
bool screen_stream_take(screen_stream_t *s, int cells, screen_rect_t *r);

/** Gives back the cells of an area taken but not sent. */
void screen_stream_give_back(screen_stream_t *s, const screen_rect_t *r);

/**
 * Builds the next SCREEN_TILE body from the shadow frame `fb` (SCREEN_W
 * pixels a row, byte-swapped RGB565 as LVGL draws it).  `pixels` is scratch
 * for SCREEN_CELL rows of SCREEN_MERGE_MAX cells.  Returns the body length,
 * 0 if nothing is dirty.  *r gets the area, *lossy whether colours merged.
 */
size_t screen_stream_next(screen_stream_t *s, const uint16_t *fb,
                          uint16_t *pixels, uint8_t *body, screen_rect_t *r,
                          bool *lossy);

/* ── Rate cap: a token bucket of UART bytes ────────────────────────────── */

typedef struct {
    uint32_t rate;       /* bytes a second */
    uint32_t burst;      /* most bytes saved up */
    uint64_t tokens_us;  /* tokens × 1 000 000 */
    int64_t  last_us;
} screen_pace_t;

void screen_pace_init(screen_pace_t *p, uint32_t rate, uint32_t burst,
                      int64_t now_us);

/** Takes n bytes' worth if there are enough.  False = wait. */
bool screen_pace_take(screen_pace_t *p, size_t n, int64_t now_us);

/** How long until n bytes' worth are there, in µs (0 = now). */
uint32_t screen_pace_wait_us(screen_pace_t *p, size_t n, int64_t now_us);
