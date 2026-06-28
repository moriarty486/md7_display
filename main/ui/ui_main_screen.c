/*
 * ui_main_screen.c — Main Keyboard & Motor Dashboard Screen
 */
#include "ui/ui_main_screen.h"
#include "ui/ui_styles.h"
#include "ui/ui_components.h"
#include "core/synthesizer_app.h"
#include "input/piano_keyboard.h"
#include <stdio.h>

/* ── Static references for refresh ─────────────── */
static lv_obj_t *s_gauge_arc[2];
static lv_obj_t *s_gauge_val[2];
static lv_obj_t *s_torque_label[2];
static lv_obj_t *s_status_bar;
static lv_obj_t *s_key_labels[12];

/* ── Key indicator refresh timer ────────────────── */
static void kb_indicator_timer_cb(lv_timer_t *t) {
    (void)t;
    for (int i = 0; i < 12; i++) {
        if (s_key_labels[i] == NULL) continue;
        bool pressed = piano_keyboard_is_pressed(i);
        lv_obj_set_style_bg_color(s_key_labels[i],
            pressed ? ((lv_color_t)COLOR_ACCENT) : ((lv_color_t)COLOR_PRIMARY),
            LV_PART_MAIN);
    }
}

/* ── Page navigation callbacks ─────────────────── */
static void nav_effects_cb(lv_event_t *e) {
    (void)e;
    synthesizer_app_show_page(PAGE_EFFECTS);
}
static void nav_motor_cb(lv_event_t *e) {
    (void)e;
    synthesizer_app_show_page(PAGE_MOTOR_ASSIGN);
}
static void nav_settings_cb(lv_event_t *e) {
    (void)e;
    synthesizer_app_show_page(PAGE_SETTINGS);
}

