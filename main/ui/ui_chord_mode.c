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
static lv_obj_t *s_chord_name   = NULL;   /* centered chord symbol */
static lv_obj_t *s_acc_chip     = NULL;   /* accidental state (C_HIGH) */
static lv_obj_t *s_acc_label    = NULL;   /* "ACC n" inside the chip */
static lv_obj_t *s_key_chips[5] = {NULL}; /* C# D# F# G# A# status */
static lv_obj_t *s_key_labels[5] = {NULL};
/* M0/M1 role placeholders — chord-scoped names (`s_ch_*`, no clash with
 * Free Play's `s_fp_*` objects) and placed in a screen band Free Play
 * never occupies (y=88..107), so the two pages never overlap. */
static lv_obj_t *s_ch_m0_chip  = NULL;
static lv_obj_t *s_ch_m0_label = NULL;
static lv_obj_t *s_ch_m1_chip  = NULL;
static lv_obj_t *s_ch_m1_label = NULL;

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

/* ── Status text tables (ASCII accidentals — the bundled font has no
 *   U+266D/E/F glyphs) ───────────────────────────── */
static const char *s_third_names[2]   = {"3rd Maj", "3rd Min"};
static const char *s_seventh_names[3] = {"7th Off", "7th Dom7", "7th Maj7"};
static const char *s_fifth_names[3]   = {"5th P5",  "5th b5",   "5th aug"};
static const char *s_sus_names[3]     = {"Sus Off", "Sus2",     "Sus4"};
static const char *s_ext_names[3]     = {"Ext Off", "Add9",     "#9"};

/* Accidental chip colours: Natural=green, Sharp=amber, Flat=blue */
static const uint32_t s_acc_colors[3] = { 0x00FF44, 0xFFAA00, 0x4488FF };
static const char *s_acc_names[3]     = { "ACC n", "ACC #", "ACC b" };

#define KEY_CHIP_W   82
#define KEY_CHIP_H   24
#define KEY_CHIP_GAP 3
#define KEY_ROW_Y    112

static const uint32_t KEY_CHIP_BG    = 0x141B2A;
static const uint32_t KEY_CHIP_BORDER_ON  = 0x4A5A78;
static const uint32_t KEY_CHIP_BORDER_OFF = 0x26303F;
static const uint32_t KEY_TEXT_ON    = 0x00FFCC;
static const uint32_t KEY_TEXT_OFF   = 0x5A6478;

