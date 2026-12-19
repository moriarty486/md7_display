/*
 * screen_stream.c — see screen_stream.h.
 */
#include "mirror/screen_stream.h"

#include <string.h>

#include "mirror/screen_msg.h"

#define BIT(i)   (1u << ((i) & 31))
#define WORD(i)  ((i) >> 5)

static void set_bit(screen_stream_t *s, int i)
{
    __atomic_fetch_or(&s->dirty[WORD(i)], BIT(i), __ATOMIC_SEQ_CST);
}

static bool test_bit(const screen_stream_t *s, int i)
{
    return (__atomic_load_n(&s->dirty[WORD(i)], __ATOMIC_SEQ_CST) & BIT(i)) != 0;
}

static void clear_bit(screen_stream_t *s, int i)
{
    __atomic_fetch_and(&s->dirty[WORD(i)], ~BIT(i), __ATOMIC_SEQ_CST);
}

void screen_stream_reset(screen_stream_t *s)
{
    for (int i = 0; i < SCREEN_GRID_WORDS; i++) {
        __atomic_store_n(&s->dirty[i], 0, __ATOMIC_SEQ_CST);
    }
    s->cursor = 0;
    s->frame = 0;
}

void screen_stream_mark(screen_stream_t *s, int x1, int y1, int x2, int y2)
{
    if (x1 < 0) x1 = 0;
    if (y1 < 0) y1 = 0;
    if (x2 > SCREEN_W - 1) x2 = SCREEN_W - 1;
    if (y2 > SCREEN_H - 1) y2 = SCREEN_H - 1;
    if (x1 > x2 || y1 > y2) return;
    for (int row = y1 / SCREEN_CELL; row <= y2 / SCREEN_CELL; row++) {
        for (int col = x1 / SCREEN_CELL; col <= x2 / SCREEN_CELL; col++) {
            set_bit(s, row * SCREEN_COLS + col);
        }
    }
}

void screen_stream_mark_all(screen_stream_t *s)
{
    screen_stream_mark(s, 0, 0, SCREEN_W - 1, SCREEN_H - 1);
}

bool screen_stream_pending(const screen_stream_t *s)
{
    for (int i = 0; i < SCREEN_GRID_WORDS; i++) {
        if (__atomic_load_n(&s->dirty[i], __ATOMIC_SEQ_CST)) return true;
    }
    return false;
}

static screen_rect_t cells_rect(int first, int count)
{
    int row = first / SCREEN_COLS, col = first % SCREEN_COLS;
    int x = col * SCREEN_CELL, y = row * SCREEN_CELL;
    int w = count * SCREEN_CELL, h = SCREEN_CELL;
    if (x + w > SCREEN_W) w = SCREEN_W - x;
    if (y + h > SCREEN_H) h = SCREEN_H - y;
    return (screen_rect_t){ (uint16_t)x, (uint16_t)y, (uint16_t)w, (uint16_t)h };
}

bool screen_stream_take(screen_stream_t *s, int cells, screen_rect_t *r)
{
    if (cells < 1) cells = 1;
    for (int k = 0; k < SCREEN_CELLS; k++) {
        int i = (s->cursor + k) % SCREEN_CELLS;
        if (!test_bit(s, i)) continue;
        int col = i % SCREEN_COLS, count = 0;
        /* Clear before the pixels are read (see the header). */
        while (count < cells && col + count < SCREEN_COLS && test_bit(s, i + count)) {
            clear_bit(s, i + count);
            count++;
        }
        s->cursor = (uint16_t)((i + count) % SCREEN_CELLS);
        *r = cells_rect(i, count);
        return true;
    }
    return false;
}

void screen_stream_give_back(screen_stream_t *s, const screen_rect_t *r)
{
    screen_stream_mark(s, r->x, r->y, r->x + r->w - 1, r->y + r->h - 1);
}

size_t screen_stream_next(screen_stream_t *s, const uint16_t *fb,
                          uint16_t *pixels, uint8_t *body, screen_rect_t *r,
                          bool *lossy)
{
    screen_rect_t a;
    if (!screen_stream_take(s, SCREEN_MERGE_MAX, &a)) return 0;
    for (;;) {
        for (int y = 0; y < a.h; y++) {
            const uint16_t *src = fb + (size_t)(a.y + y) * SCREEN_W + a.x;
            uint16_t *dst = pixels + (size_t)y * a.w;
            for (int x = 0; x < a.w; x++) {
                uint16_t v = src[x];
                dst[x] = (uint16_t)((v << 8) | (v >> 8));
            }
        }
        uint8_t data[SCREEN_TILE_DATA_MAX];
        screen_tile_result_t t = screen_tile_encode(pixels, a.w, a.w, a.h, data,
                                                    sizeof(data));
        if (t.bytes) {
            size_t n = screen_msg_tile(s->frame, a.x, a.y, a.w, a.h,
                                       MD7_SCREEN_FMT_RUNS, data, t.bytes, body);
            s->frame = (uint16_t)((s->frame + 1) & 0x3FFF);
            *r = a;
            if (lossy) *lossy = t.lossy;
            return n;
        }
        /* Too busy for one tile: send the left half, keep the rest. */
        int cells = (a.w + SCREEN_CELL - 1) / SCREEN_CELL;
        int keep = (cells + 1) / 2;
        screen_rect_t rest = a;
        rest.x = (uint16_t)(a.x + keep * SCREEN_CELL);
        rest.w = (uint16_t)(a.w - keep * SCREEN_CELL);
        screen_stream_give_back(s, &rest);
        a.w = (uint16_t)(keep * SCREEN_CELL);
    }
}

/* ── Rate cap ──────────────────────────────────────────────────────────── */

static void refill(screen_pace_t *p, int64_t now_us)
{
    if (now_us > p->last_us) {
        p->tokens_us += (uint64_t)(now_us - p->last_us) * p->rate;
        uint64_t cap = (uint64_t)p->burst * 1000000u;
        if (p->tokens_us > cap) p->tokens_us = cap;
    }
    p->last_us = now_us;
}

void screen_pace_init(screen_pace_t *p, uint32_t rate, uint32_t burst,
                      int64_t now_us)
{
    p->rate = rate ? rate : 1;
    p->burst = burst;
    p->tokens_us = (uint64_t)burst * 1000000u;
    p->last_us = now_us;
}

bool screen_pace_take(screen_pace_t *p, size_t n, int64_t now_us)
{
    refill(p, now_us);
    uint64_t need = (uint64_t)n * 1000000u;
    if (p->tokens_us < need) return false;
    p->tokens_us -= need;
    return true;
}

uint32_t screen_pace_wait_us(screen_pace_t *p, size_t n, int64_t now_us)
{
    refill(p, now_us);
    uint64_t need = (uint64_t)n * 1000000u;
    if (p->tokens_us >= need) return 0;
    return (uint32_t)((need - p->tokens_us + p->rate - 1) / p->rate);
}
