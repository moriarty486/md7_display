/*
 * bench_screen.c — what the screen mirror costs, measured on real screens.
 *
 * usage: bench_screen DIR
 * DIR holds 428 × 142 RGB565 frames (png_to_rgb565.py makes them from the
 * captures in docs/).  For each frame: the bytes and time a whole redraw
 * costs; for pairs of related frames: what the change between them costs;
 * then a simulation of the A → C UART with the stream running flat out, to
 * see what it does to the time a key's note waits.
 */
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "mirror/screen_msg.h"
#include "mirror/screen_stream.h"
#include "mirror/screen_tile.h"

#define BAUD          460800.0
#define BYTE_US       (10.0 * 1e6 / BAUD)     /* 8N1: 21.7 µs a byte */
#define NOTE_FRAME    6                       /* sync, len, cmd, note, vel, cs */
#define MAX_FRAMES    64
#define PX            (SCREEN_W * SCREEN_H)

typedef struct {
    char name[64];
    uint16_t px[PX];           /* native RGB565 */
} frame_t;

static frame_t s_frames[MAX_FRAMES];
static int s_count;

static void load(const char *dir)
{
    DIR *d = opendir(dir);
    if (!d) {
        perror(dir);
        exit(1);
    }
    struct dirent *e;
    while ((e = readdir(d)) && s_count < MAX_FRAMES) {
        size_t n = strlen(e->d_name);
        if (n < 7 || strcmp(e->d_name + n - 7, ".rgb565")) continue;
        if (strstr(e->d_name, "figma")) continue;   /* a mock-up, not the device */
        char path[512];
        snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        FILE *f = fopen(path, "rb");
        if (!f) continue;
        frame_t *fr = &s_frames[s_count];
        if (fread(fr->px, 2, PX, f) == PX) {
            snprintf(fr->name, sizeof(fr->name), "%.*s", (int)(n - 7), e->d_name);
            s_count++;
        }
        fclose(f);
    }
    closedir(d);
    /* Sorted, so the output is stable. */
    for (int i = 0; i < s_count; i++)
        for (int j = i + 1; j < s_count; j++)
            if (strcmp(s_frames[i].name, s_frames[j].name) > 0) {
                frame_t *t = malloc(sizeof(frame_t));
                *t = s_frames[i];
                s_frames[i] = s_frames[j];
                s_frames[j] = *t;
                free(t);
            }
}

static uint32_t dist(uint16_t a, uint16_t b)
{
    int dr = (int)((a >> 11) & 31) * 8 - (int)((b >> 11) & 31) * 8;
    int dg = (int)((a >> 5) & 63) * 4 - (int)((b >> 5) & 63) * 4;
    int db = (int)(a & 31) * 8 - (int)(b & 31) * 8;
    int m = abs(dr) > abs(dg) ? abs(dr) : abs(dg);
    return (uint32_t)(abs(db) > m ? abs(db) : m);
}

typedef struct {
    size_t tiles, lossy, body, wire, off_px;
    uint32_t worst;            /* largest channel error, 0-255 */
    double cpu_us;
} cost_t;

/* Streams whatever is dirty in s from fb, decoding as a host would onto
 * `host` (native), and adds up the cost. */
