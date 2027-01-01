/*
 * ui_sfx.c — Sound FX browser UI (navigation-menu list style)
 *
 * 360 M0 slots (1 per degree): 258 real patches + reserved user slots.
 * Layout mirrors ui_mode_nav.c: title + hint on top, a right-hand info
 * column, and 7 rows where the selected one is highlighted teal.
 *
 * Three views share the layout (see ui_sfx.h):
 *   PATCH  — Free Play patch browser (user slots read "— reserved —")
 *   LOADER — Beat & Sampler FX loader (user slots show their WAV name
 *            or "— empty —"; right column shows the load actions)
 *   ASSIGN — Beat & Sampler assign picker (rows carry "◀ <key>"
 *            markers for the slot assigned to the key being edited)
 */
#include "ui_sfx.h"
#include "modes/mode_sfx.h"       /* SFX_NUM_FX / sfx_get_patch_name */
#include "core/pin_config_a.h"
#include "hw/lcd_nv3007.h"
#include "lvgl.h"
#include "esp_lvgl_port.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <stdio.h>
#include <string.h>

#define SFX_ROWS       5     /* 17 px header + 5 x 25 px = 142 px (2 + bar + 2) */
#define SFX_ROW_H      25
#define SFX_ROW_Y0     17    /* the page is full-bleed, so this is screen y */
#define SFX_ROW_W      428   /* whole screen width */
#define SFX_ROW_PAD    8     /* text inset inside a row */
/* Each row is two chips: a yellow one holding the "#240" slot number and a
 * green one holding the patch name.  The number chip is wide enough for any
 * 3-digit slot (Montserrat's digits are proportional, so "#240" is wider
 * than "#253") and its label clips instead of wrapping onto a hidden line. */
#define SFX_CHIP_Y     2     /* (25 row - 21 chip) / 2 */
#define SFX_CHIP_H     21
#define SFX_CHIP_PAD   4     /* row gutter left of the number chip */
#define SFX_NUM_W      44    /* yellow "#240" chip */
#define SFX_CHIP_GAP   4
#define SFX_NAME_CHIP_X (SFX_CHIP_PAD + SFX_NUM_W + SFX_CHIP_GAP)
#define SFX_ROW_FONT   (&lv_font_montserrat_20)

/* The window is rendered with one spare row above and below inside a
 * clipping container, so a selection change can slide the whole block by
 * one row instead of re-writing all seven rows in place. */
#define SFX_LIST_ROWS  (SFX_ROWS + 2)

/* Nav-menu palette (matches ui_mode_nav.c) */
#define C_ROW_BG       0x14161C   /* idle row background */
#define C_ROW_SEL_BG   0x123A2C   /* highlighted row background */
#define C_ROW_BORDER   0x2A2E38
#define C_ROW_SEL_BOR  0x00FFCC
#define C_TEXT_IDLE    0xAEB8C8   /* patch names: soft grey (unselected) */
#define C_TEXT_SEL     0x00FFCC   /* selected name: teal */
#define C_TEXT_DIM     0x6B7488   /* placeholders / out-of-range */
#define C_HINT         0x7FB3D5   /* soft blue header hint */

/* Row chips: yellow for the "#240" slot number, green for the patch name. */
#define C_CHIP_NUM_BG      0x2A2208
#define C_CHIP_NUM_BG_SEL  0x3E3208
#define C_CHIP_NUM_BOR     0xFFB300
#define C_CHIP_NUM_TXT     0xFFC94D
#define C_CHIP_NUM_BOR_SEL 0xFFD766
#define C_CHIP_NUM_TXT_SEL 0xFFE9A8
#define C_CHIP_NAME_BG     0x0A2118
#define C_CHIP_NAME_BG_SEL 0x0F3022
#define C_CHIP_NAME_BOR    0x28A37A
#define C_CHIP_NAME_BOR_SEL 0x00E5A0

/* User slots (Beat & Sampler file records: 258..359) */
#define SFX_USER_SLOTS (SFX_NUM_SLOTS - SFX_NUM_FX)

