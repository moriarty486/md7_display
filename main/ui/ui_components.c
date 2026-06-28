/*
 * ui_components.c — Reusable LVGL UI Components Implementation
 */
#include "ui/ui_components.h"
#include "ui/ui_styles.h"
#include <stdio.h>

/* ── Nav Bar ───────────────────────────────────── */
lv_obj_t *ui_nav_bar_create(lv_obj_t *parent, const char *title,
                             lv_event_cb_t back_cb) {
    lv_obj_t *bar = lv_obj_create(parent);
    lv_obj_set_size(bar, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_style(bar, &style_bg, 0);
    lv_obj_set_style_pad_all(bar, PAD_MD, 0);

    if (back_cb) {
        lv_obj_t *btn_back = lv_btn_create(bar);
        lv_obj_add_style(btn_back, &style_btn_primary, 0);
        lv_obj_set_size(btn_back, 50, 40);
        lv_obj_add_event_cb(btn_back, back_cb, LV_EVENT_CLICKED, NULL);

        lv_obj_t *lbl_back = lv_label_create(btn_back);
        lv_label_set_text(lbl_back, LV_SYMBOL_LEFT);
        lv_obj_center(lbl_back);
    }

    lv_obj_t *lbl_title = lv_label_create(bar);
    lv_label_set_text(lbl_title, title);
    lv_obj_add_style(lbl_title, &style_header_label, 0);

    return bar;
}

/* ── Status Bar ────────────────────────────────── */
static lv_obj_t *s_motor_dot = NULL;
static lv_obj_t *s_audio_dot = NULL;
static lv_obj_t *s_i2c_label = NULL;

lv_obj_t *ui_status_bar_create(lv_obj_t *parent) {
    lv_obj_t *bar = lv_obj_create(parent);
    lv_obj_set_size(bar, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_style(bar, &style_bg, 0);
    lv_obj_set_style_pad_all(bar, PAD_SM, 0);

    /* I²C connection status container */
    lv_obj_t *i2c_cont = lv_obj_create(bar);
    lv_obj_set_size(i2c_cont, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(i2c_cont, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(i2c_cont, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_style(i2c_cont, &style_bg, 0);
    lv_obj_set_style_pad_all(i2c_cont, 2, 0);
    lv_obj_set_style_border_width(i2c_cont, 0, 0);

    /* Motor board indicator (Board B) */
    s_motor_dot = lv_obj_create(i2c_cont);
    lv_obj_set_size(s_motor_dot, 8, 8);
    lv_obj_add_style(s_motor_dot, &style_status_bad, 0);
    lv_obj_set_style_radius(s_motor_dot, LV_RADIUS_CIRCLE, 0);

    /* Audio board indicator (Board C) */
    s_audio_dot = lv_obj_create(i2c_cont);
    lv_obj_set_size(s_audio_dot, 8, 8);
    lv_obj_add_style(s_audio_dot, &style_status_bad, 0);
    lv_obj_set_style_radius(s_audio_dot, LV_RADIUS_CIRCLE, 0);

    s_i2c_label = lv_label_create(i2c_cont);
    lv_label_set_text(s_i2c_label, "M:- A:-");
    lv_obj_set_style_text_font(s_i2c_label, &lv_font_montserrat_14, 0);

    /* Battery label — store pointer via user_data for update */
    lv_obj_t *batt_label = lv_label_create(bar);
    lv_label_set_text(batt_label, "BAT: --%");
    lv_obj_set_user_data(batt_label, batt_label);

    return bar;
}

void ui_status_bar_update(lv_obj_t *bar, int battery_mv, int battery_pct) {
    /* Find the battery label */
    lv_obj_t *child;
    lv_obj_t *batt_label = NULL;
    for (uint32_t i = 0; i < lv_obj_get_child_count(bar); i++) {
        child = lv_obj_get_child(bar, i);
        if (lv_obj_check_type(child, &lv_label_class)) {
            const char *txt = lv_label_get_text(child);
            if (txt && txt[0] == 'B' && txt[1] == 'A' && txt[2] == 'T') {
                batt_label = child;
                break;
            }
        }
    }
    if (batt_label != NULL) {
        char buf[24];
        snprintf(buf, sizeof(buf), "BAT: %.2fV %d%%",
                 battery_mv / 1000.0f, battery_pct);
        lv_label_set_text(batt_label, buf);
    }
}

void ui_status_bar_update_i2c(lv_obj_t *bar, bool motor_ok, bool audio_ok) {
    (void)bar;
    if (s_motor_dot) {
        lv_obj_set_style_bg_color(s_motor_dot,
            motor_ok ? lv_color_hex(0x00FF00) : lv_color_hex(0xFF0000), 0);
    }
    if (s_audio_dot) {
        lv_obj_set_style_bg_color(s_audio_dot,
            audio_ok ? lv_color_hex(0x00FF00) : lv_color_hex(0xFF0000), 0);
    }
    if (s_i2c_label) {
        char buf[16];
        snprintf(buf, sizeof(buf), "M:%s A:%s",
                 motor_ok ? "OK" : "X",
                 audio_ok ? "OK" : "X");
        lv_label_set_text(s_i2c_label, buf);
    }
}

/* ── Labelled Dropdown ─────────────────────────── */
lv_obj_t *ui_labelled_dropdown_create(lv_obj_t *parent, const char *label,
                                       const char *options) {
    lv_obj_t *cont = lv_obj_create(parent);
    lv_obj_set_size(cont, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(cont, LV_FLEX_FLOW_COLUMN);
    lv_obj_add_style(cont, &style_surface, 0);
    lv_obj_set_style_pad_all(cont, PAD_SM, 0);

    lv_obj_t *lbl = lv_label_create(cont);
    lv_label_set_text(lbl, label);
    lv_obj_set_style_text_color(lbl, COLOR_TEXT_DIM, 0);

    lv_obj_t *dd = lv_dropdown_create(cont);
    lv_dropdown_set_options(dd, options);
    lv_obj_set_width(dd, LV_PCT(100));

    return dd;
}

/* ── Labelled Slider ───────────────────────────── */
lv_obj_t *ui_labelled_slider_create(lv_obj_t *parent, const char *label,
                                     int32_t min, int32_t max) {
    lv_obj_t *cont = lv_obj_create(parent);
    lv_obj_set_size(cont, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(cont, LV_FLEX_FLOW_COLUMN);
    lv_obj_add_style(cont, &style_surface, 0);
    lv_obj_set_style_pad_all(cont, PAD_SM, 0);

    lv_obj_t *lbl = lv_label_create(cont);
    lv_label_set_text(lbl, label);
    lv_obj_set_style_text_color(lbl, COLOR_TEXT_DIM, 0);

    lv_obj_t *slider = lv_slider_create(cont);
    lv_obj_set_width(slider, LV_PCT(100));
    lv_slider_set_range(slider, min, max);
    lv_obj_add_style(slider, &style_slider_accent, LV_PART_INDICATOR);
    lv_obj_add_style(slider, &style_knob_indicator, LV_PART_KNOB);

    return slider;
}

/* ── Motor Angle Gauge ─────────────────────────── */
lv_obj_t *ui_motor_gauge_create(lv_obj_t *parent, const char *motor_label,
                                 lv_color_t color) {
    lv_obj_t *cont = lv_obj_create(parent);
    lv_obj_set_size(cont, 160, 200);
    lv_obj_set_flex_flow(cont, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(cont, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_style(cont, &style_surface, 0);

    lv_obj_t *arc = lv_arc_create(cont);
    lv_obj_set_size(arc, 120, 120);
    lv_arc_set_rotation(arc, 135);
    lv_arc_set_bg_angles(arc, 0, 270);
    lv_arc_set_range(arc, 0, 360);
    lv_obj_remove_style(arc, NULL, LV_PART_KNOB);
    lv_obj_set_style_arc_color(arc, color, LV_PART_INDICATOR);

    lv_obj_t *val = lv_label_create(cont);
    lv_label_set_text(val, "--°");
    lv_obj_add_style(val, &style_value_label, 0);

    lv_obj_t *name = lv_label_create(cont);
    lv_label_set_text(name, motor_label);
    lv_obj_add_style(name, &style_header_label, 0);

    return arc;
}

/* ── On/Off Toggle ─────────────────────────────── */
lv_obj_t *ui_toggle_create(lv_obj_t *parent, const char *label) {
    lv_obj_t *cont = lv_obj_create(parent);
    lv_obj_set_size(cont, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(cont, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(cont, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_style(cont, &style_surface, 0);
    lv_obj_set_style_pad_all(cont, PAD_SM, 0);

    lv_obj_t *lbl = lv_label_create(cont);
    lv_label_set_text(lbl, label);

    lv_obj_t *sw = lv_switch_create(cont);
    lv_obj_add_style(sw, &style_slider_accent, LV_PART_INDICATOR | LV_STATE_CHECKED);

    return sw;
}

/* ── Preset Grid (3 cols × 4 rows) ─────────────── */
lv_obj_t *ui_preset_grid_create(lv_obj_t *parent, lv_event_cb_t btn_cb) {
    lv_obj_t *cont = lv_obj_create(parent);
    lv_obj_set_size(cont, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(cont, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(cont, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_style(cont, &style_bg, 0);
    lv_obj_set_style_pad_all(cont, PAD_SM, 0);
    lv_obj_set_style_pad_row(cont, PAD_SM, 0);
    lv_obj_set_style_pad_column(cont, PAD_SM, 0);

    static const char *preset_names[] = {
        "Piano",   "E.Piano", "Organ",
        "Guitar",  "Bass",    "Strings",
        "Brass",   "Synth",   "Pad",
        "Lead",    "Drums",   "FX"
    };

    for (int i = 0; i < 12; i++) {
        lv_obj_t *btn = lv_btn_create(cont);
        lv_obj_set_size(btn, 100, 44);
        lv_obj_add_style(btn, &style_btn_primary, 0);
        if (btn_cb) {
            lv_obj_add_event_cb(btn, btn_cb, LV_EVENT_CLICKED, NULL);
        }
        lv_obj_set_user_data(btn, (void *)(uintptr_t)i);

        lv_obj_t *lbl = lv_label_create(btn);
        lv_label_set_text(lbl, preset_names[i]);
        lv_obj_center(lbl);
    }

    return cont;
}