/*
 * screen_tile.c — see screen_tile.h.
 *
 * Not reentrant: one colour table, used only by the mirror's encoder task.
 */
#include "mirror/screen_tile.h"

#include <string.h>

#define HASH_SIZE   512     /* power of two                                 */
#define HASH_FILL   256     /* distinct colours counted; the rest go nearest */

/* MD7_SCREEN_FMT_RUNS codes (screen_tile.h). */
#define OP_RUN_LONG     0xC0
#define OP_ABOVE        0xD0
#define OP_ABOVE_LONG   0xE0
#define OP_LITERAL      0xF0
#define RUN_SHORT_MAX   12
#define RUN_LONG_MIN    13
#define RUN_LONG_MAX    (RUN_LONG_MIN + 255)
#define ABOVE_SHORT_MAX 16
#define ABOVE_LONG_MIN  17
#define ABOVE_LONG_MAX  (ABOVE_LONG_MIN + 4095)
#define LITERAL_MIN     2
#define LITERAL_MAX     17

typedef struct {
    uint16_t colour;
    uint16_t count;
    uint8_t  index;         /* palette index once chosen */
    uint8_t  used;
} slot_t;

static slot_t s_slots[HASH_SIZE];

static slot_t *find(uint16_t c)
{
    uint32_t h = ((uint32_t)c * 40503u >> 7) & (HASH_SIZE - 1);
    for (;;) {
        slot_t *s = &s_slots[h];
        if (!s->used || s->colour == c) return s;
        h = (h + 1) & (HASH_SIZE - 1);
    }
}

/* Weighted squared distance, each channel widened to 8 bits. */
static uint32_t distance(uint16_t a, uint16_t b)
{
    int dr = (int)((a >> 11) & 0x1F) - (int)((b >> 11) & 0x1F);
    int dg = (int)((a >> 5) & 0x3F) - (int)((b >> 5) & 0x3F);
    int db = (int)(a & 0x1F) - (int)(b & 0x1F);
    dr *= 8; dg *= 4; db *= 8;
    return (uint32_t)(2 * dr * dr + 4 * dg * dg + 3 * db * db);
}

static uint8_t nearest(const uint16_t *pal, int n, uint16_t c)
{
    uint8_t best = 0;
    uint32_t best_d = UINT32_MAX;
    for (int i = 0; i < n; i++) {
        uint32_t d = distance(pal[i], c);
        if (d < best_d) {
            best_d = d;
            best = (uint8_t)i;
        }
    }
    return best;
}

typedef struct {
    uint8_t *out;
    size_t at, cap;
    bool full;
} writer_t;

static void put(writer_t *w, uint8_t b)
{
    if (w->at >= w->cap) {
        w->full = true;
        return;
    }
    w->out[w->at++] = b;
}

/* Palette index of each pixel of the tile being encoded. */
static uint8_t s_index[SCREEN_TILE_PX_MAX];

static size_t colour_run(size_t i, size_t n)
{
    size_t j = i + 1;
    while (j < n && s_index[j] == s_index[i]) j++;
    return j - i;
}

static size_t above_run(size_t i, size_t n, size_t w)
{
    if (i < w) return 0;
    size_t j = i;
    while (j < n && s_index[j] == s_index[j - w]) j++;
    return j - i;
}

static void put_colour(writer_t *w, size_t len, uint8_t index)
{
    while (len > RUN_SHORT_MAX) {
        size_t k = len < RUN_LONG_MAX ? len : RUN_LONG_MAX;
        put(w, (uint8_t)(OP_RUN_LONG | index));
        put(w, (uint8_t)(k - RUN_LONG_MIN));
        len -= k;
    }
    if (len) put(w, (uint8_t)(((len - 1) << 4) | index));
}

static void put_above(writer_t *w, size_t len)
{
    while (len > ABOVE_SHORT_MAX) {
        size_t k = len < ABOVE_LONG_MAX ? len : ABOVE_LONG_MAX;
        size_t v = k - ABOVE_LONG_MIN;
        put(w, (uint8_t)(OP_ABOVE_LONG | (v >> 8)));
        put(w, (uint8_t)(v & 0xFF));
        len -= k;
    }
    if (len) put(w, (uint8_t)(OP_ABOVE | (len - 1)));
}

/* Codes for s_index[0..n), w pixels a row (see the header). */
static void put_codes(writer_t *wr, size_t n, size_t w)
{
    size_t i = 0;
    while (i < n && !wr->full) {
        size_t a = above_run(i, n, w), r = colour_run(i, n);
        if (a >= r && a >= 2) {
            put_above(wr, a);
            i += a;
            continue;
        }
        if (r >= 2) {
            put_colour(wr, r, s_index[i]);
            i += r;
            continue;
        }
        /* Short runs: pack them, two pixels a byte, until a run is worth it. */
        size_t j = i + 1;
        while (j < n && j - i < LITERAL_MAX &&
               colour_run(j, n) < 3 && above_run(j, n, w) < 3) {
            j++;
        }
        size_t k = j - i;
        if (k == 1) {
            put_colour(wr, 1, s_index[i]);
            i++;
            continue;
        }
        put(wr, (uint8_t)(OP_LITERAL | (k - LITERAL_MIN)));
        for (size_t p = 0; p < k; p += 2) {
            uint8_t lo = p + 1 < k ? s_index[i + p + 1] : 0;
            put(wr, (uint8_t)((s_index[i + p] << 4) | lo));
        }
        i = j;
    }
}

