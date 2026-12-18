/*
 * Host tests for the screen mirror's pure parts: the tile codes, the notice
 * bodies and pieces, the dirty grid, the rate cap and the screen text.
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mirror/screen_draw.h"
#include "mirror/screen_msg.h"
#include "mirror/screen_stream.h"
#include "mirror/screen_text.h"
#include "mirror/screen_tile.h"

static unsigned s_seed = 1;
static unsigned rnd(void)
{
    s_seed = s_seed * 1103515245u + 12345u;
    return s_seed >> 16;
}

#define PX (SCREEN_W * SCREEN_H)

/* ── Tiles ─────────────────────────────────────────────────────────────── */

static uint8_t s_out[SCREEN_TILE_PX_MAX * 2];
static uint16_t s_back[SCREEN_TILE_PX_MAX];

static screen_tile_result_t round_trip(const uint16_t *px, int w, int h)
{
    screen_tile_result_t r = screen_tile_encode(px, w, w, h, s_out, sizeof(s_out));
    assert(r.bytes > 0);
    assert(screen_tile_decode(s_out, r.bytes, w, h, s_back));
    return r;
}

static void test_tile_exact(void)
{
    static uint16_t px[SCREEN_TILE_PX_MAX];
    /* Shapes that use every code: long flat runs, rows repeating the one
     * above, short runs, single pixels; widths odd and even. */
    const int sizes[][2] = { { 1, 1 }, { 16, 16 }, { 128, 16 }, { 12, 14 },
                             { 428, 4 }, { 1, 142 }, { 33, 7 } };
    for (size_t k = 0; k < sizeof(sizes) / sizeof(sizes[0]); k++) {
        int w = sizes[k][0], h = sizes[k][1];
        for (int pattern = 0; pattern < 6; pattern++) {
            for (int i = 0; i < w * h; i++) {
                int x = i % w, y = i / w;
                switch (pattern) {
                case 0: px[i] = 0x0000; break;
                case 1: px[i] = (uint16_t)((x / 5 + y / 3) % 16 * 0x1111); break;
                case 2: px[i] = (uint16_t)(rnd() % 16 * 0x0841); break;
                case 3: px[i] = (uint16_t)(x % 16 * 0x0841); break;        /* repeats */
                case 4: px[i] = (uint16_t)((x * 7 + y) % 3 ? 0xFFFF : 0x001F); break;
                case 5: px[i] = (uint16_t)(y % 2 ? 0xF800 : (x % 4 ? 0x07E0 : 0x0000));
                        break;
                }
            }
            screen_tile_result_t r = round_trip(px, w, h);
            assert(!r.lossy);
            assert(memcmp(px, s_back, (size_t)w * h * 2) == 0);
        }
    }
    /* A flat tile is the palette and a few codes. */
    for (int i = 0; i < 128 * 16; i++) px[i] = 0x1234;
    screen_tile_result_t r = round_trip(px, 128, 16);
    assert(r.bytes <= 3 + 2 * 8 && r.colours == 1);
    /* An exact 16 colours is still exact. */
    for (int i = 0; i < 64; i++) px[i] = (uint16_t)(i % 16 * 0x1001);
    r = round_trip(px, 8, 8);
    assert(!r.lossy && memcmp(px, s_back, 128) == 0);
}

static void test_tile_lossy(void)
{
    static uint16_t px[256];
    /* 17 colours: lossy, but every pixel lands on one of them. */
    for (int i = 0; i < 256; i++) px[i] = (uint16_t)((i % 17) * 0x0821);
    screen_tile_result_t r = round_trip(px, 16, 16);
    assert(r.lossy && r.colours == 17);
    /* A small patch in its own colour keeps that colour, as text drawn in
     * pink beside a lot of purple shades must stay pink. */
    for (int i = 0; i < 256; i++) px[i] = (uint16_t)(0x8010 + (i % 40));   /* purples */
    for (int i = 0; i < 6; i++) px[100 + i] = 0xF81F;                      /* pink */
    r = round_trip(px, 16, 16);
    assert(r.lossy);
    for (int i = 0; i < 6; i++) assert(s_back[100 + i] == 0xF81F);
    /* Every colour different (over the colour table's size). */
    static uint16_t many[SCREEN_TILE_PX_MAX];
    for (int i = 0; i < SCREEN_TILE_PX_MAX; i++) many[i] = (uint16_t)(i * 31);
    r = round_trip(many, 128, 16);
    assert(r.lossy);
}

