/*
 * ui_beat_sampler.c — Beat & Sampler page: 13-key kit map
 *
 * Layout: title row ("BEAT & SAMPLER") · AUX1/AUX2 description line ·
 * piano keyboard (7 white + 5 real black keys + the C-HIGH white key
 * flush after B) · bottom cursor detail line (slot #, name, format).
 * Each pad shows its slot NAME at the key bottom; whites are real white
 * keys (dark labels), blacks real black keys (light labels).
 */
#include "ui_beat_sampler.h"
#include "esp_lvgl_port.h"
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#define C_TEXT_IDLE    0x7A7F8C
#define C_TEXT_DIM     0x42506A
#define C_ACCENT       0x00FFCC
#define C_SEL_BORDER   0x00FFCC

/* Real piano colors: whites = ivory with dark labels, blacks = near-black
 * with light labels.  Selection keeps the teal accent (border + tint). */
#define C_WHITE_BG     0xFFFDF6
#define C_WHITE_BORDER 0x8C919D
#define C_WHITE_SEL_BG 0xC9FBEE
#define C_WHITE_TEXT   0x23272F
#define C_WHITE_DIM    0x9AA0AC
#define C_WHITE_ACCENT 0x00A184
#define C_BLACK_BG     0x0B0D12
#define C_BLACK_BORDER 0x000000
#define C_BLACK_SEL_BG 0x11382E
#define C_BLACK_TEXT   0xE8ECF4
#define C_BLACK_DIM    0x66707F
#define C_BLACK_ACCENT 0x00FFCC

typedef struct { int16_t x, y, w, h; } bs_geom_t;

/* 0..11 = piano keys C..B (blacks overlap the whites and are created
 * last so they sit on top), 12 = C-HIGH key flush after B.  Whites are
 * 50 px wide on a 52 px pitch so C..C-HIGH span the full row: gap 2 px
 * everywhere, right margin 8 px.  Blacks are 38 px wide so the full
 * "#259" slot label (≈29 px at font 12) fits inside the 32 px label. */
static const bs_geom_t s_geom[BS_KEY_COUNT] = {
    {   6, 38, 50, 84 },   /* 0  C     */
    {  38, 38, 38, 50 },   /* 1  C#    */
    {  58, 38, 50, 84 },   /* 2  D     */
    {  90, 38, 38, 50 },   /* 3  D#    */
    { 110, 38, 50, 84 },   /* 4  E     */
    { 162, 38, 50, 84 },   /* 5  F     */
    { 194, 38, 38, 50 },   /* 6  F#    */
    { 214, 38, 50, 84 },   /* 7  G     */
    { 246, 38, 38, 50 },   /* 8  G#    */
    { 266, 38, 50, 84 },   /* 9  A     */
    { 298, 38, 38, 50 },   /* 10 A#    */
    { 318, 38, 50, 84 },   /* 11 B     */
    { 370, 38, 50, 84 },   /* 12 C-HIGH */
};
static const bool s_is_black[BS_KEY_COUNT] = {
    false, true, false, true, false, false, true,
    false, true, false, true, false, false
};

static lv_obj_t *s_pad[BS_KEY_COUNT]  = { NULL };
static lv_obj_t *s_num[BS_KEY_COUNT]  = { NULL };  /* slot-name label */
static lv_obj_t *s_detail      = NULL;   /* "#258" or "-"        */
static lv_obj_t *s_detail_name = NULL;   /* patch name / - EMPTY - */
static lv_obj_t *s_fmt         = NULL;   /* "44.1k STEREO 0.28s"  */

/* Montserrat 14 with the Noto CJK fallback: SD sample names can hold
 * accented Latin and Chinese characters Montserrat has no glyphs for. */
LV_FONT_DECLARE(font_noto_cjk_14);
static lv_font_t s_name_font;

static lv_obj_t *bs_label(lv_obj_t *parent, const char *txt, uint32_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, txt);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
    return l;
}

