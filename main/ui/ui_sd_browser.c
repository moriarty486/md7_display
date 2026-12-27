/*
 * ui_sd_browser.c — single-list SD file picker page (FX loader flow)
 *
 * Title "LOAD -> #<slot>" · hint · right-hand info column ·
 * 6 rows (folder/file items, font 16) with the selected one highlighted.
 * Folders end with '/' and navigate on AUX1; AUX2 goes up a level.
 */
#include "ui/ui_sd_browser.h"
#include "esp_lvgl_port.h"
#include "esp_log.h"
#include <stdio.h>

#define C_ROW_BG       0x14161C
#define C_ROW_SEL_BG   0x123A2C
#define C_ROW_BORDER   0x2A2E38
#define C_SEL_BORDER   0x00FFCC
#define C_TEXT_IDLE    0x7A7F8C
#define C_TEXT_DIM     0x42506A
#define C_ACCENT       0x00FFCC
#define C_WARN         0xFFCC44
#define C_ERROR        0xFF5555

static lv_obj_t *s_row[BS_BROWSER_ROWS]  = { NULL };
static lv_obj_t *s_name[BS_BROWSER_ROWS] = { NULL };
static lv_obj_t *s_title   = NULL;   /* "LOAD → #260"                */
static lv_obj_t *s_action1 = NULL;   /* "AUX1 = ASSIGN → #260"       */
static lv_obj_t *s_count   = NULL;   /* right-column status line     */

/* Montserrat 16 with the matching 16 px Noto CJK fallback: SD names can hold
 * accented Latin and Chinese characters Montserrat has no glyphs for. */
LV_FONT_DECLARE(font_noto_cjk_16);
static lv_font_t s_row_font;
static lv_font_t s_path_font;

static lv_obj_t *sb_label(lv_obj_t *parent, const char *txt, uint32_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, txt);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
    return l;
}