static lv_obj_t *s_list              = NULL;   /* clipping row container */
static lv_obj_t *s_sel_bar           = NULL;   /* fixed middle-row highlight */
static lv_obj_t *s_rows[SFX_LIST_ROWS]    = { NULL };
static lv_obj_t *s_num_chips[SFX_LIST_ROWS]  = { NULL };   /* yellow pill */
static lv_obj_t *s_name_chips[SFX_LIST_ROWS] = { NULL };   /* green pill */
static lv_obj_t *s_nums[SFX_LIST_ROWS]    = { NULL };   /* slot number */
static lv_obj_t *s_labels[SFX_LIST_ROWS]  = { NULL };   /* patch name */
static lv_obj_t *s_markers[SFX_LIST_ROWS] = { NULL };   /* "◀ C4" row suffix */
static int32_t   s_last_start        = -1;    /* window start last rendered */
static uint16_t  s_last_fx           = 0xFFFF; /* slot of the last full repaint */
static int64_t   s_last_fx_us        = 0;      /* when that repaint happened */
static lv_coord_t s_label_w          = -1;    /* applied row-label width */
static lv_coord_t s_name_chip_w      = -1;    /* applied name-chip width */
static uint8_t    s_vis_rows         = SFX_ROWS;  /* 5 when the action strip shows */
static uint16_t   s_cur_sel          = 0;         /* slot currently rendered */
static lv_obj_t *s_title_lbl = NULL;
static lv_obj_t *s_hint_lbl  = NULL;
static lv_obj_t *s_tune_name = NULL;   /* tune view only: file name */
static lv_obj_t *s_act[3]    = { NULL, NULL, NULL };  /* bottom action strip */

static sfx_view_t s_view = SFX_VIEW_PATCH;
static sfx_slot_name_fn   s_name_fn   = NULL;
static sfx_slot_marker_fn s_marker_fn = NULL;
static char s_act_text[3][32];
static lv_obj_t *s_tune_big  = NULL;   /* big active value (font 22)  */
static lv_obj_t *s_tune_unit = NULL;   /* parameter name (font 12)    */
static lv_obj_t *s_tune_both = NULL;   /* both values + status (12pt) */

/* WAV name of a user slot: NULL = not a user slot with a WAV bank. */
static const char *sfx_user_name(uint16_t slot)
{
    return s_name_fn ? s_name_fn(slot) : NULL;
}

/* Trim a name so it always fits the 116-px info column at font 12
 * (about 17 chars; ASCII only — the built font has no ellipsis glyph). */
static void sfx_trim(char *dst, size_t dstsz, const char *src)
{
    if (strlen(src) > 17) snprintf(dst, dstsz, "%.15s..", src);
    else                  snprintf(dst, dstsz, "%s", src);
}

/* Header hint: flush to the right edge, vertically centred on the title. */
static void sfx_place_hint(void)
{
    if (!s_hint_lbl || !s_title_lbl) return;
    lv_obj_align_to(s_hint_lbl, s_title_lbl, LV_ALIGN_OUT_RIGHT_MID, 0, 0);
    lv_obj_t *parent = lv_obj_get_parent(s_hint_lbl);
    if (!parent) return;
    lv_coord_t x = lv_obj_get_width(parent) - SFX_ROW_PAD - lv_obj_get_width(s_hint_lbl);
    lv_obj_set_x(s_hint_lbl, x);
}

static bool sfx_layout(void);   /* forward: keeps the row budget in sync */
static void sfx_refresh_locked(uint16_t fx_id);

/* Repaint the scrolling window centered on the selection (lock held).
 * Renders SFX_LIST_ROWS rows starting at (start - 1) so the block can be
 * slid by one row with the neighbours already drawn — see sfx_page_update. */