static void bs_create_pad(lv_obj_t *parent, int i)
{
    const bs_geom_t *g = &s_geom[i];

    lv_obj_t *pad = lv_obj_create(parent);
    s_pad[i] = pad;
    lv_obj_set_size(pad, g->w, g->h);
    lv_obj_set_pos(pad, g->x, g->y);
    lv_obj_set_style_bg_color(pad,
        lv_color_hex(s_is_black[i] ? C_BLACK_BG : C_WHITE_BG), 0);
    lv_obj_set_style_bg_opa(pad, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(pad, 1, 0);
    lv_obj_set_style_border_color(pad,
        lv_color_hex(s_is_black[i] ? C_BLACK_BORDER : C_WHITE_BORDER), 0);
    lv_obj_set_style_radius(pad, 3, 0);
    lv_obj_set_style_pad_all(pad, 0, 0);
    lv_obj_clear_flag(pad, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(pad, LV_SCROLLBAR_MODE_OFF);

    s_num[i] = bs_label(pad, "-", s_is_black[i] ? C_BLACK_DIM : C_WHITE_DIM);
    /* Font 12 + a FIXED single-line height: LVGL's LONG_DOT only clips
     * (and dots) when the label height is constrained — with auto height
     * a long name wraps into a tall column and spills over the pad. */
    lv_obj_set_style_text_font(s_num[i], &lv_font_montserrat_12, 0);
    lv_obj_set_width(s_num[i], g->w - 6);
    lv_obj_set_height(s_num[i], 15);
    lv_label_set_long_mode(s_num[i], LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(s_num[i], LV_TEXT_ALIGN_CENTER, 0);
    /* Slot label sits where the note name used to be (key bottom). */
    lv_obj_align(s_num[i], LV_ALIGN_BOTTOM_MID, 0, s_is_black[i] ? -3 : -6);
}

void beat_sampler_page_create(lv_obj_t *parent)
{
    s_name_font = lv_font_montserrat_14;
    s_name_font.fallback = &font_noto_cjk_14;

    lv_obj_t *title = bs_label(parent, "BEAT & SAMPLER", C_ACCENT);
    lv_obj_set_pos(title, 1, -3);

    /* AUX action description — between the title and the keyboard. */
    lv_obj_t *hint2 = bs_label(parent,
        "AUX1: Load WAV to Patch  AUX2: Assign Patch to Keys", C_TEXT_IDLE);
    /* Font 12 + single-line DOT: the wording fits (~315 px) and the cap
     * keeps it from ever wrapping. */
    lv_obj_set_style_text_font(hint2, &lv_font_montserrat_12, 0);
    lv_obj_set_pos(hint2, 6, 17);
    lv_obj_set_width(hint2, 416);
    lv_obj_set_height(hint2, 15);
    lv_label_set_long_mode(hint2, LV_LABEL_LONG_DOT);

    /* Cursor detail line — moved to the bottom row. */
    s_detail = bs_label(parent, "-", C_ACCENT);
    lv_obj_set_pos(s_detail, 6, 124);
    lv_obj_set_width(s_detail, 102);
    lv_obj_set_height(s_detail, 16);
    lv_label_set_long_mode(s_detail, LV_LABEL_LONG_DOT);

    s_detail_name = bs_label(parent, "- EMPTY -", C_TEXT_DIM);
    lv_obj_set_style_text_font(s_detail_name, &s_name_font, 0);
    lv_obj_set_pos(s_detail_name, 110, 124);
    lv_obj_set_width(s_detail_name, 156);
    lv_obj_set_height(s_detail_name, 16);
    lv_label_set_long_mode(s_detail_name, LV_LABEL_LONG_DOT);

    /* Sample format + trimmed length for the cursor key (from Board C) */
    s_fmt = bs_label(parent, "-", C_TEXT_DIM);
    lv_obj_set_style_text_font(s_fmt, &lv_font_montserrat_12, 0);
    lv_obj_set_pos(s_fmt, 272, 125);
    lv_obj_set_width(s_fmt, 150);
    lv_obj_set_height(s_fmt, 15);
    lv_label_set_long_mode(s_fmt, LV_LABEL_LONG_DOT);

    /* Whites + C-HIGH first, blacks last so they render on top. */
    for (int i = 0; i < BS_KEY_COUNT; i++) {
        if (!s_is_black[i]) bs_create_pad(parent, i);
    }
    for (int i = 0; i < BS_KEY_COUNT; i++) {
        if (s_is_black[i]) bs_create_pad(parent, i);
    }
}

void beat_sampler_page_update(const beat_sampler_view_t *view)
{
    if (!s_pad[0] || !view) return;
    if (!lvgl_port_lock(0)) return;

    /* Pre-trim the pad labels for the pad widths (font 12 ≈ 6.3 px/char:
     * black pads 4 chars — "#259" fits in 34 px — white & C-HIGH 6). */
    static char s_trim[BS_KEY_COUNT][12];

    for (int i = 0; i < BS_KEY_COUNT; i++) {
        uint16_t slot  = view->slot[i];
        bool     empty = (slot == BS_SLOT_EMPTY);
        bool     sel   = (i == view->cursor);

        int maxc = (s_geom[i].w >= 48) ? 6 : 4;
        const char *lab = view->label[i] ? view->label[i] : "-";
        if ((int)strlen(lab) > maxc) {
            snprintf(s_trim[i], sizeof(s_trim[i]), "%.*s..", maxc - 2, lab);
        } else {
            snprintf(s_trim[i], sizeof(s_trim[i]), "%s", lab);
        }

        lv_obj_set_style_bg_color(s_pad[i], lv_color_hex(s_is_black[i]
            ? (sel ? C_BLACK_SEL_BG : C_BLACK_BG)
            : (sel ? C_WHITE_SEL_BG : C_WHITE_BG)), 0);
        lv_obj_set_style_border_color(s_pad[i], lv_color_hex(sel
            ? C_SEL_BORDER
            : (s_is_black[i] ? C_BLACK_BORDER : C_WHITE_BORDER)), 0);

        lv_label_set_text(s_num[i], s_trim[i]);
        lv_obj_set_style_text_color(s_num[i], lv_color_hex(empty
            ? (s_is_black[i] ? C_BLACK_DIM : C_WHITE_DIM)
            : (s_is_black[i] ? C_BLACK_ACCENT : C_WHITE_ACCENT)), 0);
    }

    /* Cursor detail line — slot number + full name (no note letter) */
    uint16_t sel = view->slot[view->cursor];
    char buf[16];
    if (sel == BS_SLOT_EMPTY) {
        snprintf(buf, sizeof(buf), "-");
    } else {
        snprintf(buf, sizeof(buf), "#%u", (unsigned)sel);
    }
    lv_label_set_text(s_detail, buf);
    lv_label_set_text(s_detail_name,
                      view->name ? view->name : "- EMPTY -");

    /* kHz / mono-stereo / trimmed duration (from Board C slot info) */
    lv_label_set_text(s_fmt, view->fmt ? view->fmt : "-");
    lv_obj_set_style_text_color(s_fmt,
        lv_color_hex(view->fmt_trimmed ? 0xFFB300
                     : (view->fmt && view->fmt[0] != '-') ? C_TEXT_IDLE
                                                          : C_TEXT_DIM), 0);

    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}