static void test_tile_limits(void)
{
    static uint16_t px[SCREEN_TILE_PX_MAX];
    for (int i = 0; i < SCREEN_TILE_PX_MAX; i++) px[i] = (uint16_t)rnd();
    /* Not enough room: 0, never past cap. */
    uint8_t small[40];
    memset(small, 0xEE, sizeof(small));
    screen_tile_result_t r = screen_tile_encode(px, 128, 128, 16, small, 33);
    assert(r.bytes == 0);
    for (size_t i = 33; i < sizeof(small); i++) assert(small[i] == 0xEE);
    /* Bad sizes. */
    assert(screen_tile_encode(px, 128, 0, 16, s_out, sizeof(s_out)).bytes == 0);
    assert(screen_tile_encode(px, 128, 128, 17, s_out, sizeof(s_out)).bytes == 0);
    assert(screen_tile_encode(px, 10, 128, 1, s_out, sizeof(s_out)).bytes == 0);
    assert(screen_tile_encode(NULL, 16, 16, 16, s_out, sizeof(s_out)).bytes == 0);
    /* A 16 × 16 cell always fits one tile's data. */
    for (int t = 0; t < 200; t++) {
        for (int i = 0; i < 256; i++) px[i] = (uint16_t)rnd();
        r = screen_tile_encode(px, 16, 16, 16, s_out, SCREEN_TILE_DATA_MAX);
        assert(r.bytes > 0);
    }
}

static void test_tile_decode_hostile(void)
{
    uint16_t px[64];
    /* Exactly the vectors' meaning, by hand: 2 colours, a run of 3 of
     * colour 1, a literal of 3 (0, 1, 0), 2 from the row above. */
    const uint8_t good[] = { 2, 0x00, 0x00, 0xFF, 0xFF, 0x21, 0xF1, 0x01, 0x00, 0xD1 };
    assert(screen_tile_decode(good, sizeof(good), 4, 2, px));
    const uint16_t want[] = { 0xFFFF, 0xFFFF, 0xFFFF, 0x0000,
                              0xFFFF, 0x0000, 0xFFFF, 0x0000 };
    assert(memcmp(px, want, sizeof(want)) == 0);

    /* Too few or too many pixels, an index past the palette, "above" in
     * the first row, codes cut short, no palette. */
    const uint8_t few[] = { 1, 0, 0, 0x20 };
    const uint8_t many[] = { 1, 0, 0, 0x70, 0x70 };
    const uint8_t index[] = { 1, 0, 0, 0x71 };
    const uint8_t above[] = { 1, 0, 0, 0xD3, 0x30 };
    const uint8_t cut_run[] = { 1, 0, 0, 0xC0 };
    const uint8_t cut_above[] = { 1, 0, 0, 0x30, 0xE0 };
    const uint8_t cut_lit[] = { 1, 0, 0, 0xF6, 0x00 };
    const uint8_t lit_index[] = { 1, 0, 0, 0xF2, 0x01, 0x00 };
    const uint8_t no_pal[] = { 0 };
    const uint8_t big_pal[] = { 17 };
    const uint8_t short_pal[] = { 2, 0, 0, 0 };
    assert(!screen_tile_decode(few, sizeof(few), 4, 2, px));
    assert(!screen_tile_decode(many, sizeof(many), 4, 2, px));
    assert(!screen_tile_decode(index, sizeof(index), 4, 2, px));
    assert(!screen_tile_decode(above, sizeof(above), 4, 2, px));
    assert(!screen_tile_decode(cut_run, sizeof(cut_run), 4, 2, px));
    assert(!screen_tile_decode(cut_above, sizeof(cut_above), 4, 2, px));
    assert(!screen_tile_decode(cut_lit, sizeof(cut_lit), 4, 2, px));
    assert(!screen_tile_decode(lit_index, sizeof(lit_index), 4, 1, px));
    assert(!screen_tile_decode(no_pal, sizeof(no_pal), 4, 2, px));
    assert(!screen_tile_decode(big_pal, sizeof(big_pal), 4, 2, px));
    assert(!screen_tile_decode(short_pal, sizeof(short_pal), 4, 2, px));

    /* Random bytes: never out of bounds (ASan), and a yes means every pixel. */
    for (int t = 0; t < 50000; t++) {
        uint8_t in[48];
        size_t n = rnd() % sizeof(in);
        for (size_t i = 0; i < n; i++) in[i] = (uint8_t)rnd();
        if (n) in[0] = (uint8_t)(1 + rnd() % 16);
        screen_tile_decode(in, n, 8, 8, px);
    }
}

