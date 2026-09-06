#include "ui/ui_dj_browser.h"
#include "esp_lvgl_port.h"

#define DJ_A_COLOR 0x00DDC5
#define DJ_B_COLOR 0xFF9A3D
#define DJ_PANEL   0x11161C
#define DJ_BORDER  0x2B333D
#define DJ_MUTED   0x7D8996

static lv_obj_t *s_rows[2][3];
static lv_obj_t *s_labels[2][3];
static lv_obj_t *s_counts[2];

static lv_obj_t *make_rect(lv_obj_t *parent, lv_coord_t x, lv_coord_t y,
                           lv_coord_t width, lv_coord_t height,
                           uint32_t background, uint32_t border)
{
    lv_obj_t *object = lv_obj_create(parent);
    lv_obj_set_size(object, width, height);
    lv_obj_set_pos(object, x, y);
    lv_obj_set_style_bg_color(object, lv_color_hex((int)background), 0);
    lv_obj_set_style_bg_opa(object, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(object, 1, 0);
    lv_obj_set_style_border_color(object, lv_color_hex((int)border), 0);
    lv_obj_set_style_radius(object, 4, 0);
    lv_obj_set_style_pad_all(object, 0, 0);
    lv_obj_clear_flag(object, LV_OBJ_FLAG_SCROLLABLE);
    return object;
}

static lv_obj_t *make_label(lv_obj_t *parent, const char *text,
                            lv_coord_t x, lv_coord_t y, lv_coord_t width,
                            uint32_t color, lv_text_align_t alignment)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_pos(label, x, y);
    lv_obj_set_width(label, width);
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(label, alignment, 0);
    lv_obj_set_style_text_color(label, lv_color_hex((int)color), 0);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_14, 0);
    return label;
}

void dj_browser_page_create(lv_obj_t *parent)
{
    lv_obj_set_style_pad_all(parent, 0, 0);
    lv_obj_set_scrollbar_mode(parent, LV_SCROLLBAR_MODE_OFF);
    make_label(parent, "DJ FILES", 5, -2, 90, 0xF2F5F7, LV_TEXT_ALIGN_LEFT);
    make_label(parent, "M0/M1 SCROLL  AUX1/AUX3 LOAD  AUX2 DONE",
               90, -2, 333, DJ_MUTED, LV_TEXT_ALIGN_RIGHT);

    for (uint8_t deck = 0; deck < 2; deck++) {
        lv_coord_t x = deck == 0 ? 5 : 216;
        uint32_t color = deck == 0 ? DJ_A_COLOR : DJ_B_COLOR;
        lv_obj_t *panel = make_rect(parent, x, 18, 207, 118, DJ_PANEL, DJ_BORDER);
        make_label(panel, deck == 0 ? "DECK A" : "DECK B", 7, 1, 80,
                   color, LV_TEXT_ALIGN_LEFT);
        s_counts[deck] = make_label(panel, "0 / 0", 139, 1, 60,
                                    DJ_MUTED, LV_TEXT_ALIGN_RIGHT);
        for (uint8_t row = 0; row < 3; row++) {
            lv_coord_t y = (lv_coord_t)(27 + row * 27);
            s_rows[deck][row] = make_rect(panel, 6, y, 195, 22,
                                          row == 1 ? 0x202B31 : 0x0D1116,
                                          row == 1 ? color : DJ_BORDER);
            s_labels[deck][row] = make_label(s_rows[deck][row], "--",
                                              5, 1, 185,
                                              row == 1 ? 0xF2F5F7 : DJ_MUTED,
                                              LV_TEXT_ALIGN_LEFT);
            if (row == 1) {
                lv_label_set_long_mode(s_labels[deck][row],
                                       LV_LABEL_LONG_SCROLL_CIRCULAR);
            }
        }
    }
}

void dj_browser_page_update(const dj_browser_view_t *view)
{
    if (!view || !lvgl_port_lock(0)) return;
    for (uint8_t deck = 0; deck < 2; deck++) {
        for (uint8_t row = 0; row < 3; row++) {
            lv_label_set_text(s_labels[deck][row],
                              view->rows[deck][row] ? view->rows[deck][row] : "--");
        }
        uint32_t color = deck == 0 ? DJ_A_COLOR : DJ_B_COLOR;
        if (view->loading[deck]) {
            lv_label_set_text(s_counts[deck], "LOADING");
            lv_obj_set_style_text_color(s_counts[deck], lv_color_hex(0xFFCC44), 0);
            lv_obj_set_style_bg_color(s_rows[deck][1], lv_color_hex(0x332B12), 0);
        } else if (view->confirmed[deck]) {
            lv_label_set_text(s_counts[deck], "LOADED");
            lv_obj_set_style_text_color(s_counts[deck], lv_color_hex((int)color), 0);
            lv_obj_set_style_bg_color(s_rows[deck][1],
                                      lv_color_hex(deck == 0 ? 0x12332F : 0x382416), 0);
        } else if (view->file_count > 0) {
            lv_label_set_text_fmt(s_counts[deck], "%u / %u",
                                  view->cursor[deck] + 1, view->file_count);
            lv_obj_set_style_text_color(s_counts[deck], lv_color_hex(DJ_MUTED), 0);
            lv_obj_set_style_bg_color(s_rows[deck][1], lv_color_hex(0x202B31), 0);
        } else {
            lv_label_set_text(s_counts[deck], "0 / 0");
            lv_obj_set_style_text_color(s_counts[deck], lv_color_hex(DJ_MUTED), 0);
            lv_obj_set_style_bg_color(s_rows[deck][1], lv_color_hex(0x202B31), 0);
        }
    }
    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}