void sd_browser_page_create(lv_obj_t *parent)
{
    s_row_font = lv_font_montserrat_16;
    s_row_font.fallback = &font_noto_cjk_16;
    /* s_count is ASCII-only ("0 FILES FROM SD", "LOADING..." ...). */
    s_path_font = lv_font_montserrat_12;

    s_title = sb_label(parent, "LOAD -> -", C_ACCENT);
    lv_obj_set_pos(s_title, 1, -3);

    lv_obj_t *hint = sb_label(parent, "M0 = SCROLL FILES", C_TEXT_IDLE);
    lv_obj_set_pos(hint, 150, -3);

    lv_obj_t *file_title = sb_label(parent, "FILE", C_TEXT_IDLE);
    lv_obj_set_pos(file_title, 330, -3);

    lv_obj_t *ftype = sb_label(parent, "WAV", C_ACCENT);
    lv_obj_set_pos(ftype, 310, 14);

    s_count = sb_label(parent, "0 FILES  FROM SD", C_TEXT_IDLE);
    lv_obj_set_style_text_font(s_count, &s_path_font, 0);
    lv_obj_set_pos(s_count, 310, 38);
    lv_obj_set_width(s_count, 116);
    lv_obj_set_height(s_count, 15);      /* single line */
    lv_label_set_long_mode(s_count, LV_LABEL_LONG_DOT);

    s_action1 = sb_label(parent, "AUX1 = LOAD FILE", C_ACCENT);
    lv_obj_set_style_text_font(s_action1, &lv_font_montserrat_12, 0);
    lv_obj_set_pos(s_action1, 306, 70);
    lv_obj_set_width(s_action1, 120);
    lv_obj_set_height(s_action1, 15);    /* single line — DOT clips */
    lv_label_set_long_mode(s_action1, LV_LABEL_LONG_DOT);

    lv_obj_t *act2 = sb_label(parent, "AUX2 = BACK", C_TEXT_IDLE);
    lv_obj_set_style_text_font(act2, &lv_font_montserrat_12, 0);
    lv_obj_set_pos(act2, 306, 86);
    lv_obj_set_height(act2, 15);

    for (int i = 0; i < BS_BROWSER_ROWS; i++) {
        lv_obj_t *row = lv_obj_create(parent);
        s_row[i] = row;
        lv_obj_set_size(row, 300, 21);
        lv_obj_set_pos(row, 3, 15 + i * 21);
        lv_obj_set_style_bg_color(row, lv_color_hex(C_ROW_BG), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(row, 1, 0);
        lv_obj_set_style_border_color(row, lv_color_hex(C_ROW_BORDER), 0);
        lv_obj_set_style_radius(row, 4, 0);
        lv_obj_set_style_pad_all(row, 0, 0);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scrollbar_mode(row, LV_SCROLLBAR_MODE_OFF);

        s_name[i] = sb_label(row, "", C_TEXT_IDLE);
        lv_obj_set_style_text_font(s_name[i], &s_row_font, 0);
        lv_obj_set_width(s_name[i], 284);
        lv_obj_set_height(s_name[i], 19);      /* single line — DOT clips */
        lv_label_set_long_mode(s_name[i], LV_LABEL_LONG_DOT);
        lv_obj_align(s_name[i], LV_ALIGN_LEFT_MID, 8, 0);
    }
}

void sd_browser_page_update(const sd_browser_view_t *view)
{
    if (!s_row[0] || !view) return;
    if (!lvgl_port_lock(0)) return;

    char tbuf[24];
    snprintf(tbuf, sizeof(tbuf), "LOAD -> #%u", (unsigned)view->slot);
    lv_label_set_text(s_title, tbuf);

    for (int i = 0; i < BS_BROWSER_ROWS; i++) {
        const char *txt = view->rows[i] ? view->rows[i] : "";
        bool sel = (i == (int)view->cursor_row);

        lv_label_set_text(s_name[i], txt);
        /* Always single-line DOT — SCROLL_CIRCULAR animates forever and
         * perpetually invalidates its label area (breaks screen captures
         * and wastes render time). */
        lv_label_set_long_mode(s_name[i], LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_color(s_name[i],
            lv_color_hex(sel ? C_ACCENT : C_TEXT_IDLE), 0);

        lv_obj_set_style_bg_color(s_row[i],
            lv_color_hex(sel ? C_ROW_SEL_BG : C_ROW_BG), 0);
        lv_obj_set_style_border_color(s_row[i],
            lv_color_hex(sel ? C_SEL_BORDER : C_ROW_BORDER), 0);
    }

    char abuf[28];
    snprintf(abuf, sizeof(abuf), "AUX1 = OPEN");
    lv_label_set_text(s_action1, abuf);

    if (view->loading) {
        lv_label_set_text(s_count, "LOADING...");
        lv_obj_set_style_text_color(s_count, lv_color_hex(C_WARN), 0);
    } else if (view->failed) {
        lv_label_set_text(s_count, "LOAD FAILED");
        lv_obj_set_style_text_color(s_count, lv_color_hex(C_ERROR), 0);
    } else if (!view->card_present) {
        lv_label_set_text(s_count, "NO SD CARD");
        lv_obj_set_style_text_color(s_count, lv_color_hex(C_ERROR), 0);
    } else if (view->path && view->path[0]) {
        /* Inside a folder — show where we are */
        lv_label_set_text_fmt(s_count, "/%s", view->path);
        lv_obj_set_style_text_color(s_count, lv_color_hex(C_ACCENT), 0);
    } else if (view->count > 0) {
        lv_label_set_text_fmt(s_count, "%u ITEMS  FROM SD", (unsigned)view->count);
        lv_obj_set_style_text_color(s_count, lv_color_hex(C_TEXT_IDLE), 0);
    } else {
        lv_label_set_text(s_count, "0 ITEMS  FROM SD");
        lv_obj_set_style_text_color(s_count, lv_color_hex(C_TEXT_DIM), 0);
    }

    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}

/* TEMP DEBUG: dump the label texts the PAGE currently holds. */
void sd_browser_debug_dump(void)
{
    if (!s_row[0]) return;
    if (!lvgl_port_lock(0)) return;
    ESP_LOGI("sd_browser", "labels: title='%s' count='%s' r0='%s' r1='%s' r2='%s'",
             lv_label_get_text(s_title), lv_label_get_text(s_count),
             lv_label_get_text(s_name[0]), lv_label_get_text(s_name[1]),
             lv_label_get_text(s_name[2]));
    lvgl_port_unlock();
}