/* ── Notice bodies and pieces ──────────────────────────────────────────── */

static void test_pack_crc(void)
{
    /* The spec's §9 vectors. */
    const uint8_t raw[] = { 0x00, 0x7F, 0x80, 0xFF, 0x01, 0x02, 0x03, 0x84 };
    const uint8_t packed[] = { 0x0C, 0x00, 0x7F, 0x00, 0x7F, 0x01, 0x02, 0x03, 0x01, 0x04 };
    uint8_t out[16];
    assert(screen_pack(raw, sizeof(raw), out) == sizeof(packed));
    assert(memcmp(out, packed, sizeof(packed)) == 0);
    assert(screen_crc32((const uint8_t *)"123456789", 9) == 0xCBF43926u);
}

static void test_tile_body(void)
{
    /* The spec's §9 SCREEN_TILE vector (frame 1 at 0,0, 32 × 1) carries
     * format 1 bytes; the envelope is the same for any format. */
    const uint8_t data[] = { 2, 0, 0, 0xFF, 0xFF, 0xF0, 0xF1 };
    const uint8_t want[] = { 0x00, 0x72, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x20, 0x00,
                             0x01, 0x00, 0x01, 0x07, 0x00, 0x78, 0x02, 0x00, 0x00, 0x7F,
                             0x7F, 0x70, 0x71, 0x7C, 0x3E, 0x23, 0x23, 0x0B };
    uint8_t body[MD7_HOST_LONG_BODY_MAX];
    size_t n = screen_msg_tile(1, 0, 0, 32, 1, 1, data, sizeof(data), body);
    assert(n == sizeof(want) && memcmp(body, want, n) == 0);

    /* A format 2 vector for the editor (§9): 4 × 2 at 8,16, frame 300, the
     * codes from test_tile_decode_hostile's "good". */
    const uint8_t codes[] = { 2, 0x00, 0x00, 0xFF, 0xFF, 0x21, 0xF1, 0x01, 0x00, 0xD1 };
    const uint8_t want2[] = { 0x00, 0x72, 0x2C, 0x02, 0x08, 0x00, 0x10, 0x00, 0x04, 0x00,
                              0x02, 0x00, 0x02, 0x0A, 0x00, 0x58, 0x02, 0x00, 0x00, 0x7F,
                              0x7F, 0x21, 0x71, 0x04, 0x01, 0x00, 0x51, 0x34, 0x4D, 0x02,
                              0x1F, 0x0A };   /* checked against Python's zlib */
    n = screen_msg_tile(300, 8, 16, 4, 2, MD7_SCREEN_FMT_RUNS, codes, sizeof(codes), body);
    assert(n == sizeof(want2) && memcmp(body, want2, n) == 0);

    /* Every byte 7-bit, the longest fits a long body, bad arguments refused. */
    uint8_t big[SCREEN_TILE_DATA_MAX];
    for (size_t i = 0; i < sizeof(big); i++) big[i] = (uint8_t)rnd();
    n = screen_msg_tile(16383, 427, 141, 428, 142, 2, big, sizeof(big), body);
    assert(n > 0 && n <= MD7_HOST_LONG_BODY_MAX);
    for (size_t i = 0; i < n; i++) assert(!(body[i] & 0x80));
    assert(screen_msg_tile(0, 0, 0, 1, 1, 2, big, sizeof(big) + 1, body) == 0);
    assert(screen_msg_tile(0, 0, 0, 0, 1, 2, big, 4, body) == 0);
    assert(screen_msg_tile(16384, 0, 0, 1, 1, 2, big, 4, body) == 0);
}

