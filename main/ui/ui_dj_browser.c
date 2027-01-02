/*
 * ui_dj_browser.c — track picker for the Turntable page, iOS 6 iPod styling
 *
 * Sibling of ui_dj_mixer.c and drawn with the same vocabulary: a solid title
 * strip carrying the accent title, the key hints and the album-art tile, a
 * grouped-list card on the left holding the file rows, and a card on the right
 * with the library count, the load state and the key legend.
 *
 * Left: DJ_BROWSER_ROWS file rows; the cursor row is tinted iOS blue and the
 * row holding the loaded file keeps the accent colour.  Right: count, state,
 * legend.
 */
#include "ui/ui_dj_browser.h"
#include "esp_lvgl_port.h"

#define TT_ACCENT     0x1E7CF2
#define TT_MUTED      0x9C9C9C
#define TT_TEXT       0xFFFFFF
#define TT_WARN       0xFFB93C
#define TT_DIM        0x606060
#define TT_BLACK      0x000000
#define TT_NAV_SOLID  0x1C1C1C
#define TT_CARD_HI    0x272727
#define TT_CARD_LO    0x0E0E0E
#define TT_SEP        0x3C3C3C
#define TT_CHROME     0xC8C8C8

#define C_ROW_SEL_BG  0x17395E   /* iOS 6 list selection */

#define TT_NAV_H      26
#define TT_CARD_Y     28
#define TT_CARD_H     114
#define TT_ROW_H      18        /* 6 rows x 18 + 2 px inset = 110 of 112  */
#define TT_LIST_TOP   2
#define TT_LIST_X     2
#define TT_LIST_W     288
#define TT_SIDE_X     292
#define TT_SIDE_W     134
#define TT_PAD        8

LV_FONT_DECLARE(font_noto_cjk_16);

static lv_obj_t *s_row[DJ_BROWSER_ROWS];
static lv_obj_t *s_name[DJ_BROWSER_ROWS];
static lv_obj_t *s_count;
static lv_obj_t *s_status;
/* Montserrat 16 with the matching 16 px Noto CJK fallback: SD file names can
 * carry accented Latin and Chinese characters Montserrat has no glyphs for,
 * and the fallback must be the same pixel size so Chinese names don't render
 * smaller than Latin ones. */
static lv_font_t s_name_font;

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
    lv_obj_set_pos(panel, x, y);
    lv_obj_set_size(panel, w, h);
    gloss(panel, hi, lo);
    lv_obj_set_style_border_width(panel, 1, 0);
    lv_obj_set_style_border_color(panel, lv_color_hex(TT_BLACK), 0);
    lv_obj_set_style_radius(panel, radius, 0);
    lv_obj_set_style_pad_all(panel, 0, 0);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_CLICKABLE);
    return panel;
}

