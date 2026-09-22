/*
 * ui_chord_mode.c — Chord mode UI (2026-09 redesign)
 *
 * Layout (428×142):
 *   ─ "CHORD" title + patch chip (same design as Free Play's engine chip)
 *   ─ big latched-chord display (accent when the root is locked)
 *   ─ type / range chip        (MAJOR  LOW)
 *   ─ hint line                (KEYS=LOCK  M0=TONE/RANGE  M1=ARP/STRUM)
 *   ─ bottom band: ARP chip + STRUM chip
 * Owns its objects — nothing shared with mode_freeplay.c except the patch
 * state accessors and the shared-chip hide/restore calls.
 */
#include "ui/ui_chord_mode.h"
#include "modes/mode_freeplay.h"   /* current patch accessors */
#include "esp_lvgl_port.h"
#include <stdio.h>

/* ── UI objects ─────────────────────────────────── */
static lv_obj_t *s_ui_root      = NULL;   /* hidden outside chord mode */
static lv_obj_t *s_patch_chip   = NULL;
static lv_obj_t *s_patch_name   = NULL;
static lv_obj_t *s_patch_hash   = NULL;
static lv_obj_t *s_chord_name   = NULL;   /* big latched chord display */
static lv_obj_t *s_type_chip    = NULL;
static lv_obj_t *s_type_label   = NULL;   /* "MAJOR  LOW" */
static lv_obj_t *s_hint_label   = NULL;
static lv_obj_t *s_range_chip   = NULL;   /* octave selector strip */
static lv_obj_t *s_range_label  = NULL;   /* "MIN  2 3 [4] 5 6  C-HIGH" */
static lv_obj_t *s_arp_chip     = NULL;
static lv_obj_t *s_arp_label    = NULL;   /* "ARP 120 UP - 5n" */
static lv_obj_t *s_strum_chip   = NULL;
static lv_obj_t *s_strum_label  = NULL;   /* "STRUM 55%" / "STRUM AUTO" */

/* Patch accent palette — mirrors mode_freeplay.c (cycles with patch #) */
static const uint32_t s_patch_accents[6] = {
    0x00FFCC, 0xFFAA00, 0xFF55CC, 0x55CCFF, 0x88FF66, 0xAA88FF
};

#define CH_ACCENT   0x00FFCC
#define CH_MUTED    0x7A7F8C
#define CH_PANEL    0x141B2A
#define CH_BORDER   0x26303F
#define CH_TEXT     0xF2F5F7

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

static lv_obj_t *chord_make_label(lv_obj_t *parent, const char *text,
                                  lv_coord_t x, lv_coord_t y, lv_coord_t w,
                                  uint32_t color, lv_text_align_t align)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, text);
    lv_obj_set_pos(l, x, y);
    lv_obj_set_width(l, w);
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(l, align, 0);
    lv_obj_set_style_text_color(l, lv_color_hex((int)color), 0);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
    return l;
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

/* Build the octave row with the selected octave in brackets, e.g.
 * "2 3 [4] 5 6 " — every octave stays visible while one is highlighted. */
