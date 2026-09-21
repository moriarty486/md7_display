/*
 * ui_mode_nav.c — Fn mode-navigation overlay (8 modes)
 *
 * Semi-transparent overlay stacked above all pages. The selected
 * row is highlighted teal; M0 notches move the highlight; releasing
 * Fn makes synthesizer_app.c jump to the highlighted mode.
 */
#include "ui_mode_nav.h"
#include "esp_lvgl_port.h"

/* 8 rows must fit the 142 px screen: 14 + 8 x 15 = 134 px */
#define NAV_ROW_H    15
#define NAV_ROW_Y0   14

#define C_ROW_BG       0x14161C   /* idle row background */
#define C_ROW_SEL_BG   0x123A2C   /* highlighted row background */
#define C_ROW_BORDER   0x2A2E38
#define C_ROW_SEL_BOR  0x00FFCC
#define C_TEXT_IDLE    0x7A7F8C
#define C_TEXT_SEL     0x00FFCC

static const char *const s_mode_names[SYNTH_MODE_COUNT] = {
    "Free Play", "Chord", "Drum Looper", "Beat & Sampler",
    "Sequencer", "DJ Mixer", "Music Player", "Settings"
};

static bool         s_active     = false;
static synth_mode_t s_selection  = SYNTH_MODE_FREE_PLAY;
static lv_obj_t    *s_page       = NULL;
static lv_obj_t    *s_rows[SYNTH_MODE_COUNT]   = { NULL };
static lv_obj_t    *s_labels[SYNTH_MODE_COUNT] = { NULL };

/* Right-side volume display (blank area next to the bars) */
static lv_obj_t *s_vol_kind = NULL;  /* "SPK" / "HP" / "USB" */
static lv_obj_t *s_vol_val  = NULL;  /* "80%" */

/* ── Repaint row colours for current selection ──
 *  Callers run from the octave-poll task (no LVGL lock held). */
static void nav_refresh(void)
{
    if (!s_page) return;
    if (!lvgl_port_lock(0)) return;

    for (int i = 0; i < SYNTH_MODE_COUNT; i++) {
        bool sel = ((int)s_selection == i);
        lv_obj_set_style_bg_color(s_rows[i],
                                  lv_color_hex(sel ? C_ROW_SEL_BG : C_ROW_BG), 0);
        lv_obj_set_style_border_color(s_rows[i],
                                      lv_color_hex(sel ? C_ROW_SEL_BOR : C_ROW_BORDER), 0);
        lv_obj_set_style_text_color(s_labels[i],
                                    lv_color_hex(sel ? C_TEXT_SEL : C_TEXT_IDLE), 0);
    }

    lvgl_port_unlock();

    /* Wake the LVGL task so the highlight renders immediately instead
     * of waiting for the next natural LVGL refresh tick. */
    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
}

