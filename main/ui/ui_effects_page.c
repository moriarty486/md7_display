/*
 * ui_effects_page.c — Sound Effects & Preset Selection Page
 */
#include "ui/ui_effects_page.h"
#include "ui/ui_styles.h"
#include "ui/ui_components.h"
#include "core/synthesizer_app.h"

/* ── Back to main ──────────────────────────────── */
static void back_cb(lv_event_t *e) {
    (void)e;
    synthesizer_app_show_page(PAGE_MAIN);
}

lv_obj_t *ui_effects_page_create(lv_obj_t *screen) {
    lv_obj_t *page = lv_obj_create(screen);
    lv_obj_set_size(page, LV_PCT(100), LV_PCT(100));
    lv_obj_set_flex_flow(page, LV_FLEX_FLOW_COLUMN);
    lv_obj_add_style(page, &style_bg, 0);
    lv_obj_set_style_pad_all(page, PAD_SM, 0);
    lv_obj_set_scrollbar_mode(page, LV_SCROLLBAR_MODE_OFF);

    /* Nav bar */
    ui_nav_bar_create(page, "Effects", back_cb);

    /* ── Preset selection grid ──────────────────── */
    ui_preset_grid_create(page, NULL);

    /* ── Reverb slider ──────────────────────────── */
    lv_obj_t *slider_reverb = ui_labelled_slider_create(page,
        "Reverb", 0, 127);
    lv_slider_set_value(slider_reverb, 40, LV_ANIM_OFF);

    /* ── Chorus slider ──────────────────────────── */
    lv_obj_t *slider_chorus = ui_labelled_slider_create(page,
        "Chorus", 0, 127);
    lv_slider_set_value(slider_chorus, 20, LV_ANIM_OFF);

    /* ── Delay slider ───────────────────────────── */
    lv_obj_t *slider_delay = ui_labelled_slider_create(page,
        "Delay", 0, 127);
    lv_slider_set_value(slider_delay, 0, LV_ANIM_OFF);

    /* ── Filter Cutoff ──────────────────────────── */
    lv_obj_t *slider_cutoff = ui_labelled_slider_create(page,
        "Cutoff", 0, 127);
    lv_slider_set_value(slider_cutoff, 80, LV_ANIM_OFF);

    /* ── Filter Resonance ───────────────────────── */
    lv_obj_t *slider_res = ui_labelled_slider_create(page,
        "Resonance", 0, 127);
    lv_slider_set_value(slider_res, 0, LV_ANIM_OFF);

    return page;
}