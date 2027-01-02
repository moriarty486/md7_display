/* ui_dj_mixer.c — single-deck Turntable screen, iOS 6 iPod styling
 *
 * Laid out like the iOS 6 music player: a chrome nav bar (back chevron, title,
 * album-art tile), then a grouped-list card on the left holding the file name,
 * elapsed time, transport progress and the M0 ±50% pitch, and a card on the
 * right holding the record — a black disc with chrome grooves, a silver label
 * and the live M1 needle.
 *
 * The vocabulary is deliberately iOS 6: every surface is a top-to-bottom
 * gradient with a 1 px dark border, buttons carry a 30 % white band across
 * their top half, sliders are dark grooves with chrome sphere knobs, and the
 * accent is the iOS blue used for anything "current". */
#include "ui_dj_mixer.h"
#include "esp_lvgl_port.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ── iOS 6 iPod palette ──────────────────────────────────────────
 * Chrome greys with a vertical gloss, black content, white text and the
 * iOS blue accent.  Nothing is a flat fill: every bar, card and button is a
 * top-to-bottom gradient with a 1 px dark border, which is what gives the
 * iOS 6 chrome its raised look. */
#define TT_BLACK      0x000000
#define TT_NAV_SOLID  0x1C1C1C   /* flat title strip                    */
#define TT_CARD_HI    0x272727   /* grouped-list card gradient (top)    */
#define TT_CARD_LO    0x0E0E0E   /* grouped-list card gradient (bottom) */
#define TT_SEP        0x3C3C3C   /* hairline between rows               */
#define TT_CHROME_HI  0xF6F6F6   /* chrome highlight (knob, track fill) */
#define TT_CHROME_LO  0x9A9A9A   /* chrome shadow                       */
#define TT_CHROME_BD  0x383838
#define TT_TRACK      0x1A1A1A   /* slider groove                       */
#define TT_TEXT       0xFFFFFF
#define TT_MUTED      0x9C9C9C
#define TT_BLUE       0x1E7CF2
#define TT_WARN       0xFFB93C
#define TT_DIM        0x606060

/* Names the rest of the page already uses. */
#define TT_ACCENT     TT_BLUE
#define TT_NEG        0xFF6B4A

#define TT_NAME_MAX      128

/* 428x142: a 24 px nav bar, then two cards 2 px in from each side and
 * landing on the last row.  The left card is the iOS 6 grouped list (file,
 * time, transport, pitch); the right card is the record. */
#define TT_NAV_H         26
#define TT_CARD_Y        28
#define TT_CARD_H        114
#define TT_INFO_X        2
#define TT_INFO_Y        TT_CARD_Y
#define TT_INFO_W        276
#define TT_DECK_X        282
#define TT_DECK_Y        TT_CARD_Y
#define TT_DECK_W        144   /* also the needle's fixed frame */
#define TT_DECK_H        TT_CARD_H
#define TT_PAD           8     /* card inset                             */
#define TT_ROW_W         (TT_INFO_W - 2 * TT_PAD)   /* 260 px            */

#define TT_PLATTER_SIZE  100   /* progress ring / record outline */
#define TT_PLATTER_CX    72    /* record centre inside the deck card */
#define TT_PLATTER_CY    57
#define TT_NEEDLE_LEN    38
#define TT_NEEDLE_W      4
#define TT_PITCH_SPAN    (TT_ROW_W / 2)   /* half of the pitch track */
#define TT_KNOB          12    /* slider knob diameter */

/* Last painted values — the 30 fps platter refresh must only repaint the
 * needle wedge, not re-lay-out every label on the page. */
static int32_t s_last_arc       = -1;
static int32_t s_last_rotation  = -1;
static int32_t s_last_progress  = -1;
static int8_t  s_last_playing   = -1;
static int32_t s_last_pitch     = 1000;
static char    s_last_state[16];
static char    s_last_file[TT_NAME_MAX];
static char    s_last_info[48];

/* Frame count → m:ss, h:mm:ss past an hour.  `tenths` adds one decimal: a
 * short sample would otherwise read 0:00 for its whole length. */