static void test_state_body(void)
{
    uint8_t body[MD7_HOST_LONG_BODY_MAX];
    const char *text = "FREE PLAY\nOCT +0\n";
    size_t n = screen_msg_state(0, 1, MD7_SCREEN_NO_ROW, text, strlen(text), body);
    const uint8_t head[] = { 0x00, 0x71, 0x00, 0x01, 0x7F, 0x11, 0x00 };
    assert(memcmp(body, head, sizeof(head)) == 0);
    assert(n == sizeof(head) + strlen(text) + (strlen(text) + 6) / 7);
    char longest[SCREEN_TEXT_MAX];
    memset(longest, 0xC3, sizeof(longest));      /* UTF-8 lead bytes: bit 7 set */
    n = screen_msg_state(7, 18, 3, longest, sizeof(longest), body);
    assert(n > 0 && n <= MD7_HOST_LONG_BODY_MAX);
    for (size_t i = 0; i < n; i++) assert(!(body[i] & 0x80));
    assert(screen_msg_state(0, 0, 0, longest, sizeof(longest) + 1, body) == 0);
    assert(screen_msg_state(0, 0, 0, NULL, 0, body) == 7);
}

static void test_parts(void)
{
    uint8_t body[MD7_HOST_LONG_BODY_MAX];
    for (size_t i = 0; i < sizeof(body); i++) body[i] = (uint8_t)(i & 0x7F);
    const size_t lens[] = { 1, 63, 64, 65, 128, 129, sizeof(body) };
    uint8_t counter = 30;
    for (size_t k = 0; k < sizeof(lens) / sizeof(lens[0]); k++) {
        size_t n = lens[k], off = 0, joined = 0, pieces = 0, wire = 0;
        uint8_t again[MD7_HOST_LONG_BODY_MAX], part[1 + MD7_HOST_PART_MAX];
        uint8_t expect = counter;
        size_t len;
        while ((len = screen_msg_part(body, n, &off, &counter, part)) > 0) {
            assert(len >= 2 && len <= 1 + MD7_HOST_PART_MAX);
            assert(!(part[0] & 0x80));
            assert(((part[0] >> MD7_HOST_PART_COUNT_SHIFT) & 0x1F) == expect);
            expect = (uint8_t)((expect + 1) & 0x1F);
            assert(!!(part[0] & MD7_HOST_PART_FIRST) == (pieces == 0));
            assert(!!(part[0] & MD7_HOST_PART_LAST) == (off == n));
            memcpy(again + joined, part + 1, len - 1);
            joined += len - 1;
            pieces++;
            wire += len + 4;
        }
        assert(joined == n && memcmp(again, body, n) == 0);
        assert(wire == screen_msg_wire_bytes(n));
    }
}

/* ── Dirty grid ────────────────────────────────────────────────────────── */

static int dirty_count(const screen_stream_t *s)
{
    int n = 0;
    for (int i = 0; i < SCREEN_GRID_WORDS; i++) n += __builtin_popcount(s->dirty[i]);
    return n;
}

