/*
 * screen_draw.h — the screen as objects instead of pixels, so the editor
 * draws it itself (SCREEN_TILE format 3).  No ESP-IDF or LVGL: see test/host.
 *
 * The walker (screen_mirror.c) lists what LVGL shows, parent first, which is
 * also paint order.  Each object becomes one record in a numbered slot; only
 * slots whose record changed since the last list are sent.
 *
 * Message data:  flags, count, then records of  slot, u16 length, record.
 *   flags  SCREEN_DRAW_RESET   first message of a whole screen: forget the rest
 *          SCREEN_DRAW_COMMIT  last message of a change: draw it now
 *   count  objects on the screen after this change (slots 0..count-1)
 *
 * Record, numbers little-endian, colours RGB565:
 *   kind (low 3 bits) | CLIP | text align << 4,  style bits,  parent slot,
 *   s16 x, y from the parent's corner,  u16 width, height
 *   BG:       colour, opacity          BORDER:  width, colour, opacity
 *   GRADIENT: second colour, direction (1 across, 2 down)
 *   RADIUS:   u16                      OPACITY: u8, for it and its children
 *   label:    font size, colour, UTF-8 text to the end
 *   line:     width, colour, opacity, rounded, then s16 x, y per point
 *   arc:      s16 start, end, track start, track end, rotation, then
 *             width, colour, opacity of the value and of the track
 *   bar:      s16 value, min, max, colour, 1 if it fills from zero
 * A hidden object without children is the kind byte alone.  It keeps its slot,
 * so one that blinks doesn't move every object after it.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SCREEN_DRAW_RESET      0x01
#define SCREEN_DRAW_COMMIT     0x02

#define SCREEN_DRAW_SLOTS      254          /* 255 is "no parent" */
#define SCREEN_DRAW_NO_PARENT  255
#define SCREEN_DRAW_ARENA      12288        /* records of one screen */
#define SCREEN_DRAW_RECORD_MAX 400          /* fits one message */
#define SCREEN_DRAW_TEXT_MAX   200
#define SCREEN_DRAW_POINTS_MAX 90

#define SCREEN_DRAW_CLIP       0x08

typedef enum {
    DRAW_OBJ, DRAW_LABEL, DRAW_LINE, DRAW_ARC, DRAW_BAR, DRAW_HIDDEN,
} screen_draw_kind_t;
enum {
    DRAW_HAS_BG = 1, DRAW_HAS_BORDER = 2, DRAW_HAS_RADIUS = 4,
    DRAW_HAS_OPACITY = 8, DRAW_HAS_GRADIENT = 16,
};

typedef struct {
    uint8_t width, opacity;
    uint16_t colour;
} screen_draw_stroke_t;

typedef struct {
    screen_draw_kind_t kind;
    bool clip;
    uint8_t align;                  /* LVGL's: 0 auto, 1 left, 2 centre, 3 right */
    uint8_t parent;
    int x, y, w, h;                 /* x, y from the parent's corner */
    uint16_t bg, gradient;
    uint8_t bg_opacity, gradient_dir;
    screen_draw_stroke_t border;
    int radius;
    uint8_t opacity;                /* 255: not sent */
    /* label */
    uint8_t font;
    uint16_t colour;                /* also the bar's fill */
    const char *text;
    /* line */
    screen_draw_stroke_t stroke;    /* also the arc's value */
    bool rounded;
    const int16_t *points;          /* x, y pairs */
    size_t point_count;             /* past the limit: every nth is sent */
    /* arc */
    int angles[5];                  /* start, end, track start, end, rotation */
    screen_draw_stroke_t track;
    /* bar */
    int value, min, max;
    bool from_zero;
} screen_draw_obj_t;

/* Writes o's record (at most SCREEN_DRAW_RECORD_MAX bytes); its length. */
size_t screen_draw_encode(const screen_draw_obj_t *o, uint8_t *out);

typedef struct {
    uint8_t bytes[SCREEN_DRAW_ARENA];
    uint16_t at[SCREEN_DRAW_SLOTS + 1];
    uint8_t count;
} screen_draw_list_t;

typedef struct {
    screen_draw_list_t list[2];     /* what was sent last, what is there now */
    uint8_t now;                    /* index of the current list */
    uint32_t dirty[8];
    bool reset, pending, full;
} screen_draw_t;

void screen_draw_init(screen_draw_t *d);

/* Forgets what the host has: the next list goes whole. */
void screen_draw_restart(screen_draw_t *d);

/* One new list: begin, add each object, end.  Not while pending. */
void screen_draw_begin(screen_draw_t *d);
/* The object's slot, or -1 when it doesn't fit (it and the rest are left out). */
int screen_draw_add(screen_draw_t *d, const screen_draw_obj_t *o);
/* Works out what changed; true if there is something to send. */
bool screen_draw_end(screen_draw_t *d);

bool screen_draw_pending(const screen_draw_t *d);
/* Fills data with the next message of the change; its length, 0 when done.
 * cap must hold at least SCREEN_DRAW_RECORD_MAX + 5 bytes. */
size_t screen_draw_next(screen_draw_t *d, uint8_t *data, size_t cap);