static void fmt_time(char *out, size_t n, uint32_t frames, uint32_t rate,
                     bool tenths)
{
    if (rate == 0) {
        snprintf(out, n, "--:--");
        return;
    }
    uint32_t secs = frames / rate;
    if (secs >= 3600U) {
        snprintf(out, n, "%lu:%02lu:%02lu",
                 (unsigned long)(secs / 3600U),
                 (unsigned long)((secs / 60U) % 60U),
                 (unsigned long)(secs % 60U));
    } else if (tenths) {
        snprintf(out, n, "%lu:%02lu.%lu",
                 (unsigned long)(secs / 60U),
                 (unsigned long)(secs % 60U),
                 (unsigned long)(((uint64_t)(frames % rate) * 10U) / rate));
    } else {
        snprintf(out, n, "%lu:%02lu",
                 (unsigned long)(secs / 60U),
                 (unsigned long)(secs % 60U));
    }
}

LV_FONT_DECLARE(font_noto_cjk_16);

static lv_obj_t *s_arc;
static lv_obj_t *s_needle;
static lv_point_precise_t s_needle_pts[2];   /* deck-local, caller-owned */
static lv_point_precise_t s_needle_prev;     /* last drawn tip            */
static lv_obj_t *s_state_deck;
static lv_obj_t *s_file;
/* s_file's font (Montserrat 16) with the matching 16 px Noto CJK fallback
 * for SD names, so Chinese and Latin file names render at the same size. */
static lv_font_t s_file_font;
static lv_obj_t *s_info;
static lv_obj_t *s_progress;
static lv_obj_t *s_pitch_value;
static lv_obj_t *s_pitch_fill;
static lv_obj_t *s_prog_knob;
static lv_obj_t *s_pitch_knob;
static lv_obj_t *s_play_tri;

/* One vertical gloss pass: `hi` at the top fading to `lo` at the bottom. */
static void gloss(lv_obj_t *obj, uint32_t hi, uint32_t lo)
{
    lv_obj_set_style_bg_color(obj, lv_color_hex((int)hi), 0);
    lv_obj_set_style_bg_grad_color(obj, lv_color_hex((int)lo), 0);
    lv_obj_set_style_bg_grad_dir(obj, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
}

static lv_obj_t *make_panel(lv_obj_t *parent, lv_coord_t x, lv_coord_t y,
                            lv_coord_t w, lv_coord_t h, uint32_t hi,
                            uint32_t lo, lv_coord_t radius)
{
    lv_obj_t *panel = lv_obj_create(parent);
    lv_obj_set_size(panel, w, h);
    lv_obj_set_pos(panel, x, y);
    gloss(panel, hi, lo);
    lv_obj_set_style_border_width(panel, 1, 0);
    lv_obj_set_style_border_color(panel, lv_color_hex(TT_BLACK), 0);
    lv_obj_set_style_radius(panel, radius, 0);
    lv_obj_set_style_pad_all(panel, 0, 0);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_CLICKABLE);
    return panel;
}

/* iOS 6's chrome button, flattened: a solid silver capsule.  No gradient and
 * no highlight band — the band doubled the object count for a 4 px sliver of
 * gloss that the 16-bit panel renders as banding anyway. */
