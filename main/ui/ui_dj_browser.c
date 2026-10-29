/*
 * ui_dj_browser.c — single-list WAV picker for the Turntable page
 *
 * Left: 7 file rows with the selected row highlighted teal.  Right: file
 * count, loaded marker and the key/button legend.
 */
#include "ui/ui_dj_browser.h"
#include "esp_lvgl_port.h"

#define TT_ACCENT  0x00DDC5
#define TT_MUTED   0x7D8996
#define TT_TEXT    0xF2F5F7
#define TT_WARN    0xFFCC44
#define TT_DIM     0x42506A

#define C_ROW_BG       0x14161C
#define C_ROW_SEL_BG   0x123A2C
#define C_ROW_BORDER   0x2A2E38

static lv_obj_t *s_row[DJ_BROWSER_ROWS];
static lv_obj_t *s_name[DJ_BROWSER_ROWS];
static lv_obj_t *s_count;
static lv_obj_t *s_status;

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
    lv_obj_set_style_pad_all(parent, 0, 0);
    lv_obj_set_scrollbar_mode(parent, LV_SCROLLBAR_MODE_OFF);

    lv_obj_t *title = make_label(parent, "TURNTABLE FILES", TT_ACCENT,
                                 &lv_font_montserrat_14);
    lv_obj_set_pos(title, 1, -3);

    lv_obj_t *hint = make_label(parent,
        "M1 SCROLL   AUX1 LOAD+PLAY   AUX2 BACK", TT_MUTED,
        &lv_font_montserrat_12);
    lv_obj_set_pos(hint, 140, -2);
    lv_obj_set_width(hint, 285);
    lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_RIGHT, 0);

    lv_obj_t *wav = make_label(parent, "WAV", TT_ACCENT,
                               &lv_font_montserrat_14);
    lv_obj_set_pos(wav, 310, 14);

    s_count = make_label(parent, "0 FILES ON SD", TT_MUTED,
                         &lv_font_montserrat_12);
    lv_obj_set_pos(s_count, 310, 36);
    lv_obj_set_width(s_count, 116);
    lv_obj_set_height(s_count, 15);
    lv_label_set_long_mode(s_count, LV_LABEL_LONG_DOT);

    s_status = make_label(parent, "SELECT", TT_MUTED,
                          &lv_font_montserrat_12);
    lv_obj_set_pos(s_status, 310, 54);
    lv_obj_set_width(s_status, 116);
    lv_obj_set_height(s_status, 15);
    lv_label_set_long_mode(s_status, LV_LABEL_LONG_DOT);

    lv_obj_t *a1 = make_label(parent, "AUX1 LOAD+PLAY", TT_ACCENT,
                              &lv_font_montserrat_10);
    lv_obj_set_pos(a1, 306, 74);
    lv_obj_t *a2 = make_label(parent, "AUX2 BACK", TT_MUTED,
                              &lv_font_montserrat_10);
    lv_obj_set_pos(a2, 306, 88);
    lv_obj_t *a3 = make_label(parent, "D / D# STEP", TT_MUTED,
                              &lv_font_montserrat_10);
    lv_obj_set_pos(a3, 306, 102);
    lv_obj_t *a4 = make_label(parent, "C PLAY  C# BACK", TT_DIM,
                              &lv_font_montserrat_10);
    lv_obj_set_pos(a4, 306, 116);

    for (int i = 0; i < DJ_BROWSER_ROWS; i++) {
        lv_obj_t *row = lv_obj_create(parent);
        s_row[i] = row;
        lv_obj_set_size(row, 300, 18);
        lv_obj_set_pos(row, 3, 15 + i * 18);
        lv_obj_set_style_bg_color(row, lv_color_hex(C_ROW_BG), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(row, 1, 0);
        lv_obj_set_style_border_color(row, lv_color_hex(C_ROW_BORDER), 0);
        lv_obj_set_style_radius(row, 4, 0);
        lv_obj_set_style_pad_all(row, 0, 0);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_scrollbar_mode(row, LV_SCROLLBAR_MODE_OFF);

        s_name[i] = make_label(row, "", TT_MUTED, &lv_font_montserrat_14);
        lv_obj_set_width(s_name[i], 284);
        lv_obj_set_height(s_name[i], 16);
        lv_label_set_long_mode(s_name[i], LV_LABEL_LONG_DOT);
        lv_obj_align(s_name[i], LV_ALIGN_LEFT_MID, 8, 0);
    }
}

void dj_browser_page_update(const dj_browser_view_t *view)
{
    if (!view || !s_row[0] || !lvgl_port_lock(0)) return;

    for (int i = 0; i < DJ_BROWSER_ROWS; i++) {
        bool sel = (i == (int)view->cursor_row);
        bool loaded = (i == (int)view->loaded_row);
        const char *text = view->rows[i] ? view->rows[i] : "";

        lv_label_set_text(s_name[i], text);
        lv_obj_set_style_text_color(s_name[i],
            lv_color_hex(sel ? TT_ACCENT : (loaded ? TT_TEXT : TT_MUTED)), 0);
        lv_obj_set_style_bg_color(s_row[i],
            lv_color_hex(sel ? C_ROW_SEL_BG : C_ROW_BG), 0);
        lv_obj_set_style_border_color(s_row[i],
            lv_color_hex(sel ? TT_ACCENT : C_ROW_BORDER), 0);
    }

    if (view->loading) {
        lv_label_set_text(s_count, "LOADING...");
        lv_obj_set_style_text_color(s_count, lv_color_hex(TT_WARN), 0);
    } else if (view->count > 0) {
        lv_label_set_text_fmt(s_count, "%u FILES ON SD", (unsigned)view->count);
        lv_obj_set_style_text_color(s_count, lv_color_hex(TT_MUTED), 0);
    } else {
        lv_label_set_text(s_count, "NO WAV FILES");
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
