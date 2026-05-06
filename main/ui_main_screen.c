/*
 * ui_main_screen.c — Main Keyboard & Motor Dashboard Screen
 */
#include "ui_main_screen.h"
#include "ui_styles.h"
#include "ui_components.h"
#include "synthesizer_app.h"
#include <stdio.h>

/* ── Static references for refresh ─────────────── */
static lv_obj_t *s_gauge_arc[2];
static lv_obj_t *s_gauge_val[2];
static lv_obj_t *s_torque_label[2];
static lv_obj_t *s_status_bar;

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
    lv_obj_set_style_pad_all(page, PAD_SM, 0);
    lv_obj_set_scrollbar_mode(page, LV_SCROLLBAR_MODE_OFF);

    /* ── Status bar ─────────────────────────────── */
    s_status_bar = ui_status_bar_create(page);

    /* ── Motor gauge row ────────────────────────── */
    lv_obj_t *gauge_row = lv_obj_create(page);
    lv_obj_set_size(gauge_row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(gauge_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(gauge_row, LV_FLEX_ALIGN_SPACE_EVENLY,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_style(gauge_row, &style_bg, 0);

    for (int i = 0; i < 2; i++) {
        char label[8];
        snprintf(label, sizeof(label), "M%d", i);
        lv_obj_t *cont = lv_obj_create(gauge_row);
        lv_obj_set_size(cont, 155, 210);
        lv_obj_set_flex_flow(cont, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(cont, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_add_style(cont, &style_surface, 0);

        /* Arc */
        s_gauge_arc[i] = ui_motor_gauge_create(cont, label,
                               i == 0 ? COLOR_MOTOR_0 : COLOR_MOTOR_1);

        /* Value label (sibling of arc, stored as child of cont) */
        lv_obj_t *child = lv_obj_get_child(cont, 1); /* val label */
        s_gauge_val[i] = child;

        /* Torque readout */
        s_torque_label[i] = lv_label_create(cont);
        lv_label_set_text(s_torque_label[i], "T: --");
        lv_obj_set_style_text_color(s_torque_label[i], COLOR_TEXT_DIM, 0);
    }

    /* ── Preset quick‑select strip ──────────────── */
    ui_preset_grid_create(page, NULL);

    /* ── Navigation buttons ─────────────────────── */
    lv_obj_t *nav_row = lv_obj_create(page);
    lv_obj_set_size(nav_row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(nav_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(nav_row, LV_FLEX_ALIGN_SPACE_EVENLY,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_style(nav_row, &style_bg, 0);

    lv_obj_t *btn_fx = lv_btn_create(nav_row);
    lv_obj_add_style(btn_fx, &style_btn_primary, 0);
    lv_obj_add_event_cb(btn_fx, nav_effects_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lbl_fx = lv_label_create(btn_fx);
    lv_label_set_text(lbl_fx, "Effects");

    lv_obj_t *btn_motor = lv_btn_create(nav_row);
    lv_obj_add_style(btn_motor, &style_btn_primary, 0);
    lv_obj_add_event_cb(btn_motor, nav_motor_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lbl_motor = lv_label_create(btn_motor);
    lv_label_set_text(lbl_motor, "Motor");

    lv_obj_t *btn_set = lv_btn_create(nav_row);
    lv_obj_add_style(btn_set, &style_btn_primary, 0);
    lv_obj_add_event_cb(btn_set, nav_settings_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lbl_set = lv_label_create(btn_set);
    lv_label_set_text(lbl_set, LV_SYMBOL_SETTINGS);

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
        ui_status_bar_update(s_status_bar);
    }
}