void mode_nav_page_create(lv_obj_t *parent)
{
    s_page = parent;

    lv_obj_t *title = lv_label_create(parent);
    lv_label_set_text(title, "Mode Nav");
    lv_obj_set_style_text_color(title, lv_color_hex(C_TEXT_SEL), 0);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_14, 0);
    lv_obj_set_pos(title, 1, -3);  /* same as Drum Looper / mode title */

    lv_obj_t *hint = lv_label_create(parent);
    lv_label_set_text(hint, "M0 mode · M1 volume");
    lv_obj_set_style_text_color(hint, lv_color_hex(C_TEXT_IDLE), 0);
    lv_obj_set_style_text_font(hint, &lv_font_montserrat_14, 0);
    lv_obj_set_pos(hint, 110, -3);

    /* Volume display — right-hand side, in the blank area */
    lv_obj_t *vol_title = lv_label_create(parent);
    lv_label_set_text(vol_title, "VOL");
    lv_obj_set_style_text_color(vol_title, lv_color_hex(C_TEXT_IDLE), 0);
    lv_obj_set_style_text_font(vol_title, &lv_font_montserrat_14, 0);
    lv_obj_set_pos(vol_title, 330, -3);

    s_vol_kind = lv_label_create(parent);
    lv_label_set_text(s_vol_kind, "SPK");
    lv_obj_set_style_text_color(s_vol_kind, lv_color_hex(C_TEXT_SEL), 0);
    lv_obj_set_style_text_font(s_vol_kind, &lv_font_montserrat_14, 0);
    lv_obj_set_pos(s_vol_kind, 310, 16);

    s_vol_val = lv_label_create(parent);
    lv_label_set_text(s_vol_val, "80%");
    lv_obj_set_style_text_color(s_vol_val, lv_color_hex(0xCCCCCC), 0);
    lv_obj_set_style_text_font(s_vol_val, &lv_font_montserrat_14, 0);
    lv_obj_set_pos(s_vol_val, 310, 40);

    for (int i = 0; i < SYNTH_MODE_COUNT; i++) {
        s_rows[i] = lv_obj_create(parent);
        lv_obj_set_size(s_rows[i], 140, NAV_ROW_H);  /* 7×18 = 126px, fills to bottom */
        lv_obj_set_pos(s_rows[i], 4, NAV_ROW_Y0 + i * NAV_ROW_H);
        lv_obj_set_style_bg_color(s_rows[i], lv_color_hex(C_ROW_BG), 0);
        lv_obj_set_style_bg_opa(s_rows[i], LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(s_rows[i], 1, 0);
        lv_obj_set_style_border_color(s_rows[i], lv_color_hex(C_ROW_BORDER), 0);
        lv_obj_set_style_pad_all(s_rows[i], 0, 0);
        lv_obj_set_style_radius(s_rows[i], 4, 0);
        lv_obj_clear_flag(s_rows[i], LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scrollbar_mode(s_rows[i], LV_SCROLLBAR_MODE_OFF);

        s_labels[i] = lv_label_create(s_rows[i]);
        lv_label_set_text(s_labels[i], s_mode_names[i]);
        lv_obj_set_style_text_color(s_labels[i], lv_color_hex(C_TEXT_IDLE), 0);
        lv_obj_set_style_text_font(s_labels[i], &lv_font_montserrat_14, 0);
        lv_obj_align(s_labels[i], LV_ALIGN_LEFT_MID, 8, 0);
    }
}

void mode_nav_open(synth_mode_t initial)
{
    s_active    = true;
    s_selection = initial;
    nav_refresh();

    if (s_page && lvgl_port_lock(0)) {
        lv_obj_remove_flag(s_page, LV_OBJ_FLAG_HIDDEN);
        lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
        lvgl_port_unlock();
    }
}

void mode_nav_close(void)
{
    s_active = false;

    if (s_page && lvgl_port_lock(0)) {
        lv_obj_add_flag(s_page, LV_OBJ_FLAG_HIDDEN);
        lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
        lvgl_port_unlock();
    }
}

bool mode_nav_is_active(void)
{
    return s_active;
}

synth_mode_t mode_nav_get_selection(void)
{
    return s_selection;
}

void mode_nav_step(int8_t dir)
{
    int idx = (int)s_selection + (dir > 0 ? 1 : -1);
    if (idx < 0) idx = SYNTH_MODE_COUNT - 1;
    if (idx >= SYNTH_MODE_COUNT) idx = 0;
    s_selection = (synth_mode_t)idx;
    nav_refresh();
}

void mode_nav_set_selection(synth_mode_t mode)
{
    if (mode >= SYNTH_MODE_COUNT) return;
    if (s_selection == mode) return;
    s_selection = mode;
    nav_refresh();
}

void mode_nav_update_volume(uint8_t vol, nav_volume_kind_t kind)
{
    if (!s_page || !s_vol_kind || !s_vol_val) return;
    if (!lvgl_port_lock(0)) return;

    static const char *labels[] = { "SPK", "HP", "USB" };
    static const uint32_t colors[] = { C_TEXT_SEL, 0xFFAA00, 0x4DA6FF };
    if (kind > NAV_VOLUME_USB) kind = NAV_VOLUME_SPK;
    lv_label_set_text(s_vol_kind, labels[kind]);
    lv_obj_set_style_text_color(s_vol_kind,
                                lv_color_hex(colors[kind]), 0);
    lv_label_set_text_fmt(s_vol_val, "%d%%", (int)vol);

    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}

void mode_nav_update_volume_none(void)
{
    if (!s_page || !s_vol_kind || !s_vol_val) return;
    if (!lvgl_port_lock(0)) return;

    lv_label_set_text(s_vol_kind, "—");
    lv_obj_set_style_text_color(s_vol_kind, lv_color_hex(C_TEXT_IDLE), 0);
    lv_label_set_text(s_vol_val, "—");

    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}