lv_obj_t *ui_main_screen_create(lv_obj_t *screen) {
    lv_obj_t *page = lv_obj_create(screen);
    lv_obj_set_size(page, LV_PCT(100), LV_PCT(100));
    lv_obj_set_flex_flow(page, LV_FLEX_FLOW_COLUMN);
    lv_obj_add_style(page, &style_bg, 0);
    lv_obj_set_scrollbar_mode(page, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_pad_all(page, PAD_XS, 0);        /* minimal padding: 2px */

    /* ── Status bar ─────────────────────────────── */
    s_status_bar = ui_status_bar_create(page);

    /* ── Motor gauge row (compact text readout) ─── */
    lv_obj_t *gauge_row = lv_obj_create(page);
    lv_obj_set_size(gauge_row, LV_PCT(100), 28);
    lv_obj_set_flex_flow(gauge_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(gauge_row, LV_FLEX_ALIGN_SPACE_EVENLY,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_style(gauge_row, &style_bg, 0);
    lv_obj_set_style_border_width(gauge_row, 0, 0);

    for (int i = 0; i < 2; i++) {
        lv_obj_t *cont = lv_obj_create(gauge_row);
        lv_obj_set_size(cont, 190, 24);
        lv_obj_set_flex_flow(cont, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(cont, LV_FLEX_ALIGN_START,
                              LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_add_style(cont, &style_surface, 0);
        lv_obj_set_style_pad_hor(cont, PAD_XS, 0);
        lv_obj_set_style_pad_ver(cont, 0, 0);
        lv_obj_set_style_border_width(cont, 0, 0);

        /* Label: "M0" / "M1" */
        char label[8];
        snprintf(label, sizeof(label), "M%d:", i);
        lv_obj_t *lbl = lv_label_create(cont);
        lv_label_set_text(lbl, label);
        lv_obj_set_style_text_color(lbl, (lv_color_t)COLOR_TEXT_DIM, 0);
        /* Angle value */
        s_gauge_val[i] = lv_label_create(cont);
        lv_label_set_text(s_gauge_val[i], "--°");

        /* Torque value */
        s_torque_label[i] = lv_label_create(cont);
        lv_label_set_text(s_torque_label[i], " T:--");
        lv_obj_set_style_text_color(s_torque_label[i], (lv_color_t)COLOR_TEXT_DIM, 0);

        s_gauge_arc[i] = NULL;   /* no arcs on this tiny screen */
    }

    /* ── Key press indicators (ultra‑compact coloured squares) ─── */
    lv_obj_t *key_row = lv_obj_create(page);
    lv_obj_set_size(key_row, LV_PCT(100), 12);
    lv_obj_set_flex_flow(key_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(key_row, LV_FLEX_ALIGN_SPACE_EVENLY,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_style(key_row, &style_bg, 0);
    lv_obj_set_style_pad_hor(key_row, 0, 0);
    lv_obj_set_style_pad_ver(key_row, 0, 0);
    lv_obj_set_style_border_width(key_row, 0, 0);

    for (int i = 0; i < 12; i++) {
        lv_obj_t *box = lv_obj_create(key_row);
        lv_obj_set_size(box, 20, 10);
        lv_obj_set_style_min_width(box, 20, 0);
        lv_obj_set_style_min_height(box, 10, 0);
        lv_obj_set_style_max_width(box, 20, 0);
        lv_obj_set_style_max_height(box, 10, 0);
        lv_obj_set_style_bg_color(box, (lv_color_t)COLOR_PRIMARY, LV_PART_MAIN);
        lv_obj_set_style_bg_opa(box, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_border_width(box, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_all(box, 0, LV_PART_MAIN);
        lv_obj_set_style_radius(box, 2, LV_PART_MAIN);
        s_key_labels[i] = box;
    }

    /* Refresh key indicators at 50ms */
    lv_timer_create(kb_indicator_timer_cb, 50, NULL);

    /* ── Navigation buttons ─────────────────────── */
    lv_obj_t *nav_row = lv_obj_create(page);
    lv_obj_set_size(nav_row, LV_PCT(100), 28);
    lv_obj_set_flex_flow(nav_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(nav_row, LV_FLEX_ALIGN_SPACE_EVENLY,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_style(nav_row, &style_bg, 0);
    lv_obj_set_style_border_width(nav_row, 0, 0);

    lv_obj_t *btn_fx = lv_btn_create(nav_row);
    lv_obj_set_size(btn_fx, 110, 24);
    lv_obj_add_style(btn_fx, &style_btn_primary, 0);
    lv_obj_add_event_cb(btn_fx, nav_effects_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lbl_fx = lv_label_create(btn_fx);
    lv_label_set_text(lbl_fx, "Effects");
    lv_obj_center(lbl_fx);

    lv_obj_t *btn_motor = lv_btn_create(nav_row);
    lv_obj_set_size(btn_motor, 110, 24);
    lv_obj_add_style(btn_motor, &style_btn_primary, 0);
    lv_obj_add_event_cb(btn_motor, nav_motor_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lbl_motor = lv_label_create(btn_motor);
    lv_label_set_text(lbl_motor, "Motor");
    lv_obj_center(lbl_motor);

    lv_obj_t *btn_set = lv_btn_create(nav_row);
    lv_obj_set_size(btn_set, 110, 24);
    lv_obj_add_style(btn_set, &style_btn_primary, 0);
    lv_obj_add_event_cb(btn_set, nav_settings_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lbl_set = lv_label_create(btn_set);
    lv_label_set_text(lbl_set, LV_SYMBOL_SETTINGS);
    lv_obj_center(lbl_set);

    return page;
}

void ui_main_screen_refresh(void) {
    /* TODO Phase 2: read synth_state / motor_state globals
       and update arcs, torque labels, status bar */
    for (int i = 0; i < 2; i++) {
        if (s_gauge_arc[i]) {
            lv_arc_set_value(s_gauge_arc[i], (i == 0) ? 45 : 180);
        }
        if (s_gauge_val[i]) {
            lv_label_set_text_fmt(s_gauge_val[i], "%d°", (i == 0) ? 45 : 180);
        }
        if (s_torque_label[i]) {
            lv_label_set_text_fmt(s_torque_label[i], "T: %d%%", 30);
        }
    }
    if (s_status_bar) {
        ui_status_bar_update(s_status_bar, 0, 0);
    }
}