static int32_t sfx_render_window(uint16_t sel)
{
    uint16_t range_min = 0, range_max = SFX_NUM_SLOTS - 1;
    sfx_mode_get_slot_range(&range_min, &range_max);

    /* Always centre the selection: the highlight is the fixed middle bar, so
     * clamping the window at the list ends would leave the bar pointing at a
     * neighbour.  Rows outside the browse range simply render blank. */
    s_cur_sel = sel;
    int32_t start = (int32_t)sel - s_vis_rows / 2;

    /* Rows use the whole bar width; only the ASSIGN view needs a gutter for
     * its "◀ C4" suffix, which shrinks the green name chip. */
    lv_coord_t chip_w = SFX_ROW_W - SFX_NAME_CHIP_X - SFX_CHIP_PAD -
                        (s_view == SFX_VIEW_ASSIGN ? 52 : 0);
    if (chip_w != s_name_chip_w) {
        s_name_chip_w = chip_w;
        s_label_w = chip_w - 12;
        for (int i = 0; i < SFX_LIST_ROWS; i++) {
            if (s_name_chips[i]) lv_obj_set_width(s_name_chips[i], chip_w);
            if (s_labels[i])     lv_obj_set_width(s_labels[i], s_label_w);
        }
    }

    for (int i = 0; i < SFX_LIST_ROWS; i++) {
        int32_t slot = start - 1 + i;
        bool is_sel  = (slot == (int32_t)sel);

        /* Outside the browse range → blank row (loader hides < 258) */
        if (slot < (int32_t)range_min || slot > (int32_t)range_max) {
            lv_label_set_text(s_nums[i], "");
            lv_label_set_text(s_labels[i], "");
            lv_obj_add_flag(s_num_chips[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(s_name_chips[i], LV_OBJ_FLAG_HIDDEN);
            if (s_markers[i]) lv_label_set_text(s_markers[i], "");
            continue;
        }
        lv_obj_remove_flag(s_num_chips[i], LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_name_chips[i], LV_OBJ_FLAG_HIDDEN);

        /* Invalidate the whole row up front: the number chip and the name
         * label invalidate themselves as separate rectangles, which the
         * flush path then pushes as two SPI windows per row.  Marking the
         * row first makes those child areas merge into one. */
        lv_obj_invalidate(s_rows[i]);

        /* Number and name live in their own chips: amber for the slot id,
         * green for the patch name. */
        const char *name;
        bool placeholder = false;
        if (slot < 0 || slot >= (int32_t)SFX_NUM_SLOTS) {
            name = "-";
            placeholder = true;
        } else if (slot < (int32_t)SFX_NUM_FX) {
            name = sfx_get_patch_name((uint16_t)slot);   /* Juno / DX7 */
        } else if (s_view == SFX_VIEW_PATCH) {
            /* Free Play user slots read their name from the shared name
             * cache synced from Board C's load_info.json. */
            name = sfx_get_patch_name((uint16_t)slot);
        } else {
            const char *nm = sfx_user_name((uint16_t)slot);
            if (!nm)          { name = "- reserved -"; placeholder = true; }
            else if (nm[0])   { name = nm; }
            else              { name = "- empty -";    placeholder = true; }
        }

        char num[8];
        snprintf(num, sizeof(num), "#%ld", (long)slot);
        lv_label_set_text(s_nums[i], num);
        lv_label_set_text(s_labels[i], name);

        lv_obj_set_style_text_color(s_nums[i],
            lv_color_hex(is_sel ? C_CHIP_NUM_TXT_SEL : C_CHIP_NUM_TXT), 0);
        lv_obj_set_style_bg_color(s_num_chips[i],
            lv_color_hex(is_sel ? C_CHIP_NUM_BG_SEL : C_CHIP_NUM_BG), 0);
        lv_obj_set_style_border_color(s_num_chips[i],
            lv_color_hex(is_sel ? C_CHIP_NUM_BOR_SEL : C_CHIP_NUM_BOR), 0);
        /* The green name chip only marks the selection; unselected rows
         * show the name as plain text.  Opa are cleared instead of the
         * border width so the text never shifts by the border's 1 px. */
        lv_obj_set_style_bg_color(s_name_chips[i],
            lv_color_hex(is_sel ? C_CHIP_NAME_BG_SEL : C_CHIP_NAME_BG), 0);
        lv_obj_set_style_bg_opa(s_name_chips[i],
            is_sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_color(s_name_chips[i],
            lv_color_hex(is_sel ? C_CHIP_NAME_BOR_SEL : C_CHIP_NAME_BOR), 0);
        lv_obj_set_style_border_opa(s_name_chips[i],
            is_sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_text_color(s_labels[i],
            lv_color_hex(is_sel ? C_TEXT_SEL
                                : placeholder ? C_TEXT_DIM : C_TEXT_IDLE), 0);

        /* Assign view: mark the row holding the key's assigned slot */
        if (s_markers[i]) {
            const char *mk = (s_view == SFX_VIEW_ASSIGN && s_marker_fn)
                                 ? s_marker_fn((uint16_t)slot) : NULL;
            lv_label_set_text(s_markers[i], mk ? mk : "");
        }

        /* The highlight is the fixed middle bar; rows only carry text. */
        lv_obj_set_style_text_color(s_labels[i],
            lv_color_hex(is_sel ? C_TEXT_SEL : C_TEXT_IDLE), 0);
    }

    /* Action lines — line 1 is accent when the selection can take it */
    for (int a = 0; a < 3; a++) {
        if (!s_act[a]) continue;
        bool show = s_act_text[a][0] != '\0';
        if (show) lv_obj_remove_flag(s_act[a], LV_OBJ_FLAG_HIDDEN);
        else      lv_obj_add_flag(s_act[a], LV_OBJ_FLAG_HIDDEN);
        if (!show) continue;
        bool accent = (a == 0) &&
            (s_view == SFX_VIEW_ASSIGN ||
             (s_view == SFX_VIEW_LOADER && sfx_user_name(sel) != NULL));
        lv_obj_set_style_text_color(s_act[a],
            lv_color_hex(accent ? C_TEXT_SEL : C_TEXT_IDLE), 0);
    }

    return start;
}

/* The screen is split between the list and, when the current view has action
 * hints, a one-row strip at the bottom.  Both arrangements end exactly at
 * y = 142:  16 + 6 x 21  or  16 + 5 x 21 + 21.  Lock must be held. */
static bool sfx_layout(void)
{
    bool strip = false;
    for (int a = 0; a < 3; a++) {
        if (s_act_text[a][0]) strip = true;
    }
    uint8_t rows = (uint8_t)(strip ? SFX_ROWS - 1 : SFX_ROWS);
    if (rows == s_vis_rows && s_list) return false;

    s_vis_rows = rows;
    if (s_list)    lv_obj_set_height(s_list, rows * SFX_ROW_H);
    if (s_sel_bar) lv_obj_set_y(s_sel_bar, SFX_ROW_Y0 + (rows / 2) * SFX_ROW_H);
    for (int a = 0; a < 3; a++) {
        if (s_act[a])
            lv_obj_set_y(s_act[a], SFX_ROW_Y0 + rows * SFX_ROW_H
                                    + (SFX_ROW_H - 15) / 2);
    }
    if (s_list) lv_obj_set_y(s_list, SFX_ROW_Y0);
    return true;
}

void sfx_page_create(lv_obj_t *parent)
{
    /* Title — same position/style as nav / drum looper */
    /* Title geometry matches the Drum Looper page's title exactly
     * (16 pt, teal, at x=0/y=2) so the pages read the same. */
    s_title_lbl = lv_label_create(parent);
    lv_label_set_text(s_title_lbl, "Sound FX");
    lv_obj_set_style_text_color(s_title_lbl, lv_color_hex(0x00FFCC), 0);
    lv_obj_set_style_text_font(s_title_lbl, &lv_font_montserrat_16, 0);
    lv_obj_set_pos(s_title_lbl, 0, 2);

    s_hint_lbl = lv_label_create(parent);
    lv_label_set_text(s_hint_lbl, "M0 select  AUX2 exit");
    lv_obj_set_style_text_color(s_hint_lbl, lv_color_hex(C_HINT), 0);
    lv_obj_set_style_text_font(s_hint_lbl, &lv_font_montserrat_12, 0);
    sfx_place_hint();

    /* Pitch-tune view labels (shown only in SFX_VIEW_TUNE) */
    s_tune_big = lv_label_create(parent);
    lv_label_set_text(s_tune_big, "+0");
    lv_obj_set_style_text_color(s_tune_big, lv_color_hex(C_TEXT_SEL), 0);
    lv_obj_set_style_text_font(s_tune_big, &lv_font_montserrat_22, 0);
    lv_obj_set_pos(s_tune_big, 16, 20);
    lv_obj_add_flag(s_tune_big, LV_OBJ_FLAG_HIDDEN);

    s_tune_unit = lv_label_create(parent);
    lv_label_set_text(s_tune_unit, "SEMITONES");
    lv_obj_set_style_text_color(s_tune_unit, lv_color_hex(C_TEXT_IDLE), 0);
    lv_obj_set_style_text_font(s_tune_unit, &lv_font_montserrat_12, 0);
    lv_obj_set_pos(s_tune_unit, 18, 52);
    lv_obj_add_flag(s_tune_unit, LV_OBJ_FLAG_HIDDEN);

    /* File name of the tuned slot (browser list is hidden in this view) */
    s_tune_name = lv_label_create(parent);
    lv_label_set_text(s_tune_name, "");
    lv_obj_set_style_text_color(s_tune_name, lv_color_hex(0xCCCCCC), 0);
    lv_obj_set_style_text_font(s_tune_name, SFX_ROW_FONT, 0);
    lv_obj_set_pos(s_tune_name, 150, 22);
    lv_obj_set_width(s_tune_name, 270);
    lv_obj_set_height(s_tune_name, 24);
    lv_label_set_long_mode(s_tune_name, LV_LABEL_LONG_DOT);
    lv_obj_add_flag(s_tune_name, LV_OBJ_FLAG_HIDDEN);

    s_tune_both = lv_label_create(parent);
    lv_label_set_text(s_tune_both, "");
    lv_obj_set_style_text_color(s_tune_both, lv_color_hex(C_TEXT_DIM), 0);
    lv_obj_set_style_text_font(s_tune_both, &lv_font_montserrat_12, 0);
    lv_obj_set_pos(s_tune_both, 16, 72);
    lv_obj_add_flag(s_tune_both, LV_OBJ_FLAG_HIDDEN);

    /* Action hints sit on one strip under the list (per view; empty and
     * hidden in the PATCH view). */
    for (int a = 0; a < 3; a++) {
        s_act[a] = lv_label_create(parent);
        lv_label_set_text(s_act[a], "");
        lv_obj_set_style_text_color(s_act[a], lv_color_hex(C_TEXT_IDLE), 0);
        lv_obj_set_style_text_font(s_act[a], &lv_font_montserrat_12, 0);
        lv_obj_set_pos(s_act[a], 6 + a * 141, 121);
        lv_obj_set_width(s_act[a], 137);
        lv_obj_set_height(s_act[a], 15);
        lv_label_set_long_mode(s_act[a], LV_LABEL_LONG_DOT);
        lv_obj_add_flag(s_act[a], LV_OBJ_FLAG_HIDDEN);
    }

    /* Fixed highlight on the middle row: the list slides behind it, so the
     * teal bar never moves (classic picker look).  Created before the rows so
     * their text draws on top. */
    s_sel_bar = lv_obj_create(parent);
    lv_obj_set_size(s_sel_bar, SFX_ROW_W, SFX_ROW_H);
    lv_obj_set_pos(s_sel_bar, 0, SFX_ROW_Y0 + (SFX_ROWS / 2) * SFX_ROW_H);
    lv_obj_set_style_bg_color(s_sel_bar, lv_color_hex(C_ROW_SEL_BG), 0);
    lv_obj_set_style_bg_opa(s_sel_bar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_sel_bar, 1, 0);
    lv_obj_set_style_border_color(s_sel_bar, lv_color_hex(C_ROW_SEL_BOR), 0);
    lv_obj_set_style_outline_width(s_sel_bar, 0, 0);
    lv_obj_set_style_shadow_width(s_sel_bar, 0, 0);
    lv_obj_set_style_pad_all(s_sel_bar, 0, 0);
    lv_obj_set_style_radius(s_sel_bar, 4, 0);
    lv_obj_clear_flag(s_sel_bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(s_sel_bar, LV_OBJ_FLAG_CLICKABLE);

    /* Clipping container for the scrolling rows.  Only SFX_ROWS of them are
     * inside its box; the extra first/last rows sit just outside so a slide
     * has something to reveal. */
    s_list = lv_obj_create(parent);
    lv_obj_set_size(s_list, SFX_ROW_W, SFX_ROWS * SFX_ROW_H);
    lv_obj_set_pos(s_list, 0, SFX_ROW_Y0);
    lv_obj_set_style_bg_opa(s_list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_list, 0, 0);
    lv_obj_set_style_outline_width(s_list, 0, 0);
    lv_obj_set_style_shadow_width(s_list, 0, 0);
    lv_obj_set_style_pad_all(s_list, 0, 0);
    lv_obj_set_style_radius(s_list, 0, 0);
    lv_obj_clear_flag(s_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(s_list, LV_OBJ_FLAG_CLICKABLE);

    for (int i = 0; i < SFX_LIST_ROWS; i++) {
        s_rows[i] = lv_obj_create(s_list);
        lv_obj_set_size(s_rows[i], SFX_ROW_W, SFX_ROW_H);
        lv_obj_set_pos(s_rows[i], 0, (i - 1) * SFX_ROW_H);
        lv_obj_set_style_bg_opa(s_rows[i], LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(s_rows[i], 0, 0);
        lv_obj_set_style_outline_width(s_rows[i], 0, 0);
        lv_obj_set_style_shadow_width(s_rows[i], 0, 0);
        lv_obj_set_style_pad_all(s_rows[i], 0, 0);
        lv_obj_set_style_radius(s_rows[i], 0, 0);
        lv_obj_clear_flag(s_rows[i], LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scrollbar_mode(s_rows[i], LV_SCROLLBAR_MODE_OFF);

        /* Yellow chip carrying the "#240" slot number.  Fixed width so the
         * green name chips line up across rows. */
        s_num_chips[i] = lv_obj_create(s_rows[i]);
        lv_obj_set_size(s_num_chips[i], SFX_NUM_W, SFX_CHIP_H);
        lv_obj_set_pos(s_num_chips[i], SFX_CHIP_PAD, SFX_CHIP_Y);
        lv_obj_set_style_bg_color(s_num_chips[i], lv_color_hex(C_CHIP_NUM_BG), 0);
        lv_obj_set_style_bg_opa(s_num_chips[i], LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(s_num_chips[i], 1, 0);
        lv_obj_set_style_border_color(s_num_chips[i],
                                      lv_color_hex(C_CHIP_NUM_BOR), 0);
        lv_obj_set_style_radius(s_num_chips[i], 5, 0);
        lv_obj_set_style_pad_all(s_num_chips[i], 0, 0);
        lv_obj_clear_flag(s_num_chips[i], LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(s_num_chips[i], LV_OBJ_FLAG_CLICKABLE);

        s_nums[i] = lv_label_create(s_num_chips[i]);
        lv_label_set_text(s_nums[i], "");
        lv_obj_set_style_text_color(s_nums[i], lv_color_hex(C_CHIP_NUM_TXT), 0);
        lv_obj_set_style_text_font(s_nums[i], &lv_font_montserrat_16, 0);
        lv_obj_set_width(s_nums[i], SFX_NUM_W);
        lv_obj_set_height(s_nums[i], 18);
        lv_label_set_long_mode(s_nums[i], LV_LABEL_LONG_CLIP);
        lv_obj_set_style_text_align(s_nums[i], LV_TEXT_ALIGN_CENTER, 0);
        /* +1: montserrat's glyph ink sits high in its line box */
        lv_obj_align(s_nums[i], LV_ALIGN_CENTER, 0, 1);

        /* Green chip carrying the patch name */
        s_name_chips[i] = lv_obj_create(s_rows[i]);
        lv_obj_set_size(s_name_chips[i],
                        SFX_ROW_W - SFX_NAME_CHIP_X - SFX_CHIP_PAD,
                        SFX_CHIP_H);
        lv_obj_set_pos(s_name_chips[i], SFX_NAME_CHIP_X, SFX_CHIP_Y);
        lv_obj_set_style_bg_color(s_name_chips[i], lv_color_hex(C_CHIP_NAME_BG), 0);
        lv_obj_set_style_bg_opa(s_name_chips[i], LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(s_name_chips[i], 1, 0);
        lv_obj_set_style_border_color(s_name_chips[i],
                                      lv_color_hex(C_CHIP_NAME_BOR), 0);
        lv_obj_set_style_radius(s_name_chips[i], 5, 0);
        lv_obj_set_style_pad_all(s_name_chips[i], 0, 0);
        lv_obj_clear_flag(s_name_chips[i], LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(s_name_chips[i], LV_OBJ_FLAG_CLICKABLE);

        s_labels[i] = lv_label_create(s_name_chips[i]);
        lv_label_set_text(s_labels[i], "-");
        lv_obj_set_style_text_color(s_labels[i], lv_color_hex(C_TEXT_IDLE), 0);
        /* 16 pt = 18 px line; the chip's content box (21 - 2 borders) is
         * 19 px, so the text can never be clipped vertically. */
        lv_obj_set_style_text_font(s_labels[i], &lv_font_montserrat_16, 0);
        lv_obj_set_width(s_labels[i], SFX_ROW_W - SFX_NAME_CHIP_X
                                      - SFX_CHIP_PAD - 12);
        lv_obj_set_height(s_labels[i], 18);   /* one line — DOT clips */
        lv_label_set_long_mode(s_labels[i], LV_LABEL_LONG_DOT);
        lv_obj_align(s_labels[i], LV_ALIGN_LEFT_MID, 6, 1);

        s_markers[i] = lv_label_create(s_rows[i]);
        lv_label_set_text(s_markers[i], "");
        lv_obj_set_style_text_color(s_markers[i], lv_color_hex(C_TEXT_IDLE), 0);
        lv_obj_set_style_text_font(s_markers[i], &lv_font_montserrat_12, 0);
        lv_obj_align(s_markers[i], LV_ALIGN_RIGHT_MID, -SFX_ROW_PAD, 0);
    }

}

static void sfx_rows_set_hidden(bool hidden)
{
    for (int i = 0; i < SFX_LIST_ROWS; i++) {
        if (!s_rows[i]) continue;
        if (hidden) lv_obj_add_flag(s_rows[i], LV_OBJ_FLAG_HIDDEN);
        else        lv_obj_remove_flag(s_rows[i], LV_OBJ_FLAG_HIDDEN);
    }
}

void sfx_page_set_view(sfx_view_t view, const char *title, const char *hint)
{
    s_view = view;
    s_last_fx = 0xFFFF;          /* rows/markers changed → always repaint */
    if (!lvgl_port_lock(0)) return;
    if (s_title_lbl)
        lv_label_set_text(s_title_lbl, title ? title : "Sound FX");
    if (s_hint_lbl) {
        lv_label_set_text(s_hint_lbl, hint ? hint : "M0 select  AUX2 exit");
        /* Text change alters the label width — re-place it. */
        sfx_place_hint();
    }
    /* Pitch-tune variant: hide the list rows, show the value labels */
    bool tune = (view == SFX_VIEW_TUNE);
    sfx_rows_set_hidden(tune);
    if (s_tune_name) {
        if (tune) lv_obj_remove_flag(s_tune_name, LV_OBJ_FLAG_HIDDEN);
        else      lv_obj_add_flag(s_tune_name, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_tune_big) {
        if (tune) lv_obj_remove_flag(s_tune_big, LV_OBJ_FLAG_HIDDEN);
        else      lv_obj_add_flag(s_tune_big, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_tune_unit) {
        if (tune) lv_obj_remove_flag(s_tune_unit, LV_OBJ_FLAG_HIDDEN);
        else      lv_obj_add_flag(s_tune_unit, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_tune_both) {
        if (tune) lv_obj_remove_flag(s_tune_both, LV_OBJ_FLAG_HIDDEN);
        else      lv_obj_add_flag(s_tune_both, LV_OBJ_FLAG_HIDDEN);
    }
    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}

void sfx_page_set_hint(const char *hint)
{
    if (!lvgl_port_lock(0)) return;
    if (s_hint_lbl) {
        lv_label_set_text(s_hint_lbl, hint ? hint : "M0 select  AUX2 exit");
        sfx_place_hint();
    }
    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}

void sfx_page_set_actions(const char *a1, const char *a2, const char *a3)
{
    const char *src[3] = { a1, a2, a3 };
    if (!lvgl_port_lock(0)) return;
    for (int a = 0; a < 3; a++) {
        if (src[a]) {
            strncpy(s_act_text[a], src[a], sizeof(s_act_text[a]) - 1);
            s_act_text[a][sizeof(s_act_text[a]) - 1] = '\0';
            if (s_act[a]) lv_label_set_text(s_act[a], s_act_text[a]);
        } else {
            s_act_text[a][0] = '\0';
        }
    }
    if (sfx_layout()) {
        sfx_refresh_locked(s_cur_sel);
        lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    }
    lvgl_port_unlock();
}

void sfx_page_set_hooks(sfx_slot_name_fn name_fn, sfx_slot_marker_fn marker_fn)
{
    s_name_fn   = name_fn;
    s_marker_fn = marker_fn;
    s_last_fx   = 0xFFFF;        /* name/marker sources changed → repaint */
}

/* Repaint the window for the current selection (lock held). */
static void sfx_refresh_locked(uint16_t fx_id)
{
    s_last_start = sfx_render_window(fx_id);
    s_last_fx = fx_id;
    s_last_fx_us = esp_timer_get_time();
}

void sfx_page_update(uint16_t fx_id, const char *name)
{
    (void)name;   /* names are fetched fresh from the slot table */
    if (s_view == SFX_VIEW_TUNE) return;   /* tune view owns the labels */
    if (!lvgl_port_lock(0)) return;

    bool relayout = sfx_layout();   /* row budget first, then the window */
    /* A repaint of this page costs ~70 ms on the panel (14 chips + 14
     * labels), so swallow repeat updates for the slot that is already on
     * screen — the AUX2 exit, the disc's settle frame and the mode's poll
     * all re-post the same selection within a few ms of each other.  Later
     * updates (a names sync, a different slot) still paint. */
    if (!relayout && fx_id == s_last_fx &&
        (esp_timer_get_time() - s_last_fx_us) < 250000) {
        lvgl_port_unlock();
        return;
    }
    sfx_refresh_locked(fx_id);

    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}

void sfx_page_set_tune(uint16_t slot, const char *name, int8_t semi,
                       int8_t cents, bool fine_active, bool have_values)
{
    if (!lvgl_port_lock(0)) return;
    if (s_tune_big) {
        char buf[16];
        if (fine_active) snprintf(buf, sizeof(buf), "%+dc", (int)cents);
        else             snprintf(buf, sizeof(buf), "%+d", (int)semi);
        lv_label_set_text(s_tune_big, buf);
    }
    if (s_tune_unit) {
        lv_label_set_text(s_tune_unit,
                          fine_active ? "FINE CENTS" : "SEMITONES");
    }
    if (s_tune_both) {
        char buf[56];
        snprintf(buf, sizeof(buf), "#%u   SEMI %+d   FINE %+dc%s",
                 (unsigned)slot, (int)semi, (int)cents,
                 have_values ? "" : "   (READING..)");
        lv_label_set_text(s_tune_both, buf);
    }
    if (s_tune_name) {
        char cat[44];
        if (name && name[0]) sfx_trim(cat, sizeof(cat), name);
        else                 snprintf(cat, sizeof(cat), "NO FILE");
        lv_label_set_text(s_tune_name, cat);
        lv_obj_remove_flag(s_tune_name, LV_OBJ_FLAG_HIDDEN);
    }
    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}