static void test_grid(void)
{
    screen_stream_t s;
    screen_stream_reset(&s);
    assert(!screen_stream_pending(&s));
    screen_stream_mark(&s, 0, 0, 0, 0);
    assert(dirty_count(&s) == 1);
    screen_stream_mark(&s, 15, 15, 16, 16);          /* touches four cells */
    assert(dirty_count(&s) == 4);
    screen_stream_mark(&s, -50, -50, -1, 5);          /* off screen */
    screen_stream_mark(&s, 500, 0, 600, 10);
    screen_stream_mark(&s, 10, 10, 5, 5);             /* inside out */
    assert(dirty_count(&s) == 4);

    /* Take: a run of neighbours in a row, cleared before reading. */
    screen_rect_t r;
    assert(screen_stream_take(&s, 8, &r));
    assert(r.x == 0 && r.y == 0 && r.w == 32 && r.h == 16);
    assert(dirty_count(&s) == 2);
    screen_stream_give_back(&s, &r);
    assert(dirty_count(&s) == 4);

    /* A whole redraw: every pixel covered exactly once, edges clipped. */
    screen_stream_reset(&s);
    screen_stream_mark_all(&s);
    assert(dirty_count(&s) == SCREEN_CELLS);
    static uint8_t seen[PX];
    memset(seen, 0, sizeof(seen));
    int takes = 0;
    while (screen_stream_take(&s, SCREEN_MERGE_MAX, &r)) {
        assert(r.w >= 1 && r.w <= SCREEN_CELL * SCREEN_MERGE_MAX && r.h >= 1);
        assert(r.x + r.w <= SCREEN_W && r.y + r.h <= SCREEN_H);
        for (int y = r.y; y < r.y + r.h; y++)
            for (int x = r.x; x < r.x + r.w; x++) seen[y * SCREEN_W + x]++;
        takes++;
    }
    for (int i = 0; i < PX; i++) assert(seen[i] == 1);
    assert(takes == SCREEN_ROWS * ((SCREEN_COLS + SCREEN_MERGE_MAX - 1) / SCREEN_MERGE_MAX));

    /* Taking turns: an area that keeps changing doesn't starve the rest. */
    screen_stream_reset(&s);
    screen_stream_mark(&s, 400, 130, 427, 141);
    for (int i = 0; i < 3; i++) {
        screen_stream_mark(&s, 0, 0, 0, 0);
        assert(screen_stream_take(&s, 1, &r));
    }
    bool corner = false;
    screen_stream_reset(&s);
    screen_stream_mark(&s, 400, 130, 400, 130);
    screen_stream_mark(&s, 0, 0, 0, 0);
    s.cursor = 1;                                      /* just past cell 0 */
    assert(screen_stream_take(&s, 1, &r));
    corner = r.x == 400 - 400 % SCREEN_CELL;
    assert(corner);
}

static void test_stream(void)
{
    /* A redraw during a read is sent again: the flush copies, then marks. */
    static uint16_t fb[PX], pixels[SCREEN_TILE_PX_MAX];
    static uint8_t body[MD7_HOST_LONG_BODY_MAX];
    screen_stream_t s;
    screen_stream_reset(&s);
    screen_stream_mark(&s, 0, 0, 0, 0);
    screen_rect_t r;
    bool lossy;
    size_t n = screen_stream_next(&s, fb, pixels, body, &r, &lossy);
    assert(n > 0 && body[0] == 0 && body[1] == MD7_HOST_SCREEN_TILE && !lossy);
    assert(!screen_stream_pending(&s));
    screen_stream_mark(&s, 3, 3, 3, 3);                /* a flush after the take */
    assert(screen_stream_pending(&s));

    /* Frame numbers go up by one per tile and wrap at 14 bits. */
    s.frame = 16383;
    assert(screen_stream_next(&s, fb, pixels, body, &r, &lossy) > 0);
    assert(body[2] == 0x7F && body[3] == 0x7F && s.frame == 0);

    /* Noise too busy for one tile is split; nothing is lost. */
    for (int i = 0; i < PX; i++) fb[i] = (uint16_t)rnd();
    screen_stream_reset(&s);
    screen_stream_mark_all(&s);
    static uint8_t seen[PX];
    memset(seen, 0, sizeof(seen));
    while ((n = screen_stream_next(&s, fb, pixels, body, &r, &lossy)) > 0) {
        assert(n <= MD7_HOST_LONG_BODY_MAX);
        for (int y = r.y; y < r.y + r.h; y++)
            for (int x = r.x; x < r.x + r.w; x++) seen[y * SCREEN_W + x]++;
    }
    for (int i = 0; i < PX; i++) assert(seen[i] == 1);
}

