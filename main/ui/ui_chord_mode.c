/*
 * ui_chord_mode.c — Chord mode UI
 *
 * Individual UI file for chord mode.  Keeps the patch-chip design from
 * Free Play (name + #number inside a rounded chip whose border cycles with
 * the patch accent colour), but owns its own objects — nothing is shared
 * with mode_freeplay.c.
 */
#include "ui/ui_chord_mode.h"
#include "modes/mode_freeplay.h"   /* current patch accessors */
#include "esp_lvgl_port.h"

/* ── UI objects ─────────────────────────────────── */
static lv_obj_t *s_ui_root      = NULL;   /* hidden outside chord mode */
static lv_obj_t *s_patch_chip   = NULL;   /* patch chip (Free Play design) */
static lv_obj_t *s_patch_name   = NULL;   /* patch name inside chip */
static lv_obj_t *s_patch_hash   = NULL;   /* "#123" inside chip */
static lv_obj_t *s_chord_label  = NULL;   /* centered chord display */

/* Patch accent palette — mirrors mode_freeplay.c (cycles with patch #) */
static const uint32_t s_patch_accents[6] = {
    0x00FFCC, 0xFFAA00, 0xFF55CC, 0x55CCFF, 0x88FF66, 0xAA88FF
};

/* ── Helpers ────────────────────────────────────── */

static lv_obj_t *chord_make_rect(lv_obj_t *parent, lv_coord_t x, lv_coord_t y,
                                 lv_coord_t w, lv_coord_t h, uint32_t bg,
                                 uint32_t bord)
{
    lv_obj_t *r = lv_obj_create(parent);
    lv_obj_set_size(r, w, h);
    lv_obj_set_pos(r, x, y);
    lv_obj_set_style_bg_color(r, lv_color_hex((int)bg), 0);
    lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(r, 1, 0);
    lv_obj_set_style_border_color(r, lv_color_hex((int)bord), 0);
    lv_obj_set_style_pad_all(r, 0, 0);
    lv_obj_set_style_radius(r, 6, 0);
    lv_obj_clear_flag(r, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(r, LV_SCROLLBAR_MODE_OFF);
    return r;
}

/* Refresh patch chip from current patch state (LVGL lock held) */
static void chord_ui_refresh_patch_locked(void)
{
    uint16_t patch = freeplay_get_current_patch();
    uint32_t color = s_patch_accents[patch % 6];

    if (s_patch_chip) {
        lv_obj_set_style_border_color(s_patch_chip, lv_color_hex((int)color), 0);
    }
    if (s_patch_name) {
        lv_label_set_text(s_patch_name, freeplay_get_patch_name());
    }
    if (s_patch_hash) {
        lv_label_set_text_fmt(s_patch_hash, "#%d", (int)patch);
    }
}

/* ── Public API ─────────────────────────────────── */

void chord_ui_create(lv_obj_t *parent)
{
    /* Transparent full-screen root — hidden outside chord mode */
    s_ui_root = lv_obj_create(parent);
    lv_obj_set_size(s_ui_root, 428, 142);
    lv_obj_set_pos(s_ui_root, 0, 0);
    lv_obj_set_style_bg_opa(s_ui_root, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_ui_root, 0, 0);
    lv_obj_set_style_pad_all(s_ui_root, 0, 0);
    lv_obj_clear_flag(s_ui_root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(s_ui_root, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(s_ui_root, LV_OBJ_FLAG_HIDDEN);

    /* Patch chip — same position/size/style as Free Play's engine chip */
    s_patch_chip = chord_make_rect(s_ui_root, 109, 0, 210, 20, 0x141B2A,
                                   s_patch_accents[0]);

    /* Patch name — left, scrolls when too long */
    s_patch_name = lv_label_create(s_patch_chip);
    lv_label_set_text(s_patch_name, "Engine: --");
    lv_obj_set_style_text_color(s_patch_name, lv_color_hex(0x00FFCC), 0);
    lv_obj_set_style_text_font(s_patch_name, &lv_font_montserrat_14, 0);
    lv_obj_set_width(s_patch_name, 160);
    lv_label_set_long_mode(s_patch_name, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_anim_duration(s_patch_name, 10000, 0);
    lv_obj_set_style_text_align(s_patch_name, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_set_style_pad_all(s_patch_name, 0, 0);
    lv_obj_align(s_patch_name, LV_ALIGN_LEFT_MID, 8, 0);

    /* Patch number — right side of chip */
    s_patch_hash = lv_label_create(s_patch_chip);
    lv_label_set_text(s_patch_hash, "#0");
    lv_obj_set_style_text_color(s_patch_hash, lv_color_hex(0x7A7F8C), 0);
    lv_obj_set_style_text_font(s_patch_hash, &lv_font_montserrat_14, 0);
    lv_obj_align(s_patch_hash, LV_ALIGN_RIGHT_MID, -8, 0);

    /* Chord display — centered */
    s_chord_label = lv_label_create(s_ui_root);
    lv_label_set_text(s_chord_label, "");
    lv_obj_set_style_text_color(s_chord_label, lv_color_hex(0x4488FF), 0);
    lv_obj_set_style_text_font(s_chord_label, &lv_font_montserrat_14, 0);
    lv_obj_center(s_chord_label);
}

void chord_ui_enter(void)
{
    if (!s_ui_root) return;
    if (lvgl_port_lock(0)) {
        /* Chord mode owns its own chip — hide Free Play's shared objects
         * so two patch chips never overlap. */
        freeplay_ui_hide_shared(true);
        lv_obj_remove_flag(s_ui_root, LV_OBJ_FLAG_HIDDEN);
        chord_ui_refresh_patch_locked();
        lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
        lvgl_port_unlock();
    }
}

void chord_ui_exit(void)
{
    if (!s_ui_root) return;
    if (lvgl_port_lock(0)) {
        lv_obj_add_flag(s_ui_root, LV_OBJ_FLAG_HIDDEN);
        freeplay_ui_hide_shared(false);  /* restore Free Play chip + octave label */
        lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
        lvgl_port_unlock();
    }
}

void chord_ui_set_chord_text(const char *text)
{
    if (!s_chord_label) return;
    if (lvgl_port_lock(0)) {
        lv_label_set_text(s_chord_label, text ? text : "");
        lvgl_port_unlock();
    }
}