static cost_t drain(screen_stream_t *s, const uint16_t *native, uint16_t *host)
{
    static uint16_t fb[PX], scratch[SCREEN_CELL * SCREEN_CELL * SCREEN_MERGE_MAX];
    static uint8_t body[MD7_HOST_LONG_BODY_MAX];
    for (int i = 0; i < PX; i++) fb[i] = (uint16_t)((native[i] << 8) | (native[i] >> 8));
    cost_t c = { 0 };
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (;;) {
        screen_rect_t r;
        bool lossy;
        size_t n = screen_stream_next(s, fb, scratch, body, &r, &lossy);
        if (!n) break;
        c.tiles++;
        c.lossy += lossy;
        c.body += n;
        c.wire += screen_msg_wire_bytes(n);
        /* Host side: unpack the blob (raw length at 13..14) and decode. */
        size_t raw = (size_t)(body[13] | (body[14] << 7));
        uint8_t data[SCREEN_TILE_DATA_MAX];
        const uint8_t *p = body + 15;
        size_t at = 0;
        for (size_t g = 0; g < raw; g += 7) {
            uint8_t high = *p++;
            for (size_t i = 0; i < 7 && g + i < raw; i++)
                data[at++] = (uint8_t)(*p++ | (((high >> i) & 1) << 7));
        }
        uint16_t tile[SCREEN_CELL * SCREEN_CELL * SCREEN_MERGE_MAX];
        if (!screen_tile_decode(data, raw, r.w, r.h, tile)) {
            fprintf(stderr, "decode failed\n");
            exit(1);
        }
        for (int y = 0; y < r.h; y++)
            memcpy(host + (size_t)(r.y + y) * SCREEN_W + r.x, tile + y * r.w, r.w * 2);
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    c.cpu_us = (t1.tv_sec - t0.tv_sec) * 1e6 + (t1.tv_nsec - t0.tv_nsec) / 1e3;
    for (int i = 0; i < PX; i++) {
        uint32_t d = dist(native[i], host[i]);
        if (d) c.off_px++;
        if (d > c.worst) c.worst = d;
    }
    return c;
}

static double ms_at(size_t wire, double rate)
{
    return wire * 1000.0 / rate;
}

static void full_redraws(void)
{
    printf("\nWhole redraw (every cell), per captured screen\n");
    printf("%-26s %6s %6s %7s %7s %9s %9s %8s %6s\n", "screen", "tiles", "lossy",
           "body B", "UART B", "ms@15KB", "ms@46KB", "off px", "worst");
    size_t sum = 0, most = 0, least = SIZE_MAX;
    double cpu = 0;
    static uint16_t host[PX];
    for (int i = 0; i < s_count; i++) {
        screen_stream_t s;
        screen_stream_reset(&s);
        screen_stream_mark_all(&s);
        memset(host, 0, sizeof(host));
        cost_t c = drain(&s, s_frames[i].px, host);
        printf("%-26s %6zu %6zu %7zu %7zu %9.0f %9.0f %8zu %6u\n", s_frames[i].name,
               c.tiles, c.lossy, c.body, c.wire, ms_at(c.wire, 15000),
               ms_at(c.wire, BAUD / 10), c.off_px, c.worst);
        sum += c.wire;
        if (c.wire > most) most = c.wire;
        if (c.wire < least) least = c.wire;
        cpu += c.cpu_us;
    }
    printf("whole redraw: mean %zu B (%.0f ms at the 15 KB/s cap), least %zu, most %zu"
           " (raw frame %d B); host CPU %.0f us a frame\n",
           sum / s_count, ms_at(sum / s_count, 15000), least, most, PX * 2,
           cpu / s_count);
}

static int find(const char *name)
{
    for (int i = 0; i < s_count; i++)
        if (!strcmp(s_frames[i].name, name)) return i;
    return -1;
}

/* Marks the cells where b differs from a, as LVGL's flush would (it flushes
 * the invalidated objects' areas, which are at least these). */
static int mark_diff(screen_stream_t *s, const uint16_t *a, const uint16_t *b)
{
    int changed = 0;
    for (int y = 0; y < SCREEN_H; y++)
        for (int x = 0; x < SCREEN_W; x++)
            if (a[y * SCREEN_W + x] != b[y * SCREEN_W + x]) {
                screen_stream_mark(s, x, y, x, y);
                changed++;
            }
    return changed;
}

/* One control changing: b's pixels inside a box pasted over a. */
static void box_change(const char *from, const char *to, int x1, int y1, int x2, int y2,
                       const char *label)
{
    int a = find(from), b = find(to);
    if (a < 0 || b < 0) return;
    static uint16_t next[PX], host[PX];
    memcpy(next, s_frames[a].px, sizeof(next));
    for (int y = y1; y <= y2; y++)
        for (int x = x1; x <= x2; x++) next[y * SCREEN_W + x] = s_frames[b].px[y * SCREEN_W + x];
    screen_stream_t s;
    screen_stream_reset(&s);
    memcpy(host, s_frames[a].px, sizeof(host));
    int px = mark_diff(&s, s_frames[a].px, next);
    /* LVGL redraws the whole object, not only the pixels that changed. */
    screen_stream_mark(&s, x1, y1, x2, y2);
    cost_t c = drain(&s, next, host);
    printf("%-50s %8d %6zu %7zu %9.0f %9.0f\n", label, px, c.tiles, c.wire,
           ms_at(c.wire, 15000), ms_at(c.wire, BAUD / 10));
}

static void changes(void)
{
    static const char *pairs[][2] = {
        { "freeplay_4col_layout", "freeplay_aux3_highlight" },
        { "freeplay_4col_layout", "freeplay_filter_column" },
        { "kit_page_v3", "kit_page_v4" },
        { "kit_footer_wording", "kit_footer_swapped" },
        { "fx_loader_before", "fx_loader_after" },
        { "picker_full_range", "picker_range_258-359" },
        { "kit_page_before", "kit_page_after" },
    };
    printf("\nA change between two related screens (only the cells that differ)\n");
    printf("%-50s %8s %6s %7s %9s %9s\n", "from -> to", "px", "tiles", "UART B",
           "ms@15KB", "ms@46KB");
    static uint16_t host[PX];
    for (size_t k = 0; k < sizeof(pairs) / sizeof(pairs[0]); k++) {
        int a = find(pairs[k][0]), b = find(pairs[k][1]);
        if (a < 0 || b < 0) continue;
        screen_stream_t s;
        screen_stream_reset(&s);
        memcpy(host, s_frames[a].px, sizeof(host));
        int px = mark_diff(&s, s_frames[a].px, s_frames[b].px);
        cost_t c = drain(&s, s_frames[b].px, host);
        char label[80];
        snprintf(label, sizeof(label), "%s -> %s", pairs[k][0], pairs[k][1]);
        printf("%-50s %8d %6zu %7zu %9.0f %9.0f\n", label, px, c.tiles, c.wire,
               ms_at(c.wire, 15000), ms_at(c.wire, BAUD / 10));
    }
    box_change("freeplay_4col_layout", "freeplay_aux3_highlight", 145, 0, 300, 18,
               "patch name changes (Free Play header)");
    box_change("freeplay_aux3_highlight", "freeplay_filter_column", 200, 30, 240, 80,
               "one knob and its value (Free Play FILT)");
}

/* ── UART simulation ──────────────────────────────────────────────────── */

static double rnd(void) { return (rand() + 1.0) / ((double)RAND_MAX + 2.0); }

static int cmp_d(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

/* Notes arrive as a Poisson stream (`per_s` a second, in chords of
 * `chord`).  The mirror sends a piece only if the line is idle, nothing else
 * went in the last quiet_us, and the token bucket allows; the line carries
 * one frame at a time.  Returns the note waits in µs. */
static void simulate(double per_s, int chord, bool mirror, uint32_t rate,
                     uint32_t quiet_us, double secs)
{
    const size_t part = 5 + MD7_HOST_PART_MAX;       /* a full piece on the wire */
    screen_pace_t pace;
    screen_pace_init(&pace, rate, SCREEN_BURST, 0);
    double t = 0, line_free = 0, last_other = -1e9, next_note = 0;
    size_t n_notes = 0, cap = (size_t)(per_s * secs * chord * 2 + 64);
    double *wait = malloc(cap * sizeof(double));
    size_t screen_bytes = 0;
    next_note = -log(rnd()) * 1e6 / per_s;
    const double step = 5;                            /* µs */
    while (t < secs * 1e6) {
        if (t >= next_note) {
            for (int k = 0; k < chord && n_notes < cap; k++) {
                double start = line_free > t ? line_free : t;
                wait[n_notes++] = start - t;
                line_free = start + NOTE_FRAME * BYTE_US;
                last_other = start;
            }
            next_note = t - log(rnd()) * 1e6 / per_s;
        }
        if (mirror && line_free <= t && t - last_other >= quiet_us &&
            screen_pace_take(&pace, part, (int64_t)t)) {
            line_free = t + part * BYTE_US;
            screen_bytes += part;
        }
        t += step;
    }
    qsort(wait, n_notes, sizeof(double), cmp_d);
    double sum = 0;
    for (size_t i = 0; i < n_notes; i++) sum += wait[i];
    printf("%-8s %5.0f/s x%d  mean %6.3f ms  p99 %6.3f ms  max %6.3f ms  stream %5.1f KB/s\n",
           mirror ? "mirror" : "none", per_s, chord, sum / n_notes / 1000,
           wait[(size_t)(n_notes * 0.99)] / 1000, wait[n_notes - 1] / 1000,
           screen_bytes / secs / 1000);
    free(wait);
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s DIR\n", argv[0]);
        return 2;
    }
    load(argv[1]);
    if (!s_count) {
        fprintf(stderr, "no frames in %s\n", argv[1]);
        return 1;
    }
    printf("Screen mirror bench: %d captured screens, cell %d px, up to %d cells a tile,"
           " pieces of %d B, cap %d B/s\n", s_count, SCREEN_CELL, SCREEN_MERGE_MAX,
           MD7_HOST_PART_MAX, SCREEN_RATE);
    full_redraws();
    changes();

    printf("\nA -> C UART, 460800 baud, the mirror sending a whole redraw without end\n"
           "(note wait = time from a key's note being ready to it starting on the wire;\n"
           " the time a note itself takes on the wire, %.2f ms, is the same either way)\n",
           NOTE_FRAME * BYTE_US / 1000);
    srand(7);
    const double secs = 120;
    simulate(10, 1, false, SCREEN_RATE, SCREEN_QUIET_US, secs);
    simulate(10, 1, true, SCREEN_RATE, SCREEN_QUIET_US, secs);
    simulate(10, 1, true, SCREEN_RATE, 0, secs);
    simulate(4, 3, true, SCREEN_RATE, SCREEN_QUIET_US, secs);
    simulate(30, 1, true, SCREEN_RATE, SCREEN_QUIET_US, secs);
    printf("(third line: the same without the %u us quiet window)\n", SCREEN_QUIET_US);
    return 0;
}