static void test_pace(void)
{
    screen_pace_t p;
    screen_pace_init(&p, 15000, 1024, 0);
    /* The burst, then nothing until it refills. */
    int64_t t = 0;
    size_t sent = 0;
    while (screen_pace_take(&p, 69, t)) sent += 69;
    assert(sent <= 1024 && sent > 1024 - 69);
    uint32_t wait = screen_pace_wait_us(&p, 69, t);
    assert(wait > 0 && wait <= 69 * 1000000u / 15000 + 1);
    assert(!screen_pace_take(&p, 69, t + wait - 1));
    assert(screen_pace_take(&p, 69, t + wait));
    /* Over a long time, the rate. */
    screen_pace_init(&p, 15000, 1024, 0);
    sent = 0;
    for (t = 0; t < 10000000; t += 100) {
        while (screen_pace_take(&p, 69, t)) sent += 69;
    }
    assert(sent >= 150000 && sent <= 150000 + 1024 + 69);
    /* Time going backwards doesn't mint tokens. */
    screen_pace_init(&p, 15000, 100, 1000);
    assert(screen_pace_take(&p, 100, 1000));
    assert(!screen_pace_take(&p, 1, 0));
}

/* ── Text ──────────────────────────────────────────────────────────────── */

static void test_text(void)
{
    char buf[64];
    screen_text_t t;
    screen_text_init(&t, buf, sizeof(buf));
    screen_text_add(&t, "FREE PLAY");
    screen_text_add(&t, "  OCT   +0  ");
    screen_text_add(&t, "\xEF\x80\x8C");             /* LV_SYMBOL_OK alone */
    screen_text_add(&t, "\xEF\x80\x8C Save");         /* a symbol and a word */
    screen_text_add(&t, "");
    screen_text_add(&t, NULL);
    screen_text_add(&t, "A\nB");
    screen_text_add(&t, "Caf\xC3\xA9");               /* é stays */
    screen_text_add(&t, "bad\xC3 \xFF\x80tab\there");   /* broken bytes, a tab */
    const char *want = "FREE PLAY\nOCT +0\nSave\nA\nB\nCaf\xC3\xA9\nbad tabhere\n";
    assert(t.len == strlen(want) && memcmp(buf, want, t.len) == 0);
    assert(!t.full);

    /* Overlong forms and surrogates are broken, not characters. */
    screen_text_init(&t, buf, sizeof(buf));
    screen_text_add(&t, "\xC0\xAF\xED\xA0\x80x");
    assert(t.len == 2 && memcmp(buf, "x\n", 2) == 0);

    /* A line that doesn't fit is left out whole, and so is what follows. */
    char small[12];
    screen_text_init(&t, small, sizeof(small));
    screen_text_add(&t, "12345");
    screen_text_add(&t, "1234567");
    screen_text_add(&t, "1");
    assert(t.full && t.len == 6 && memcmp(small, "12345\n", 6) == 0);
    /* Never splits a multi-byte character. */
    screen_text_init(&t, small, 4);
    screen_text_add(&t, "a\xE2\x82\xAC");             /* a€: 4 bytes + \n */
    assert(t.full && t.len == 0);
}

/* ── Objects ───────────────────────────────────────────────────────────── */

static void expect_record(const screen_draw_obj_t *o, const uint8_t *want, size_t n)
{
    uint8_t out[SCREEN_DRAW_RECORD_MAX];
    assert(screen_draw_encode(o, out) == n && memcmp(out, want, n) == 0);
}