static void chord_ui_oct_row(char *buf, size_t len, const chord_view_t *view)
{
    size_t used = 0;
    for (uint8_t o = view->oct_min; o <= view->oct_max; o++) {
        int n = (o == view->oct_sel)
                    ? snprintf(buf + used, len - used, "[%u] ", (unsigned)o)
                    : snprintf(buf + used, len - used, "%u ", (unsigned)o);
        if (n < 0 || (size_t)n >= len - used) break;
        used += (size_t)n;
    }
    buf[len - 1] = '\0';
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

    /* Title */
    chord_make_label(s_ui_root, "CHORD", 5, -3, 100, CH_ACCENT,
                     LV_TEXT_ALIGN_LEFT);

    /* Patch chip (same position/size as Free Play's engine chip) */
    s_patch_chip = chord_make_rect(s_ui_root, 109, 0, 210, 20, CH_PANEL,
                                   s_patch_accents[0]);
    s_patch_name = lv_label_create(s_patch_chip);
    lv_label_set_text(s_patch_name, "Engine: --");
    lv_obj_set_style_text_color(s_patch_name, lv_color_hex(CH_ACCENT), 0);
    lv_obj_set_style_text_font(s_patch_name, &lv_font_montserrat_14, 0);
    lv_obj_set_width(s_patch_name, 160);
    lv_label_set_long_mode(s_patch_name, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(s_patch_name, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_set_style_pad_all(s_patch_name, 0, 0);
    lv_obj_align(s_patch_name, LV_ALIGN_LEFT_MID, 8, 0);

    s_patch_hash = lv_label_create(s_patch_chip);
    lv_label_set_text(s_patch_hash, "#0");
    lv_obj_set_style_text_color(s_patch_hash, lv_color_hex(CH_MUTED), 0);
    lv_obj_set_style_text_font(s_patch_hash, &lv_font_montserrat_14, 0);
    lv_obj_align(s_patch_hash, LV_ALIGN_RIGHT_MID, -8, 0);

    /* Big latched-chord display */
    s_chord_name = chord_make_label(s_ui_root, "--", 0, 26, 428, CH_MUTED,
                                    LV_TEXT_ALIGN_CENTER);

    /* Type / range chip */
    s_type_chip = chord_make_rect(s_ui_root, 129, 48, 170, 20, CH_PANEL,
                                  CH_BORDER);
    s_type_label = lv_label_create(s_type_chip);
    lv_label_set_text(s_type_label, "MAJOR  LOW");
    lv_obj_set_style_text_color(s_type_label, lv_color_hex(CH_TEXT), 0);
    lv_obj_set_style_text_font(s_type_label, &lv_font_montserrat_14, 0);
    lv_obj_center(s_type_label);

    /* Hint line */
    s_hint_label = chord_make_label(s_ui_root,
        "KEYS=LOCK  M0=TONE/RANGE  M1=ARP/STRUM",
        0, 70, 428, CH_MUTED, LV_TEXT_ALIGN_CENTER);

    /* Octave selector strip (M0 → right; C_HIGH latches) —
     * overlays the hint line only while relevant. */
    s_range_chip = chord_make_rect(s_ui_root, 34, 68, 360, 20, CH_PANEL,
                                   CH_BORDER);
    s_range_label = lv_label_create(s_range_chip);
    lv_label_set_text(s_range_label, "MIN  2 3 4 5 6  C-HIGH = SET");
    lv_obj_set_style_text_color(s_range_label, lv_color_hex(CH_ACCENT), 0);
    lv_obj_set_style_text_font(s_range_label, &lv_font_montserrat_14, 0);
    lv_obj_center(s_range_label);
    lv_obj_add_flag(s_range_chip, LV_OBJ_FLAG_HIDDEN);

    /* ARP chip — bottom-left band */
    s_arp_chip = chord_make_rect(s_ui_root, 1, 88, 209, 20, CH_PANEL,
                                 CH_BORDER);
    s_arp_label = lv_label_create(s_arp_chip);
    lv_label_set_text(s_arp_label, "ARP OFF");
    lv_obj_set_style_text_color(s_arp_label, lv_color_hex(CH_MUTED), 0);
    lv_obj_set_style_text_font(s_arp_label, &lv_font_montserrat_14, 0);
    lv_obj_center(s_arp_label);

    /* STRUM chip — bottom-right band */
    s_strum_chip = chord_make_rect(s_ui_root, 218, 88, 209, 20, CH_PANEL,
                                   CH_BORDER);
    s_strum_label = lv_label_create(s_strum_chip);
    lv_label_set_text(s_strum_label, "STRUM OFF");
    lv_obj_set_style_text_color(s_strum_label, lv_color_hex(CH_MUTED), 0);
    lv_obj_set_style_text_font(s_strum_label, &lv_font_montserrat_14, 0);
    lv_obj_center(s_strum_label);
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
        freeplay_ui_hide_shared(false);  /* restore Free Play chip */
        lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
        lvgl_port_unlock();
    }
}

void chord_ui_update(const chord_view_t *view)
{
    if (!view || !lvgl_port_lock(0)) return;

    /* Patch chip follows SFX-browser selections too */
    chord_ui_refresh_patch_locked();

    /* Latched chord display — accent when locked, muted while waiting */
    lv_label_set_text(s_chord_name, view->chord_name ? view->chord_name : "--");
    lv_obj_set_style_text_color(s_chord_name,
        lv_color_hex(view->root_locked ? CH_ACCENT : CH_MUTED), 0);

    /* Type / range */
    lv_label_set_text_fmt(s_type_label, "%s  %s", view->type_name,
                          view->range_text ? view->range_text : "");
    lv_obj_set_style_border_color(s_type_chip,
        lv_color_hex(view->root_locked ? CH_ACCENT : CH_BORDER), 0);

    /* Arpeggiator */
    uint32_t arp_col = view->arp_on ? CH_ACCENT : CH_MUTED;
    if (view->arp_on) {
        lv_label_set_text_fmt(s_arp_label, "ARP %u %s - %un",
                              (unsigned)view->arp_bpm, view->arp_mode,
                              (unsigned)view->arp_notes);
    } else {
        lv_label_set_text(s_arp_label, "ARP OFF");
    }
    lv_obj_set_style_text_color(s_arp_label, lv_color_hex((int)arp_col), 0);
    lv_obj_set_style_border_color(s_arp_chip, lv_color_hex((int)arp_col), 0);

    /* Strum / auto */
    uint32_t strum_col = view->auto_on ? 0xFFAA00
                       : view->strum_on ? CH_ACCENT : CH_MUTED;
    if (view->auto_on) {
        lv_label_set_text(s_strum_label, "STRUM AUTO");
    } else if (view->strum_on) {
        lv_label_set_text_fmt(s_strum_label, "STRUM %u/%u",
                              (unsigned)view->strum_notes,
                              (unsigned)view->strum_max);
    } else {
        lv_label_set_text(s_strum_label, "STRUM OFF");
    }
    lv_obj_set_style_text_color(s_strum_label, lv_color_hex((int)strum_col), 0);
    lv_obj_set_style_border_color(s_strum_chip, lv_color_hex((int)strum_col), 0);

    /* Octave selector strip — every octave visible, the one under the
     * highlight in brackets; C_HIGH latches it as MIN (≤90°) or MAX. */
    if (view->oct_show) {
        lv_obj_remove_flag(s_range_chip, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_hint_label, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_range_chip, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_hint_label, LV_OBJ_FLAG_HIDDEN);
    }
    uint32_t rng_col = view->oct_flash ? 0xFFAA00 : CH_ACCENT;
    if (view->oct_flash) {
        lv_label_set_text_fmt(s_range_label, "MIN = %u    MAX = %u",
                              (unsigned)view->oct_low,
                              (unsigned)view->oct_high);
    } else {
        char row[32];
        chord_ui_oct_row(row, sizeof(row), view);
        lv_label_set_text_fmt(s_range_label, "%s   %s C-HIGH = SET",
                              view->oct_zone_max ? "MAX" : "MIN", row);
    }
    lv_obj_set_style_text_color(s_range_label, lv_color_hex((int)rng_col), 0);
    lv_obj_set_style_border_color(s_range_chip, lv_color_hex((int)rng_col), 0);

    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}