/* M0/M1 placeholder role names (AUX1 / AUX3) — chord-scoped tables */
#define CH_M0_ROLE_COUNT 3
#define CH_M1_ROLE_COUNT 3
static const char *s_ch_m0_role_names[CH_M0_ROLE_COUNT] = {
    "Role A", "Role B", "Role C"
};
static const char *s_ch_m1_role_names[CH_M1_ROLE_COUNT] = {
    "Role A", "Role B", "Role C"
};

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

    /* Chord name — centered, single line */
    s_chord_name = lv_label_create(s_ui_root);
    lv_label_set_text(s_chord_name, "C");
    lv_obj_set_style_text_color(s_chord_name, lv_color_hex(0x00FFCC), 0);
    lv_obj_set_style_text_font(s_chord_name, &lv_font_montserrat_14, 0);
    lv_obj_set_width(s_chord_name, 428);
    lv_obj_set_style_text_align(s_chord_name, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(s_chord_name, 0, 34);

    /* Accidental chip (C_HIGH state) — centered under the chord name */
    s_acc_chip = chord_make_rect(s_ui_root, 164, 64, 100, 22,
                                 0x141B2A, s_acc_colors[0]);
    s_acc_label = lv_label_create(s_acc_chip);
    lv_label_set_text(s_acc_label, "ACC n");
    lv_obj_set_style_text_color(s_acc_label,
                                lv_color_hex((int)s_acc_colors[0]), 0);
    lv_obj_set_style_text_font(s_acc_label, &lv_font_montserrat_14, 0);
    lv_obj_center(s_acc_label);

    /* Five black-key status chips: C# D# F# G# A# */
    lv_coord_t row_x = (lv_coord_t)((428 - (5 * KEY_CHIP_W + 4 * KEY_CHIP_GAP)) / 2);
    for (int k = 0; k < 5; k++) {
        lv_coord_t x = (lv_coord_t)(row_x + k * (KEY_CHIP_W + KEY_CHIP_GAP));
        s_key_chips[k] = chord_make_rect(s_ui_root, x, KEY_ROW_Y,
                                         KEY_CHIP_W, KEY_CHIP_H,
                                         KEY_CHIP_BG, KEY_CHIP_BORDER_OFF);
        s_key_labels[k] = lv_label_create(s_key_chips[k]);
        lv_label_set_text(s_key_labels[k], "Off");
        lv_obj_set_style_text_color(s_key_labels[k],
                                    lv_color_hex((int)KEY_TEXT_OFF), 0);
        lv_obj_set_style_text_font(s_key_labels[k], &lv_font_montserrat_14, 0);
        lv_obj_center(s_key_labels[k]);
    }

    /* M0 role chip — bottom-left band (y=88..107).  Free Play's highest
     * UI row ends at y=71, so these can never overlap its M1 controls. */
    s_ch_m0_chip = chord_make_rect(s_ui_root, 1, 88, 104, 20, 0x141B2A,
                                   s_patch_accents[0]);
    s_ch_m0_label = lv_label_create(s_ch_m0_chip);
    lv_label_set_text(s_ch_m0_label, "M0 Role A");
    lv_obj_set_style_text_color(s_ch_m0_label, lv_color_hex(0xCCCCCC), 0);
    lv_obj_set_style_text_font(s_ch_m0_label, &lv_font_montserrat_14, 0);
    lv_obj_set_width(s_ch_m0_label, 104);
    lv_obj_set_style_text_align(s_ch_m0_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_pad_all(s_ch_m0_label, 0, 0);
    lv_obj_center(s_ch_m0_label);

    /* M1 role chip — bottom-right band (y=88..107), same free zone */
    s_ch_m1_chip = chord_make_rect(s_ui_root, 323, 88, 104, 20, 0x141B2A,
                                   s_patch_accents[0]);
    s_ch_m1_label = lv_label_create(s_ch_m1_chip);
    lv_label_set_text(s_ch_m1_label, "M1 Role A");
    lv_obj_set_style_text_color(s_ch_m1_label, lv_color_hex(0xCCCCCC), 0);
    lv_obj_set_style_text_font(s_ch_m1_label, &lv_font_montserrat_14, 0);
    lv_obj_set_width(s_ch_m1_label, 104);
    lv_obj_set_style_text_align(s_ch_m1_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_pad_all(s_ch_m1_label, 0, 0);
    lv_obj_center(s_ch_m1_label);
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

/* Set one black-key status chip (k = 0..4) to active/inactive look. */
static void chord_ui_set_key_status(int k, const char *text, bool active)
{
    if (!s_key_chips[k] || !s_key_labels[k]) return;
    lv_obj_set_style_border_color(s_key_chips[k],
        lv_color_hex((int)(active ? KEY_CHIP_BORDER_ON : KEY_CHIP_BORDER_OFF)), 0);
    lv_obj_set_style_text_color(s_key_labels[k],
        lv_color_hex((int)(active ? KEY_TEXT_ON : KEY_TEXT_OFF)), 0);
    lv_label_set_text(s_key_labels[k], text ? text : "--");
}

void chord_ui_update(const char *name, uint8_t acc, uint8_t third,
                     uint8_t seventh, uint8_t fifth, uint8_t sus,
                     uint8_t ext, uint8_t m0_role, uint8_t m1_role)
{
    if (acc > 2 || third > 1 || seventh > 2 || fifth > 2 ||
        sus > 2 || ext > 2 ||
        m0_role >= CH_M0_ROLE_COUNT || m1_role >= CH_M1_ROLE_COUNT) return;

    if (!lvgl_port_lock(0)) return;

    if (s_chord_name) lv_label_set_text(s_chord_name, name ? name : "");

    if (s_acc_chip) {
        lv_obj_set_style_border_color(s_acc_chip,
                                      lv_color_hex((int)s_acc_colors[acc]), 0);
    }
    if (s_acc_label) {
        lv_label_set_text(s_acc_label, s_acc_names[acc]);
        lv_obj_set_style_text_color(s_acc_label,
                                    lv_color_hex((int)s_acc_colors[acc]), 0);
    }

    /* M0 / M1 role chips — border cycles with the role's accent colour */
    if (s_ch_m0_chip) {
        lv_obj_set_style_border_color(s_ch_m0_chip,
            lv_color_hex((int)s_patch_accents[m0_role % 6]), 0);
    }
    if (s_ch_m0_label) {
        lv_label_set_text_fmt(s_ch_m0_label, "M0 %s", s_ch_m0_role_names[m0_role]);
    }
    if (s_ch_m1_chip) {
        lv_obj_set_style_border_color(s_ch_m1_chip,
            lv_color_hex((int)s_patch_accents[m1_role % 6]), 0);
    }
    if (s_ch_m1_label) {
        lv_label_set_text_fmt(s_ch_m1_label, "M1 %s", s_ch_m1_role_names[m1_role]);
    }

    chord_ui_set_key_status(0, s_third_names[third], third != 0);
    chord_ui_set_key_status(1, s_seventh_names[seventh], seventh != 0);
    chord_ui_set_key_status(2, s_fifth_names[fifth], fifth != 0);
    chord_ui_set_key_status(3, s_sus_names[sus], sus != 0);
    chord_ui_set_key_status(4, s_ext_names[ext], ext != 0);

    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}