static void test_draw_records(void)
{
    const uint8_t label[] = { 0x29, 0x1F, 3, 0xFB, 0xFF, 7, 0, 100, 0, 16, 0,
                              0x1F, 0x00, 255,  0xE0, 0x07, 2,  1, 0x00, 0xF8, 128,
                              0xFF, 0x7F,  200,  14, 0xFF, 0xFF, 'C', 'u', 't' };
    expect_record(&(screen_draw_obj_t){
        .kind = DRAW_LABEL, .clip = true, .align = 2, .parent = 3,
        .x = -5, .y = 7, .w = 100, .h = 16, .bg = 0x001F, .bg_opacity = 255,
        .gradient = 0x07E0, .gradient_dir = 2, .border = { 1, 128, 0xF800 },
        .radius = 0x7FFF, .opacity = 200, .font = 14, .colour = 0xFFFF, .text = "Cut",
    }, label, sizeof(label));

    const int16_t pts[] = { 0, 1, -2, 300 };
    const uint8_t line[] = { 2, 0, 255, 0, 0, 0, 0, 4, 0, 5, 0, 2, 0xFF, 0xFF, 255, 1,
                             0, 0, 1, 0, 0xFE, 0xFF, 0x2C, 1 };
    expect_record(&(screen_draw_obj_t){
        .kind = DRAW_LINE, .parent = 255, .w = 4, .h = 5, .opacity = 255,
        .stroke = { 2, 255, 0xFFFF }, .rounded = true, .points = pts, .point_count = 2,
    }, line, sizeof(line));

    const uint8_t arc[] = { 3, 0, 0, 0, 0, 0, 0, 4, 0, 4, 0, 10, 0, 20, 0, 0, 0, 0x68, 1,
                            0x87, 0, 3, 1, 0, 255, 4, 2, 0, 9 };
    expect_record(&(screen_draw_obj_t){
        .kind = DRAW_ARC, .w = 4, .h = 4, .opacity = 255, .angles = { 10, 20, 0, 360, 135 },
        .stroke = { 3, 255, 1 }, .track = { 4, 9, 2 },
    }, arc, sizeof(arc));

    const uint8_t bar[] = { 4, 0, 0, 0, 0, 0, 0, 4, 0, 4, 0, 0xF6, 0xFF, 0xCE, 0xFF, 50, 0,
                            7, 0, 1 };
    expect_record(&(screen_draw_obj_t){
        .kind = DRAW_BAR, .w = 4, .h = 4, .opacity = 255, .value = -10, .min = -50,
        .max = 50, .colour = 7, .from_zero = true,
    }, bar, sizeof(bar));
    expect_record(&(screen_draw_obj_t){ .kind = DRAW_HIDDEN, .w = 9 }, (const uint8_t[]){ 5 }, 1);
}

static void test_draw_limits(void)
{
    uint8_t out[SCREEN_DRAW_RECORD_MAX + 64];
    /* The largest of each kind, with every optional part. */
    static int16_t pts[2 * 256];
    for (int i = 0; i < 512; i++) pts[i] = (int16_t)i;
    char text[600];
    memset(text, 'x', sizeof(text));
    text[sizeof(text) - 1] = 0;
    screen_draw_obj_t o = {
        .bg_opacity = 1, .gradient_dir = 1, .border = { 1, 1, 1 }, .radius = 1,
        .opacity = 1, .text = text, .points = pts,
    };
    for (int kind = DRAW_OBJ; kind <= DRAW_HIDDEN; kind++) {
        o.kind = (screen_draw_kind_t)kind;
        for (size_t n = 0; n <= 256; n++) {
            o.point_count = n;
            size_t len = screen_draw_encode(&o, out);
            assert(len <= SCREEN_DRAW_RECORD_MAX);
            if (kind == DRAW_LINE && n) {           /* ends where the line ends */
                assert(out[len - 4] == (uint8_t)(2 * n - 2));
                if (n <= SCREEN_DRAW_POINTS_MAX) assert(len == 24 + 5 + 4 * n);
            }
        }
    }
    /* A cut never splits a character: 199 x, then a euro sign. */
    memcpy(text + SCREEN_DRAW_TEXT_MAX - 1, "\xE2\x82\xAC", 3);
    o.kind = DRAW_LABEL;
    size_t len = screen_draw_encode(&o, out);
    assert(len == 24 + 3 + SCREEN_DRAW_TEXT_MAX - 1 && out[len - 1] == 'x');
}

/* What a host keeps: the records by slot. */
static struct { uint8_t rec[SCREEN_DRAW_SLOTS][SCREEN_DRAW_RECORD_MAX]; size_t len[SCREEN_DRAW_SLOTS];
                int count; } s_host;

