/*
 * ui_styles.c — LVGL Styles Implementation
 */
#include "ui/ui_styles.h"

/* ── Style Object Definitions ──────────────────── */
lv_style_t style_bg;
lv_style_t style_surface;
lv_style_t style_header_label;
lv_style_t style_value_label;
lv_style_t style_btn_primary;
lv_style_t style_btn_danger;
lv_style_t style_knob_indicator;
lv_style_t style_slider_accent;
lv_style_t style_status_good;
lv_style_t style_status_warn;
lv_style_t style_status_bad;

void ui_styles_init(void) {
    /* Background */
    lv_style_init(&style_bg);
    lv_style_set_bg_color(&style_bg, COLOR_BG);
    lv_style_set_bg_opa(&style_bg, LV_OPA_COVER);
    lv_style_set_pad_all(&style_bg, 0);

    /* Surface panel */
    lv_style_init(&style_surface);
    lv_style_set_bg_color(&style_surface, COLOR_SURFACE);
    lv_style_set_bg_opa(&style_surface, LV_OPA_COVER);
    lv_style_set_radius(&style_surface, 8);
    lv_style_set_pad_all(&style_surface, PAD_MD);
    lv_style_set_border_width(&style_surface, 1);
    lv_style_set_border_color(&style_surface, COLOR_PRIMARY);
    lv_style_set_border_opa(&style_surface, LV_OPA_50);

    /* Header label */
    lv_style_init(&style_header_label);
    lv_style_set_text_color(&style_header_label, COLOR_TEXT);
    lv_style_set_text_font(&style_header_label, LV_FONT_DEFAULT);

    /* Value label (centered, large) */
    lv_style_init(&style_value_label);
    lv_style_set_text_color(&style_value_label, COLOR_ACCENT);
    lv_style_set_text_font(&style_value_label, LV_FONT_DEFAULT);
    lv_style_set_text_align(&style_value_label, LV_TEXT_ALIGN_CENTER);

    /* Primary button */
    lv_style_init(&style_btn_primary);
    lv_style_set_bg_color(&style_btn_primary, COLOR_PRIMARY);
    lv_style_set_bg_opa(&style_btn_primary, LV_OPA_COVER);
    lv_style_set_radius(&style_btn_primary, 6);
    lv_style_set_text_color(&style_btn_primary, COLOR_TEXT);
    lv_style_set_pad_hor(&style_btn_primary, PAD_XL);
    lv_style_set_pad_ver(&style_btn_primary, PAD_SM);

    /* Danger button */
    lv_style_init(&style_btn_danger);
    lv_style_set_bg_color(&style_btn_danger, COLOR_DANGER);
    lv_style_set_bg_opa(&style_btn_danger, LV_OPA_COVER);
    lv_style_set_radius(&style_btn_danger, 6);
    lv_style_set_text_color(&style_btn_danger, COLOR_TEXT);
    lv_style_set_pad_hor(&style_btn_danger, PAD_XL);
    lv_style_set_pad_ver(&style_btn_danger, PAD_SM);

    /* Knob indicator */
    lv_style_init(&style_knob_indicator);
    lv_style_set_bg_color(&style_knob_indicator, COLOR_ACCENT);
    lv_style_set_radius(&style_knob_indicator, LV_RADIUS_CIRCLE);

    /* Accent slider */
    lv_style_init(&style_slider_accent);
    lv_style_set_bg_color(&style_slider_accent, COLOR_ACCENT);
    lv_style_set_bg_opa(&style_slider_accent, LV_OPA_COVER);

    /* Status indicators */
    lv_style_init(&style_status_good);
    lv_style_set_bg_color(&style_status_good, COLOR_SUCCESS);
    lv_style_set_bg_opa(&style_status_good, LV_OPA_COVER);
    lv_style_set_radius(&style_status_good, LV_RADIUS_CIRCLE);

    lv_style_init(&style_status_warn);
    lv_style_set_bg_color(&style_status_warn, COLOR_WARNING);
    lv_style_set_bg_opa(&style_status_warn, LV_OPA_COVER);
    lv_style_set_radius(&style_status_warn, LV_RADIUS_CIRCLE);

    lv_style_init(&style_status_bad);
    lv_style_set_bg_color(&style_status_bad, COLOR_DANGER);
    lv_style_set_bg_opa(&style_status_bad, LV_OPA_COVER);
    lv_style_set_radius(&style_status_bad, LV_RADIUS_CIRCLE);
}