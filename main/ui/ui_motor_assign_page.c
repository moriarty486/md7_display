/*
 * ui_motor_assign_page.c — Motor Channel Assignment Page
 */
#include "ui/ui_motor_assign_page.h"
#include "ui/ui_styles.h"
#include "ui/ui_components.h"
#include "core/synthesizer_app.h"

/* ── Back to main ──────────────────────────────── */
static void back_cb(lv_event_t *e) {
    (void)e;
    synthesizer_app_show_page(PAGE_MAIN);
}

lv_obj_t *ui_motor_assign_page_create(lv_obj_t *screen) {
    lv_obj_t *page = lv_obj_create(screen);
    lv_obj_set_size(page, LV_PCT(100), LV_PCT(100));
    lv_obj_set_flex_flow(page, LV_FLEX_FLOW_COLUMN);
    lv_obj_add_style(page, &style_bg, 0);
    lv_obj_set_style_pad_all(page, PAD_SM, 0);
    lv_obj_set_scrollbar_mode(page, LV_SCROLLBAR_MODE_OFF);

    /* Nav bar */
    ui_nav_bar_create(page, "Motor Assign", back_cb);

    /* ── Layer → Motor 0 dropdown ─────────────────── */
    ui_labelled_dropdown_create(page, "Motor 0 Layer",
        "None\nOscillator 1\nOscillator 2\nSub Osc\nNoise");

    /* ── Layer → Motor 1 dropdown ─────────────────── */
    ui_labelled_dropdown_create(page, "Motor 1 Layer",
        "None\nOscillator 1\nOscillator 2\nSub Osc\nNoise");

    /* ── Torque limit sliders ──────────────────────── */
    ui_labelled_slider_create(page, "Motor 0 Torque Limit %", 0, 100);
    ui_labelled_slider_create(page, "Motor 1 Torque Limit %", 0, 100);

    /* ── Motor test buttons ────────────────────────── */
    lv_obj_t *row = lv_obj_create(page);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_EVENLY,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_style(row, &style_bg, 0);

    lv_obj_t *btn_test0 = lv_btn_create(row);
    lv_obj_add_style(btn_test0, &style_btn_primary, 0);
    lv_obj_t *lbl0 = lv_label_create(btn_test0);
    lv_label_set_text(lbl0, "Test M0");

    lv_obj_t *btn_test1 = lv_btn_create(row);
    lv_obj_add_style(btn_test1, &style_btn_primary, 0);
    lv_obj_t *lbl1 = lv_label_create(btn_test1);
    lv_label_set_text(lbl1, "Test M1");

    return page;
}