static size_t host_take(screen_draw_t *d, int *messages)
{
    uint8_t data[SCREEN_TILE_DATA_MAX];
    size_t n, total = 0;
    bool done = false;
    while ((n = screen_draw_next(d, data, sizeof(data))) > 0) {
        assert(!done && n <= sizeof(data));
        total += n;
        (*messages)++;
        if (data[0] & SCREEN_DRAW_RESET) memset(&s_host, 0, sizeof(s_host));
        done = data[0] & SCREEN_DRAW_COMMIT;
        s_host.count = data[1];
        for (size_t at = 2; at < n;) {
            uint8_t slot = data[at];
            size_t len = data[at + 1] | (size_t)data[at + 2] << 8;
            assert(slot < s_host.count && at + 3 + len <= n);
            memcpy(s_host.rec[slot], data + at + 3, len);
            s_host.len[slot] = len;
            at += 3 + len;
        }
    }
    assert(!screen_draw_pending(d));
    const screen_draw_list_t *l = &d->list[d->now];
    assert(total == 0 || s_host.count == l->count);
    for (int i = 0; i < l->count; i++) {
        size_t len = (size_t)(l->at[i + 1] - l->at[i]);
        assert(s_host.len[i] == len && memcmp(s_host.rec[i], l->bytes + l->at[i], len) == 0);
    }
    return total;
}

static void test_draw_changes(void)
{
    static screen_draw_t d;
    screen_draw_init(&d);
    int messages = 0;
    char texts[300][12];
    for (int round = 0; round < 400; round++) {
        if (round % 50 == 49) screen_draw_restart(&d);
        int n = round % 7 == 0 ? (int)(rnd() % 300) : 60;
        screen_draw_begin(&d);
        for (int i = 0; i < n; i++) {
            snprintf(texts[i], sizeof(texts[i]), "%u", rnd() % 20 ? (unsigned)i : rnd());
            int slot = screen_draw_add(&d, &(screen_draw_obj_t){
                .kind = DRAW_LABEL, .w = 10, .h = 10, .opacity = 255, .text = texts[i] });
            assert(slot == (i < SCREEN_DRAW_SLOTS ? i : -1));
        }
        screen_draw_end(&d);
        host_take(&d, &messages);
    }
    /* The same list again sends nothing; one change sends one record. */
    for (int round = 0; round < 3; round++) {
        screen_draw_begin(&d);
        for (int i = 0; i < 50; i++) {
            screen_draw_add(&d, &(screen_draw_obj_t){ .kind = DRAW_OBJ, .opacity = 255,
                            .x = round == 2 && i == 20 ? 1 : 0 });
        }
        bool changed = screen_draw_end(&d);
        messages = 0;
        size_t sent = host_take(&d, &messages);
        assert(changed == (round != 1));
        if (round == 1) assert(sent == 0);
        if (round == 2) assert(sent == 2 + 3 + 11 && messages == 1);
    }
    /* Objects taken away leave a message with no records. */
    screen_draw_begin(&d);
    assert(screen_draw_end(&d));
    messages = 0;
    assert(host_take(&d, &messages) == 2 && messages == 1 && s_host.count == 0);
    /* A full arena drops the rest, and says so by slot. */
    char big[SCREEN_DRAW_TEXT_MAX + 1];
    memset(big, 'y', SCREEN_DRAW_TEXT_MAX);
    big[SCREEN_DRAW_TEXT_MAX] = 0;
    screen_draw_begin(&d);
    int added = 0;
    for (int i = 0; i < 254; i++) {
        added += screen_draw_add(&d, &(screen_draw_obj_t){ .kind = DRAW_LABEL, .text = big }) >= 0;
    }
    assert(added > 40 && added < 254);
    screen_draw_end(&d);
    host_take(&d, &messages);
}

int main(void)
{
    test_draw_records();
    test_draw_limits();
    test_draw_changes();
    test_tile_exact();
    test_tile_lossy();
    test_tile_limits();
    test_tile_decode_hostile();
    test_pack_crc();
    test_tile_body();
    test_state_body();
    test_parts();
    test_grid();
    test_stream();
    test_pace();
    test_text();
    printf("screen mirror: all tests passed\n");
    return 0;
}