screen_tile_result_t screen_tile_encode(const uint16_t *px, size_t stride,
                                        int w, int h, uint8_t *out, size_t cap)
{
    screen_tile_result_t r = { 0 };
    if (!px || !out || w < 1 || h < 1 || w > SCREEN_W || h > SCREEN_H ||
        (size_t)w * (size_t)h > SCREEN_TILE_PX_MAX || stride < (size_t)w) {
        return r;
    }

    /* Count colours. */
    memset(s_slots, 0, sizeof(s_slots));
    int distinct = 0;
    bool overflow = false;
    for (int y = 0; y < h; y++) {
        const uint16_t *row = px + (size_t)y * stride;
        for (int x = 0; x < w; x++) {
            slot_t *s = find(row[x]);
            if (s->used) {
                if (s->count < UINT16_MAX) s->count++;
            } else if (distinct < HASH_FILL) {
                *s = (slot_t){ .colour = row[x], .count = 1, .used = 1 };
                distinct++;
            } else {
                overflow = true;
            }
        }
    }

    /* The palette: every colour, or 16 chosen so that a small patch of a
     * colour unlike the rest (a value drawn in its own colour) keeps it.
     * The most common colour first, then each time the one with the most
     * pixels × distance to its nearest chosen colour. */
    slot_t *list[HASH_FILL];
    uint32_t far[HASH_FILL];
    int m = 0;
    for (int i = 0; i < HASH_SIZE; i++) {
        if (s_slots[i].used) {
            far[m] = UINT32_MAX;
            list[m++] = &s_slots[i];
        }
    }
    uint16_t pal[SCREEN_PALETTE_MAX];
    int n = 0;
    while (n < SCREEN_PALETTE_MAX) {
        int best = -1;
        uint64_t best_score = 0;
        for (int i = 0; i < m; i++) {
            if (list[i]->index) continue;
            uint64_t d = n ? far[i] : 1;
            uint64_t score = (uint64_t)list[i]->count * d;
            if (best < 0 || score > best_score) {
                best = i;
                best_score = score;
            }
        }
        if (best < 0) break;
        pal[n] = list[best]->colour;
        list[best]->index = (uint8_t)(n + 1);   /* 1-based while choosing */
        n++;
        for (int i = 0; i < m; i++) {
            uint32_t d = distance(list[i]->colour, pal[n - 1]);
            if (d < far[i]) far[i] = d;
        }
    }
    r.colours = (uint8_t)(distinct > 255 ? 255 : distinct);
    r.lossy = overflow || distinct > SCREEN_PALETTE_MAX;
    for (int i = 0; i < HASH_SIZE; i++) {
        slot_t *s = &s_slots[i];
        if (!s->used) continue;
        s->index = s->index ? (uint8_t)(s->index - 1) : nearest(pal, n, s->colour);
    }

    writer_t wr = { .out = out, .cap = cap };
    put(&wr, (uint8_t)n);
    for (int i = 0; i < n; i++) {
        put(&wr, (uint8_t)(pal[i] & 0xFF));
        put(&wr, (uint8_t)(pal[i] >> 8));
    }
    size_t n_px = 0;
    for (int y = 0; y < h; y++) {
        const uint16_t *row = px + (size_t)y * stride;
        for (int x = 0; x < w; x++) {
            slot_t *s = find(row[x]);
            s_index[n_px++] = s->used ? s->index : nearest(pal, n, row[x]);
        }
    }
    put_codes(&wr, n_px, (size_t)w);
    r.bytes = wr.full ? 0 : wr.at;
    return r;
}

bool screen_tile_decode(const uint8_t *in, size_t n, int w, int h,
                        uint16_t *px)
{
    if (!in || !px || n < 1 || w < 1 || h < 1) return false;
    uint8_t colours = in[0];
    if (colours < 1 || colours > SCREEN_PALETTE_MAX) return false;
    size_t at = 1 + 2 * (size_t)colours;
    if (n < at) return false;
    uint16_t pal[SCREEN_PALETTE_MAX];
    for (int i = 0; i < colours; i++) {
        pal[i] = (uint16_t)(in[1 + 2 * i] | (in[2 + 2 * i] << 8));
    }
    size_t total = (size_t)w * (size_t)h, done = 0;
    while (at < n) {
        uint8_t b = in[at++], low = b & 0x0F;
        size_t len;
        if (b < OP_ABOVE) {                              /* a run of a colour */
            if (b < OP_RUN_LONG) {
                len = (size_t)(b >> 4) + 1;
            } else {
                if (at >= n) return false;
                len = RUN_LONG_MIN + (size_t)in[at++];
            }
            if (low >= colours || len > total - done) return false;
            for (size_t i = 0; i < len; i++) px[done++] = pal[low];
        } else if (b < OP_LITERAL) {                     /* from the row above */
            if (b < OP_ABOVE_LONG) {
                len = (size_t)low + 1;
            } else {
                if (at >= n) return false;
                len = ABOVE_LONG_MIN + ((size_t)low << 8) + in[at++];
            }
            if (done < (size_t)w || len > total - done) return false;
            for (size_t i = 0; i < len; i++, done++) px[done] = px[done - w];
        } else {                                         /* packed pixels */
            len = (size_t)low + LITERAL_MIN;
            if (len > total - done || n - at < (len + 1) / 2) return false;
            for (size_t i = 0; i < len; i++) {
                uint8_t v = in[at + i / 2];
                uint8_t idx = (i & 1) ? (v & 0x0F) : (v >> 4);
                if (idx >= colours) return false;
                px[done++] = pal[idx];
            }
            at += (len + 1) / 2;
        }
    }
    return done == total;
}
