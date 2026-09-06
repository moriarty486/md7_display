/* ui_dj_mixer.c — compact dual-deck DJ screen */
#include "ui_dj_mixer.h"
#include "esp_lvgl_port.h"
#include <stdio.h>

#define DJ_A_COLOR 0x00DDC5
#define DJ_B_COLOR 0xFF9A3D
#define DJ_PANEL   0x11161C
#define DJ_BORDER  0x2B333D
#define DJ_MUTED   0x7D8996

static lv_obj_t *s_platter[2];
static lv_obj_t *s_file[2];
static lv_obj_t *s_state[2];
static lv_obj_t *s_xfade_fill;
static lv_obj_t *s_master_fill;
static lv_obj_t *s_mix_values;

static lv_obj_t *make_panel(lv_obj_t *parent, lv_coord_t x, lv_coord_t y,
                            lv_coord_t w, lv_coord_t h)
{
    lv_obj_t *panel = lv_obj_create(parent);
    lv_obj_set_size(panel, w, h);
    lv_obj_set_pos(panel, x, y);
    lv_obj_set_style_bg_color(panel, lv_color_hex(DJ_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(panel, 1, 0);
    lv_obj_set_style_border_color(panel, lv_color_hex(DJ_BORDER), 0);
    lv_obj_set_style_radius(panel, 5, 0);
    lv_obj_set_style_pad_all(panel, 0, 0);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    return panel;
}

static lv_obj_t *make_label(lv_obj_t *parent, const char *text,
                            lv_coord_t x, lv_coord_t y, lv_coord_t width,
                            uint32_t color, lv_text_align_t align)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_pos(label, x, y);
    lv_obj_set_width(label, width);
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(label, align, 0);
    lv_obj_set_style_text_color(label, lv_color_hex((int)color), 0);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_14, 0);
    return label;
}

static void create_deck(lv_obj_t *parent, uint8_t deck, lv_coord_t x,
                        uint32_t color)
{
    lv_obj_t *panel = make_panel(parent, x, 18, 124, 88);
    make_label(panel, deck == 0 ? "A" : "B", 5, 1, 18, color,
               LV_TEXT_ALIGN_LEFT);

    s_file[deck] = make_label(panel, "NO WAV", 25, 1, 94, 0xF2F5F7,
                              LV_TEXT_ALIGN_LEFT);
    lv_label_set_long_mode(s_file[deck], LV_LABEL_LONG_SCROLL_CIRCULAR);

    s_platter[deck] = lv_arc_create(panel);
    lv_obj_set_size(s_platter[deck], 54, 54);
    lv_obj_set_pos(s_platter[deck], 8, 19);
    lv_arc_set_rotation(s_platter[deck], 270);
    lv_arc_set_bg_angles(s_platter[deck], 0, 360);
    lv_arc_set_range(s_platter[deck], 0, 359);
    lv_obj_remove_style(s_platter[deck], NULL, LV_PART_KNOB);
    lv_obj_set_style_arc_width(s_platter[deck], 4, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_platter[deck], 4, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_platter[deck], lv_color_hex(0x29323A), LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_platter[deck], lv_color_hex((int)color), LV_PART_INDICATOR);

    s_state[deck] = make_label(panel, "SCANNING", 66, 45, 53, color,
                               LV_TEXT_ALIGN_LEFT);
}

