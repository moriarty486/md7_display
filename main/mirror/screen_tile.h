/*
 * screen_tile.h — the screen mirror's pixel encoding (MD-7 SysEx §7).
 *
 * A tile is a rectangle of RGB565 pixels.  It is sent as a palette of up to
 * 16 colours and codes (MD7_SCREEN_FMT_RUNS):
 *
 *   n (1-16), n colours (RGB565, low byte first), then codes that cover the
 *   tile row by row (a code may cross rows):
 *     00-BF      ri: a run of r + 1 (1-12) pixels of colour i
 *     C0-CF L    a run of 13 + L (13-268) pixels of colour (low nibble)
 *     D0-DF      the next k + 1 (1-16) pixels repeat the row above
 *     E0-EF L    the next 17 + (k << 8 | L) (17-4112) repeat the row above
 *     F0-FF ...  k + 2 (2-17) pixels follow, two a byte, high nibble first
 *   where k is the low nibble.  "The row above" is the tile's own, so the
 *   first row can't use it.
 *
 * Flat UI is mostly long runs, and box edges, knobs and text repeat the row
 * above; anti-aliased edges are the short runs that go packed.
 *
 * A tile with more than 16 colours (anti-aliased text in several colours, a
 * gradient) keeps 16 of them, chosen so that a small patch in a colour unlike
 * the rest keeps its colour, and moves every other pixel to the nearest.  Some
 * anti-aliased edge pixels are then a shade off on the host; the device's own
 * screen is untouched.  No ESP-IDF dependencies: see test/host.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SCREEN_W             428
#define SCREEN_H             142
#define SCREEN_PALETTE_MAX   16
/* Most pixels one tile may hold. */
#define SCREEN_TILE_PX_MAX   2048

typedef struct {
    size_t bytes;      /* 0 = did not fit */
    uint8_t colours;   /* before any merging */
    bool lossy;        /* more than 16 colours were merged */
} screen_tile_result_t;

/**
 * Encodes w × h pixels (native RGB565, `stride` pixels from one row to the
 * next) into out, at most cap bytes.  w and h are 1..SCREEN_W, 1..SCREEN_H,
 * and w × h at most SCREEN_TILE_PX_MAX.
 */
screen_tile_result_t screen_tile_encode(const uint16_t *px, size_t stride,
                                        int w, int h, uint8_t *out, size_t cap);

/**
 * Decodes MD7_SCREEN_FMT_RUNS bytes into w × h pixels (row-major, w apart).
 * False if they don't describe exactly w × h pixels.  For tests and tools;
 * the firmware never decodes.
 */
bool screen_tile_decode(const uint8_t *in, size_t n, int w, int h,
                        uint16_t *px);