static lv_obj_t *make_chrome_button(lv_obj_t *parent, lv_coord_t x,
                                    lv_coord_t y, lv_coord_t w, lv_coord_t h)
{
    lv_obj_t *btn = lv_obj_create(parent);
    lv_obj_set_pos(btn, x, y);
    lv_obj_set_size(btn, w, h);
    lv_obj_set_style_bg_color(btn, lv_color_hex(0xC8C8C8), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(btn, 1, 0);
    lv_obj_set_style_border_color(btn, lv_color_hex(0x3A3A3A), 0);
    lv_obj_set_style_radius(btn, 4, 0);
    lv_obj_set_style_pad_all(btn, 0, 0);
    lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    return btn;
}

/* Hairline between list rows: iOS 6 uses a light rule over black. */
static void make_sep(lv_obj_t *parent, lv_coord_t x, lv_coord_t y,
                     lv_coord_t w, uint32_t color)
{
    lv_obj_t *sep = lv_obj_create(parent);
    lv_obj_set_pos(sep, x, y);
    lv_obj_set_size(sep, w, 1);
    lv_obj_set_style_bg_color(sep, lv_color_hex((int)color), 0);
    lv_obj_set_style_bg_opa(sep, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(sep, 0, 0);
    lv_obj_set_style_radius(sep, 0, 0);
    lv_obj_set_style_pad_all(sep, 0, 0);
    lv_obj_clear_flag(sep, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(sep, LV_OBJ_FLAG_CLICKABLE);
}

/* Slider groove: dark inside with a light rule along the bottom, i.e. the
 * iOS 6 inset track. */
static lv_obj_t *make_track(lv_obj_t *parent, lv_coord_t x, lv_coord_t y,
                            lv_coord_t w, lv_coord_t h)
{
    lv_obj_t *track = make_panel(parent, x, y, w, h, TT_TRACK, 0x565656,
                                 h / 2);
    lv_obj_set_style_border_color(track, lv_color_hex(TT_BLACK), 0);
    return track;
}

/* Chrome knob: sphere shading is a light disc with a darker rim and a small
 * white catchlight, which is how iOS 6 draws the slider thumb. */
static lv_obj_t *make_knob(lv_obj_t *parent, lv_coord_t x, lv_coord_t y)
{
    lv_obj_t *knob = make_panel(parent, x, y, TT_KNOB, TT_KNOB,
                                TT_CHROME_HI, TT_CHROME_LO, LV_RADIUS_CIRCLE);
    lv_obj_set_style_border_color(knob, lv_color_hex(TT_CHROME_BD), 0);

    lv_obj_t *catch = lv_obj_create(knob);
    lv_obj_set_pos(catch, 3, 2);
    lv_obj_set_size(catch, TT_KNOB - 6, 4);
    lv_obj_set_style_radius(catch, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(catch, lv_color_hex(TT_TEXT), 0);
    lv_obj_set_style_bg_opa(catch, LV_OPA_60, 0);
    lv_obj_set_style_border_width(catch, 0, 0);
    lv_obj_set_style_pad_all(catch, 0, 0);
    lv_obj_clear_flag(catch, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(catch, LV_OBJ_FLAG_CLICKABLE);
    return knob;
}

static lv_obj_t *make_circle(lv_obj_t *parent, lv_coord_t size,
                             lv_coord_t x, lv_coord_t y,
                             uint32_t background, uint32_t border,
                             lv_coord_t border_width)
{
    lv_obj_t *circle = lv_obj_create(parent);
    lv_obj_set_size(circle, size, size);
    lv_obj_set_pos(circle, x, y);
    lv_obj_set_style_radius(circle, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(circle, lv_color_hex((int)background), 0);
    lv_obj_set_style_bg_opa(circle,
        background == 0 ? LV_OPA_TRANSP : LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(circle, border_width, 0);
    lv_obj_set_style_border_color(circle, lv_color_hex((int)border), 0);
    lv_obj_set_style_pad_all(circle, 0, 0);
    lv_obj_clear_flag(circle, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(circle, LV_OBJ_FLAG_CLICKABLE);
    return circle;
}

static lv_obj_t *make_label(lv_obj_t *parent, const char *text,
                            lv_coord_t x, lv_coord_t y, lv_coord_t width,
                            lv_coord_t height, uint32_t color,
                            const lv_font_t *font, lv_text_align_t align)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_pos(label, x, y);
    lv_obj_set_width(label, width);
    if (height > 0) lv_obj_set_height(label, height);
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(label, align, 0);
    lv_obj_set_style_text_color(label, lv_color_hex((int)color), 0);
    lv_obj_set_style_text_font(label, font, 0);
    return label;
}

/* ── Platter ─────────────────────────────────────
 * Panel origin (5,16); the platter is a 96 px ring at (16,2) inside it, so
 * the record centre in panel coordinates is (64,50).
 *
 * The needle is an lv_line over a caller-owned two-point array: LVGL draws
 * the segment straight into the parent layer, so it costs one small draw
 * task and no buffer.  Do NOT go back to a rotated widget — any
 * transform_rotation makes LVGL classify the object as
 * LV_LAYER_TYPE_TRANSFORM and render it through an off-screen layer
 * allocated from the LVGL pool on every redraw; when that allocation fails
 * (the pool sits at ~92 %) lv_refr's flush loop waits forever for a draw
 * task the renderer keeps declining, and the watchdog resets the board.
 *
 * Only the swept wedge is invalidated, not the whole record. */
static void needle_place(float deg)
{
    if (!s_needle) return;
    float rad = (deg - 90.0f) * 0.017453293f;   /* 0° = 12 o'clock */
    lv_coord_t tip_x = (lv_coord_t)lroundf(TT_PLATTER_CX +
                                           cosf(rad) * TT_NEEDLE_LEN);
    lv_coord_t tip_y = (lv_coord_t)lroundf(TT_PLATTER_CY +
                                           sinf(rad) * TT_NEEDLE_LEN);

    lv_coord_t x1 = LV_MIN(TT_PLATTER_CX, LV_MIN((lv_coord_t)s_needle_prev.x,
                                                 tip_x));
    lv_coord_t y1 = LV_MIN(TT_PLATTER_CY, LV_MIN((lv_coord_t)s_needle_prev.y,
                                                 tip_y));
    lv_coord_t x2 = LV_MAX(TT_PLATTER_CX, LV_MAX((lv_coord_t)s_needle_prev.x,
                                                 tip_x));
    lv_coord_t y2 = LV_MAX(TT_PLATTER_CY, LV_MAX((lv_coord_t)s_needle_prev.y,
                                                 tip_y));

    s_needle_pts[1].x = tip_x;
    s_needle_pts[1].y = tip_y;
    s_needle_prev = s_needle_pts[1];

    lv_area_t coords;
    lv_obj_get_coords(s_needle, &coords);
    lv_area_t dirty = {
        .x1 = coords.x1 + x1 - TT_NEEDLE_W,
        .y1 = coords.y1 + y1 - TT_NEEDLE_W,
        .x2 = coords.x1 + x2 + TT_NEEDLE_W,
        .y2 = coords.y1 + y2 + TT_NEEDLE_W,
    };
    lv_obj_invalidate_area(s_needle, &dirty);
}

static void needle_color(bool playing)
{
    if (!s_needle) return;
    lv_obj_set_style_line_color(s_needle,
        lv_color_hex(playing ? TT_TEXT : TT_DIM), 0);
}

static void create_platter(lv_obj_t *deck)
{
    s_arc = lv_arc_create(deck);
    lv_obj_set_size(s_arc, TT_PLATTER_SIZE, TT_PLATTER_SIZE);
    lv_obj_set_pos(s_arc, TT_PLATTER_CX - TT_PLATTER_SIZE / 2,
                   TT_PLATTER_CY - TT_PLATTER_SIZE / 2);
    lv_arc_set_rotation(s_arc, 270);
    lv_arc_set_bg_angles(s_arc, 0, 360);
    lv_arc_set_range(s_arc, 0, 359);
    lv_arc_set_value(s_arc, 0);
    lv_obj_remove_style(s_arc, NULL, LV_PART_KNOB);
    lv_obj_clear_flag(s_arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_opa(s_arc, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_arc, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_arc, 0, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_arc, 4, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_arc, 4, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(s_arc, true, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_arc, lv_color_hex(0x2C2C2C), LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_arc, lv_color_hex(TT_ACCENT), LV_PART_INDICATOR);

    /* Record: black vinyl, two chrome grooves, a silver label and a spindle
     * — the iOS 6 chrome vocabulary applied to a platter. */
    make_circle(deck, 88, TT_PLATTER_CX - 44, TT_PLATTER_CY - 44,
                0x060606, 0x5A5A5A, 1);
    make_circle(deck, 74, TT_PLATTER_CX - 37, TT_PLATTER_CY - 37,
                0, 0x2E2E2E, 1);
    make_circle(deck, 62, TT_PLATTER_CX - 31, TT_PLATTER_CY - 31,
                0, 0x242424, 1);
    lv_obj_t *label = make_panel(deck, TT_PLATTER_CX - 13, TT_PLATTER_CY - 13,
                                 26, 26, 0xC4C4C4, 0x7A7A7A,
                                 LV_RADIUS_CIRCLE);
    lv_obj_set_style_border_color(label, lv_color_hex(0x4A4A4A), 0);
    /* Label shine, so the centre catches the same light as the buttons. */
    lv_obj_t *shine = lv_obj_create(label);
    lv_obj_set_pos(shine, 4, 3);
    lv_obj_set_size(shine, 18, 7);
    lv_obj_set_style_radius(shine, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(shine, lv_color_hex(TT_TEXT), 0);
    lv_obj_set_style_bg_opa(shine, LV_OPA_50, 0);
    lv_obj_set_style_border_width(shine, 0, 0);
    lv_obj_set_style_pad_all(shine, 0, 0);
    lv_obj_clear_flag(shine, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(shine, LV_OBJ_FLAG_CLICKABLE);

    s_needle = lv_line_create(deck);
    lv_obj_set_pos(s_needle, 0, 0);
    lv_obj_set_size(s_needle, TT_DECK_W, TT_DECK_H);   /* fixed frame */
    lv_obj_clear_flag(s_needle, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(s_needle, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_line_width(s_needle, TT_NEEDLE_W, 0);
    lv_obj_set_style_line_rounded(s_needle, true, 0);
    lv_obj_set_style_line_color(s_needle, lv_color_hex(TT_DIM), 0);
    s_needle_pts[0].x = TT_PLATTER_CX;
    s_needle_pts[0].y = TT_PLATTER_CY;
    s_needle_pts[1].x = TT_PLATTER_CX;
    s_needle_pts[1].y = TT_PLATTER_CY - TT_NEEDLE_LEN;
    s_needle_prev = s_needle_pts[1];
    lv_line_set_points_mutable(s_needle, s_needle_pts, 2);

    make_circle(deck, 8, TT_PLATTER_CX - 4, TT_PLATTER_CY - 4,
                0xB4B4B4, 0x3A3A3A, 1);
}

void dj_mixer_page_create(lv_obj_t *parent)
{
    s_file_font = lv_font_montserrat_16;
    s_file_font.fallback = &font_noto_cjk_16;

    lv_obj_set_style_pad_all(parent, 0, 0);
    lv_obj_set_scrollbar_mode(parent, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_bg_color(parent, lv_color_hex(TT_BLACK), 0);
    lv_obj_set_style_bg_opa(parent, LV_OPA_COVER, 0);

    /* ── Title strip ─────────────────────────────
     * Solid, not a gradient: it reads as the same flat title row the other
     * pages use, with the two chrome tiles as the only raised elements. */
    lv_obj_t *nav = lv_obj_create(parent);
    lv_obj_set_pos(nav, 0, 0);
    lv_obj_set_size(nav, 428, TT_NAV_H);
    lv_obj_set_style_bg_color(nav, lv_color_hex(TT_NAV_SOLID), 0);
    lv_obj_set_style_bg_opa(nav, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(nav, 0, 0);
    lv_obj_set_style_radius(nav, 0, 0);
    lv_obj_set_style_pad_all(nav, 0, 0);
    lv_obj_clear_flag(nav, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(nav, LV_OBJ_FLAG_CLICKABLE);
    make_sep(nav, 0, TT_NAV_H - 1, 428, TT_BLACK);

    /* Title and AUX hints in the house style the other pages use: accent
     * title top-left, muted key hints on the right. */
    make_label(nav, "Turntable", 2, 4, 130, 17, TT_ACCENT,
               &lv_font_montserrat_14, LV_TEXT_ALIGN_LEFT);
    make_label(nav, "AUX1 NEXT  AUX2 FILES  AUX3 PLAY/STOP", 84, 5, 313, 15,
               TT_MUTED, &lv_font_montserrat_12, LV_TEXT_ALIGN_RIGHT);

    /* Album-art tile beside the title, sized to the bar.  The note is drawn
     * from primitives: Montserrat has no U+266A, and a missing glyph renders
     * as a box. */
    lv_obj_t *art = make_chrome_button(nav, 401, 1, 24, 24);
    make_circle(art, 8, 3, 12, 0x333333, 0x333333, 0);
    make_panel(art, 9, 2, 2, 13, 0x333333, 0x333333, 0);
    make_panel(art, 11, 2, 5, 4, 0x333333, 0x333333, 0);

    /* ── Left card: iOS 6 grouped list ─────────── */
    lv_obj_t *info = make_panel(parent, TT_INFO_X, TT_INFO_Y, TT_INFO_W,
                                TT_CARD_H, TT_CARD_HI, TT_CARD_LO, 6);
    lv_obj_set_style_border_color(info, lv_color_hex(TT_BLACK), 0);

    /* row 1 — file name */
    s_file = make_label(info, "SCANNING SD...", TT_PAD, 5, TT_ROW_W, 26,
                        TT_TEXT, &s_file_font, LV_TEXT_ALIGN_LEFT);
    /* Long names marquee instead of truncating with "..." */
    lv_label_set_long_mode(s_file, LV_LABEL_LONG_SCROLL_CIRCULAR);
    make_sep(info, 0, 29, TT_INFO_W, TT_BLACK);
    make_sep(info, TT_PAD, 30, TT_ROW_W, TT_SEP);

    /* row 2 — elapsed / length, transport state on the right */
    s_play_tri = make_circle(info, 7, TT_PAD + 1, 38, TT_ACCENT, TT_ACCENT, 0);
    lv_obj_add_flag(s_play_tri, LV_OBJ_FLAG_HIDDEN);

    s_info = make_label(info, "POS --", TT_PAD + 13, 32, 140, 20, TT_TEXT,
                        &lv_font_montserrat_16, LV_TEXT_ALIGN_LEFT);
    s_state_deck = make_label(info, "READY", TT_PAD, 34, TT_ROW_W, 17, TT_MUTED,
                              &lv_font_montserrat_12, LV_TEXT_ALIGN_RIGHT);
    make_sep(info, 0, 53, TT_INFO_W, TT_BLACK);
    make_sep(info, TT_PAD, 54, TT_ROW_W, TT_SEP);

    /* row 3 — transport progress slider */
    s_progress = lv_bar_create(info);
    lv_obj_set_size(s_progress, TT_ROW_W, 8);
    lv_obj_set_pos(s_progress, TT_PAD, 60);
    lv_bar_set_range(s_progress, 0, 1000);
    lv_bar_set_value(s_progress, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_progress, lv_color_hex(TT_TRACK), LV_PART_MAIN);
    lv_obj_set_style_bg_grad_color(s_progress, lv_color_hex(0x565656),
                                   LV_PART_MAIN);
    lv_obj_set_style_bg_grad_dir(s_progress, LV_GRAD_DIR_VER, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_progress, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_progress, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(s_progress, lv_color_hex(TT_BLACK),
                                  LV_PART_MAIN);
    lv_obj_set_style_radius(s_progress, 4, LV_PART_MAIN);
    lv_obj_set_style_radius(s_progress, 4, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_progress, lv_color_hex(TT_CHROME_HI),
                              LV_PART_INDICATOR);
    lv_obj_set_style_bg_grad_color(s_progress, lv_color_hex(TT_CHROME_LO),
                                   LV_PART_INDICATOR);
    lv_obj_set_style_bg_grad_dir(s_progress, LV_GRAD_DIR_VER,
                                 LV_PART_INDICATOR);
    s_prog_knob = make_knob(info, TT_PAD - TT_KNOB / 2, 58);

    /* row 4 — pitch: label left, value right (the deck's big number) */
    make_label(info, "PITCH  (M0)", TT_PAD, 80, 110, 16, TT_MUTED,
               &lv_font_montserrat_12, LV_TEXT_ALIGN_LEFT);
    s_pitch_value = make_label(info, "0%", TT_PAD + 110, 70, TT_ROW_W - 110, 0,
                               TT_TEXT, &lv_font_montserrat_22,
                               LV_TEXT_ALIGN_RIGHT);

    /* row 5 — pitch slider, filled from the centre detent */
    lv_obj_t *rail = make_track(info, TT_PAD, 100, TT_ROW_W, 8);
    s_pitch_fill = lv_obj_create(rail);
    lv_obj_set_size(s_pitch_fill, 2, 4);
    lv_obj_set_pos(s_pitch_fill, TT_PITCH_SPAN, 2);
    lv_obj_set_style_bg_color(s_pitch_fill, lv_color_hex(TT_TEXT), 0);
    lv_obj_set_style_bg_opa(s_pitch_fill, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_pitch_fill, 0, 0);
    lv_obj_set_style_radius(s_pitch_fill, 2, 0);
    lv_obj_set_style_pad_all(s_pitch_fill, 0, 0);
    lv_obj_clear_flag(s_pitch_fill, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(s_pitch_fill, LV_OBJ_FLAG_CLICKABLE);
    s_pitch_knob = make_knob(info, TT_PAD + TT_PITCH_SPAN - TT_KNOB / 2, 98);

    /* ── Right card: the record ────────────────── */
    lv_obj_t *deck = make_panel(parent, TT_DECK_X, TT_DECK_Y, TT_DECK_W,
                                TT_DECK_H, 0x141414, 0x000000, 6);
    lv_obj_set_style_border_color(deck, lv_color_hex(TT_BLACK), 0);
    create_platter(deck);
}

void dj_mixer_page_update(const dj_mixer_view_t *view)
{
    if (!view || !lvgl_port_lock(0)) return;

    uint32_t total = view->total_frames;
    uint32_t current = view->current_frame;
    if (current > total) current = total;
    int progress = total > 0 ? (int)(((uint64_t)current * 359U) / total) : 0;

    if (s_arc && progress != s_last_arc) {
        s_last_arc = progress;
        lv_arc_set_value(s_arc, progress);
    }

    int32_t rotation = (int32_t)(view->platter_deg * 10.0f) % 3600;
    if (rotation < 0) rotation += 3600;
    if (rotation != s_last_rotation) {
        s_last_rotation = rotation;
        needle_place(view->platter_deg);
    }
    int8_t playing = view->is_playing ? 1 : 0;
    if (playing != s_last_playing) {
        s_last_playing = playing;
        needle_color(playing);
        /* iOS 6 marks the now-playing row with a blue triangle. */
        if (s_play_tri) {
            if (playing) lv_obj_clear_flag(s_play_tri, LV_OBJ_FLAG_HIDDEN);
            else         lv_obj_add_flag(s_play_tri, LV_OBJ_FLAG_HIDDEN);
        }
    }

    if (s_file) {
        const char *name = view->file;
        if (!name || !name[0]) name = "NO TRACK";
        if (strcmp(s_last_file, name) != 0) {
            strncpy(s_last_file, name, sizeof(s_last_file) - 1);
            s_last_file[sizeof(s_last_file) - 1] = '\0';
            lv_label_set_text(s_file, name);
        }
    }

    const char *state = "READY";
    uint32_t state_color = TT_MUTED;
    if (view->is_loading) {
        state = "LOADING";  state_color = TT_WARN;
    } else if (view->is_playing) {
        state = "PLAYING";  state_color = TT_ACCENT;
    } else if (view->at_end) {
        state = "END";      state_color = TT_WARN;
    } else if (view->is_loaded && !view->transport_on) {
        state = current == 0 ? "CUED" : "PAUSED";
        state_color = TT_BLUE;
    } else if (view->is_loaded) {
        /* Motor stopped but the deck is still live: the platter can be
         * scratched by hand, like a turntable with the motor off. */
        state = "LIVE";     state_color = TT_BLUE;
    } else if (!view->list_ready) {
        state = "SCANNING"; state_color = TT_MUTED;
    } else if (view->file_count == 0) {
        state = "NO TRACK"; state_color = TT_MUTED;
    }
    if (strcmp(s_last_state, state) != 0) {
        strncpy(s_last_state, state, sizeof(s_last_state) - 1);
        s_last_state[sizeof(s_last_state) - 1] = '\0';
        if (s_state_deck) {
            lv_label_set_text(s_state_deck, state);
            lv_obj_set_style_text_color(s_state_deck,
                                        lv_color_hex((int)state_color), 0);
        }
    }

    uint32_t percent = total > 0
        ? (uint32_t)(((uint64_t)current * 100U) / total) : 0;
    uint32_t rate = view->sample_rate;
    if (s_progress) {
        int32_t value = (int32_t)(percent * 10U);
        if (value != s_last_progress) {
            s_last_progress = value;
            lv_bar_set_value(s_progress, value, LV_ANIM_OFF);
            if (s_prog_knob) {
                /* Knob centre travels the full track width, so it lands on
                 * the groove's end at 100 %. */
                lv_obj_set_x(s_prog_knob,
                             TT_PAD - TT_KNOB / 2 +
                             (lv_coord_t)(((int32_t)value * TT_ROW_W) / 1000));
            }
        }
    }
    if (s_info) {
        char info[32];
        if (total > 0 && rate > 0) {
            char elapsed[14], length[14];
            bool tenths = (total / rate) < 10U;
            fmt_time(elapsed, sizeof(elapsed), current, rate, tenths);
            fmt_time(length, sizeof(length), total, rate, tenths);
            snprintf(info, sizeof(info), "%s / %s", elapsed, length);
        } else if (total > 0) {
            snprintf(info, sizeof(info), "POS %lu%%", (unsigned long)percent);
        } else if (view->file_count > 0) {
            snprintf(info, sizeof(info), "FILE %u / %u   POS --",
                     (unsigned)(view->cursor + 1),
                     (unsigned)view->file_count);
        } else {
            snprintf(info, sizeof(info), "POS --");
        }
        if (strcmp(s_last_info, info) != 0) {
            strncpy(s_last_info, info, sizeof(s_last_info) - 1);
            s_last_info[sizeof(s_last_info) - 1] = '\0';
            lv_label_set_text(s_info, info);
        }
    }

    int pitch = view->pitch_pct;
    if (pitch < -50) pitch = -50;
    if (pitch > 50) pitch = 50;
    if (pitch != s_last_pitch) {
        s_last_pitch = pitch;
        uint32_t color = pitch > 0 ? TT_ACCENT
                       : (pitch < 0 ? TT_NEG : TT_TEXT);
        if (s_pitch_value) {
            if (pitch == 0) lv_label_set_text(s_pitch_value, "0%");
            else lv_label_set_text_fmt(s_pitch_value, "%+d%%", pitch);
            lv_obj_set_style_text_color(s_pitch_value,
                                        lv_color_hex((int)color), 0);
        }
        if (s_pitch_fill) {
            int width = abs(pitch) * TT_PITCH_SPAN / 50;
            if (width < 2) width = 2;
            int x = pitch >= 0 ? TT_PITCH_SPAN : TT_PITCH_SPAN - width;
            lv_obj_set_pos(s_pitch_fill, x, 2);
            lv_obj_set_width(s_pitch_fill, width);
            lv_obj_set_style_bg_color(s_pitch_fill,
                                      lv_color_hex((int)color), 0);
        }
        if (s_pitch_knob) {
            /* Knob sits on the leading edge of the fill, like an iOS 6
             * slider thumb rather than a bar. */
            int width = abs(pitch) * TT_PITCH_SPAN / 50;
            int edge = pitch >= 0 ? TT_PITCH_SPAN + width
                                  : TT_PITCH_SPAN - width;
            lv_obj_set_x(s_pitch_knob,
                         TT_PAD + edge - TT_KNOB / 2);
        }
    }

    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}