static void make_sep(lv_obj_t *parent, lv_coord_t x, lv_coord_t y,
                     lv_coord_t w)
{
    lv_obj_t *sep = lv_obj_create(parent);
    lv_obj_set_pos(sep, x, y);
    lv_obj_set_size(sep, w, 1);
    lv_obj_set_style_bg_color(sep, lv_color_hex(TT_SEP), 0);
    lv_obj_set_style_bg_opa(sep, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(sep, 0, 0);
    lv_obj_set_style_radius(sep, 0, 0);
    lv_obj_set_style_pad_all(sep, 0, 0);
    lv_obj_clear_flag(sep, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(sep, LV_OBJ_FLAG_CLICKABLE);
}

static lv_obj_t *make_label(lv_obj_t *parent, const char *text,
                            uint32_t color, const lv_font_t *font)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_color(label, lv_color_hex((int)color), 0);
    lv_obj_set_style_text_font(label, font, 0);
    return label;
}

void dj_browser_page_create(lv_obj_t *parent)
{
    s_name_font = lv_font_montserrat_16;
    s_name_font.fallback = &font_noto_cjk_16;

    lv_obj_set_style_pad_all(parent, 0, 0);
    lv_obj_set_scrollbar_mode(parent, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_bg_color(parent, lv_color_hex(TT_BLACK), 0);
    lv_obj_set_style_bg_opa(parent, LV_OPA_COVER, 0);

    /* ── Title strip ───────────────────────────── */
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

    lv_obj_t *title = make_label(nav, "Turntable Files", TT_ACCENT,
                                 &lv_font_montserrat_14);
    lv_obj_set_pos(title, 2, 4);

    lv_obj_t *hint = make_label(nav,
        "M0 SCROLL  AUX3 LOAD  AUX2 BACK", TT_MUTED,
        &lv_font_montserrat_12);
    lv_obj_set_pos(hint, 118, 5);
    lv_obj_set_width(hint, 279);
    lv_obj_set_height(hint, 15);
    lv_label_set_long_mode(hint, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_RIGHT, 0);

    /* Album-art tile, sized to the strip — same as the Turntable page.  The
     * note is drawn from primitives (Montserrat has no U+266A). */
    lv_obj_t *art = make_panel(nav, 401, 1, 24, 24, TT_CHROME, TT_CHROME, 4);
    lv_obj_set_style_border_color(art, lv_color_hex(0x3A3A3A), 0);
    lv_obj_t *note[3] = {
        make_panel(art, 3, 12, 8, 8, 0x333333, 0x333333, LV_RADIUS_CIRCLE),
        make_panel(art, 9, 2, 2, 13, 0x333333, 0x333333, 0),
        make_panel(art, 11, 2, 5, 4, 0x333333, 0x333333, 0),
    };
    for (int i = 0; i < 3; i++) {
        lv_obj_set_style_border_width(note[i], 0, 0);
    }

    /* ── File list card ────────────────────────── */
    /* No clip_corner here: it makes LVGL render the children into ARGB layer
     * buffers, and a failed layer alloc wedges the refresh loop for good.
     * The rows are inset 2 px instead, which keeps their square corners
     * inside the card's 6 px rounded outline. */
    lv_obj_t *list = make_panel(parent, TT_LIST_X, TT_CARD_Y, TT_LIST_W,
                                TT_CARD_H, TT_CARD_HI, TT_CARD_LO, 6);
    for (int i = 0; i < DJ_BROWSER_ROWS; i++) {
        lv_obj_t *row = lv_obj_create(list);
        s_row[i] = row;
        lv_obj_set_pos(row, 2, TT_LIST_TOP + i * TT_ROW_H);
        lv_obj_set_size(row, TT_LIST_W - 6, TT_ROW_H);
        lv_obj_set_style_bg_color(row, lv_color_hex(C_ROW_SEL_BG), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_radius(row, 0, 0);
        lv_obj_set_style_pad_all(row, 0, 0);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_scrollbar_mode(row, LV_SCROLLBAR_MODE_OFF);

        s_name[i] = make_label(row, "", TT_MUTED, &s_name_font);
        lv_obj_set_width(s_name[i], TT_LIST_W - 24);
        lv_obj_set_height(s_name[i], TT_ROW_H);
        lv_label_set_long_mode(s_name[i], LV_LABEL_LONG_DOT);
        lv_obj_align(s_name[i], LV_ALIGN_LEFT_MID, 8, 0);

        if (i < DJ_BROWSER_ROWS - 1) {
            make_sep(list, TT_PAD, TT_LIST_TOP + (i + 1) * TT_ROW_H - 1,
                     TT_LIST_W - 2 * TT_PAD);
        }
    }

    /* ── Library card ──────────────────────────── */
    lv_obj_t *side = make_panel(parent, TT_SIDE_X, TT_CARD_Y, TT_SIDE_W,
                                TT_CARD_H, TT_CARD_HI, TT_CARD_LO, 6);

    lv_obj_t *wav = make_label(side, "TRACK LIBRARY", TT_MUTED,
                               &lv_font_montserrat_12);
    lv_obj_set_pos(wav, TT_PAD, 1);
    make_sep(side, TT_PAD, 18, TT_SIDE_W - 2 * TT_PAD);

    s_count = make_label(side, "0 FILES ON SD", TT_TEXT,
                         &lv_font_montserrat_14);
    lv_obj_set_pos(s_count, TT_PAD, 20);
    lv_obj_set_width(s_count, TT_SIDE_W - 2 * TT_PAD);
    lv_obj_set_height(s_count, 18);
    lv_label_set_long_mode(s_count, LV_LABEL_LONG_DOT);

    s_status = make_label(side, "SELECT", TT_MUTED, &lv_font_montserrat_16);
    lv_obj_set_pos(s_status, TT_PAD, 39);
    lv_obj_set_width(s_status, TT_SIDE_W - 2 * TT_PAD);
    lv_obj_set_height(s_status, 20);
    lv_label_set_long_mode(s_status, LV_LABEL_LONG_DOT);

    make_sep(side, TT_PAD, 62, TT_SIDE_W - 2 * TT_PAD);

    lv_obj_t *a1 = make_label(side, "AUX3 LOAD+PLAY", TT_ACCENT,
                              &lv_font_montserrat_12);
    lv_obj_set_pos(a1, TT_PAD, 65);
    lv_obj_t *a2 = make_label(side, "AUX1 NEXT", TT_MUTED,
                              &lv_font_montserrat_12);
    lv_obj_set_pos(a2, TT_PAD, 80);
    lv_obj_t *a3 = make_label(side, "AUX2 BACK", TT_MUTED,
                              &lv_font_montserrat_12);
    lv_obj_set_pos(a3, TT_PAD, 95);
}

void dj_browser_page_update(const dj_browser_view_t *view)
{
    if (!view || !s_row[0] || !lvgl_port_lock(0)) return;

    for (int i = 0; i < DJ_BROWSER_ROWS; i++) {
        const char *text = view->rows[i] ? view->rows[i] : "";
        bool sel = (i == (int)view->cursor_row) && text[0] != '\0';
        bool loaded = (i == (int)view->loaded_row);

        lv_label_set_text(s_name[i], text);
        lv_obj_set_style_text_color(s_name[i],
            lv_color_hex(sel ? TT_TEXT : (loaded ? TT_ACCENT : TT_MUTED)), 0);
        lv_obj_set_style_bg_opa(s_row[i],
            sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }

    if (view->loading) {
        lv_label_set_text(s_count, "LOADING...");
        lv_obj_set_style_text_color(s_count, lv_color_hex(TT_WARN), 0);
    } else if (!view->card_present) {
        lv_label_set_text(s_count, "NO SD CARD");
        lv_obj_set_style_text_color(s_count, lv_color_hex(TT_WARN), 0);
    } else if (view->count > 0) {
        lv_label_set_text_fmt(s_count, "%u %s ON SD", (unsigned)view->count,
                              view->count == 1 ? "FILE" : "FILES");
        lv_obj_set_style_text_color(s_count, lv_color_hex(TT_TEXT), 0);
    } else {
        lv_label_set_text(s_count, "NO TRACKS");
        lv_obj_set_style_text_color(s_count, lv_color_hex(TT_DIM), 0);
    }

    if (view->loading) {
        lv_label_set_text(s_status, "LOADING");
        lv_obj_set_style_text_color(s_status, lv_color_hex(TT_WARN), 0);
    } else if (view->loaded) {
        lv_label_set_text(s_status, "LOADED");
        lv_obj_set_style_text_color(s_status, lv_color_hex(TT_ACCENT), 0);
    } else if (view->count > 0) {
        lv_label_set_text(s_status, "SELECT");
        lv_obj_set_style_text_color(s_status, lv_color_hex(TT_MUTED), 0);
    } else {
        lv_label_set_text(s_status, "-");
        lv_obj_set_style_text_color(s_status, lv_color_hex(TT_DIM), 0);
    }

    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}