void dj_mixer_page_create(lv_obj_t *parent)
{
    lv_obj_set_style_pad_all(parent, 0, 0);
    lv_obj_set_scrollbar_mode(parent, LV_SCROLLBAR_MODE_OFF);
    make_label(parent, "DJ MIXER", 5, -2, 90, 0xF2F5F7, LV_TEXT_ALIGN_LEFT);
    make_label(parent, "AUX1 PLAY A  AUX2 FILES  AUX3 PLAY B", 128, -2, 295,
               DJ_MUTED, LV_TEXT_ALIGN_RIGHT);

    create_deck(parent, 0, 5, DJ_A_COLOR);
    create_deck(parent, 1, 299, DJ_B_COLOR);

    lv_obj_t *mix = make_panel(parent, 136, 18, 156, 88);
    make_label(mix, "A", 5, 3, 16, DJ_A_COLOR, LV_TEXT_ALIGN_LEFT);
    make_label(mix, "B", 135, 3, 16, DJ_B_COLOR, LV_TEXT_ALIGN_RIGHT);

    lv_obj_t *rail = make_panel(mix, 18, 12, 120, 7);
    lv_obj_set_style_bg_color(rail, lv_color_hex(0x252D35), 0);
    lv_obj_set_style_border_width(rail, 0, 0);
    s_xfade_fill = lv_obj_create(rail);
    lv_obj_set_size(s_xfade_fill, 60, 7);
    lv_obj_set_pos(s_xfade_fill, 0, 0);
    lv_obj_set_style_bg_color(s_xfade_fill, lv_color_hex(DJ_A_COLOR), 0);
    lv_obj_set_style_bg_opa(s_xfade_fill, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_xfade_fill, 0, 0);
    lv_obj_set_style_radius(s_xfade_fill, 3, 0);

    make_label(mix, "MASTER", 6, 29, 68, DJ_MUTED, LV_TEXT_ALIGN_CENTER);
    lv_obj_t *master_rail = make_panel(mix, 77, 34, 70, 7);
    lv_obj_set_style_bg_color(master_rail, lv_color_hex(0x252D35), 0);
    lv_obj_set_style_border_width(master_rail, 0, 0);
    s_master_fill = lv_obj_create(master_rail);
    lv_obj_set_size(s_master_fill, 56, 7);
    lv_obj_set_pos(s_master_fill, 0, 0);
    lv_obj_set_style_bg_color(s_master_fill, lv_color_hex(0xEAF0F3), 0);
    lv_obj_set_style_bg_opa(s_master_fill, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_master_fill, 0, 0);
    lv_obj_set_style_radius(s_master_fill, 3, 0);

    s_mix_values = make_label(mix, "XF 50  LV 80  EQ 0", 5, 55, 146,
                              0xF2F5F7, LV_TEXT_ALIGN_CENTER);

    make_label(parent, "KICK  SNARE  HAT  OPEN  CRASH", 5, 109, 418,
               DJ_MUTED, LV_TEXT_ALIGN_CENTER);
    make_label(parent, "XF-  CENTER  XF+    LV-  LV+    EQ-  EQ+", 5, 125, 418,
               0xC8D0D7, LV_TEXT_ALIGN_CENTER);
}

void dj_mixer_page_update(const dj_mixer_view_t *view)
{
    if (!view || !lvgl_port_lock(0)) return;
    for (uint8_t deck = 0; deck < 2; deck++) {
        if (s_platter[deck]) {
            uint32_t total = view->total_frames[deck];
            uint32_t current = view->current_frame[deck];
            int progress = total > 0
                ? (int)(((uint64_t)current * 359U) / total) : 0;
            if (progress > 359) progress = 359;
            lv_arc_set_value(s_platter[deck], progress);
        }
        if (s_file[deck]) {
            const char *name = view->is_loaded[deck] && view->loaded[deck][0]
                ? view->loaded[deck] : view->selected[deck];
            lv_label_set_text(s_file[deck], name && name[0] ? name : "NO WAV");
        }
        if (s_state[deck]) {
            if (view->is_loading[deck]) {
                lv_label_set_text(s_state[deck], "LOADING");
            } else if (view->is_held[deck]) {
                lv_label_set_text(s_state[deck], "HOLD");
            } else if (view->is_playing[deck]) {
                uint32_t total = view->total_frames[deck];
                uint32_t percent = total > 0
                    ? (uint32_t)(((uint64_t)view->current_frame[deck] * 100U) / total)
                    : 0;
                if (percent > 100) percent = 100;
                if (view->current_frame[deck] > 0 && percent == 0) {
                    lv_label_set_text(s_state[deck], "PLAY <1%");
                } else {
                    lv_label_set_text_fmt(s_state[deck], "PLAY %lu%%",
                                          (unsigned long)percent);
                }
            } else if (view->is_loaded[deck]) {
                lv_label_set_text(s_state[deck], "CUE READY");
            } else if (view->file_count > 0) {
                lv_label_set_text_fmt(s_state[deck], "%u / %u",
                                      view->cursor[deck] + 1, view->file_count);
            } else if (view->list_ready) {
                lv_label_set_text(s_state[deck], "NO WAV");
            } else {
                lv_label_set_text(s_state[deck], "SCANNING");
            }
        }
    }

    if (s_xfade_fill) {
        lv_coord_t width = (lv_coord_t)((view->crossfader * 120U) / 100U);
        lv_obj_set_width(s_xfade_fill, width > 0 ? width : 1);
        lv_obj_set_style_bg_color(s_xfade_fill,
            lv_color_hex(view->crossfader <= 50 ? DJ_A_COLOR : DJ_B_COLOR), 0);
    }
    if (s_master_fill) {
        lv_coord_t width = (lv_coord_t)((view->master * 70U) / 100U);
        lv_obj_set_width(s_master_fill, width > 0 ? width : 1);
    }
    if (s_mix_values) {
        int eq = (int)view->eq_tilt - 50;
        lv_label_set_text_fmt(s_mix_values, "XF %u  LV %u  EQ %+d",
                              view->crossfader, view->master, eq);
    }
    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}
