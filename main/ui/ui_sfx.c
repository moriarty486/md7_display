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
#include <stdio.h>
#include <string.h>

#define SFX_ROWS       7
#define SFX_ROW_H      18
#define SFX_ROW_Y0     16
#define SFX_ROW_W      300   /* 70% of the 428px screen; slot column at x=310 */

/* Nav-menu palette (matches ui_mode_nav.c) */
#define C_ROW_BG       0x14161C   /* idle row background */
#define C_ROW_SEL_BG   0x123A2C   /* highlighted row background */
#define C_ROW_BORDER   0x2A2E38
#define C_ROW_SEL_BOR  0x00FFCC
#define C_TEXT_IDLE    0x7A7F8C
#define C_TEXT_SEL     0x00FFCC
#define C_TEXT_DIM     0x42506A

/* User slots (Beat & Sampler file records: 258..359) */
#define SFX_USER_SLOTS (SFX_NUM_SLOTS - SFX_NUM_FX)

static lv_obj_t *s_rows[SFX_ROWS]    = { NULL };
static lv_obj_t *s_labels[SFX_ROWS]  = { NULL };
static lv_obj_t *s_markers[SFX_ROWS] = { NULL };   /* "◀ C4" row suffix */
static lv_obj_t *s_title_lbl = NULL;
static lv_obj_t *s_hint_lbl  = NULL;
static lv_obj_t *s_slot_title = NULL;  /* "SLOT" tag (PATCH view only) */
static lv_obj_t *s_slot_big  = NULL;   /* "#132" big number */
static lv_obj_t *s_slot_cat  = NULL;   /* status line (per view) */
static lv_obj_t *s_slot_sub  = NULL;   /* dim sub line (per view) */
static lv_obj_t *s_act[3]    = { NULL, NULL, NULL };  /* action lines */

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

static const char *sfx_slot_category(uint16_t slot)
{
    if (slot < 128)       return "Juno";
    if (slot < 256)       return "DX7";
    if (slot == 256)      return "Piano";
    if (slot < SFX_NUM_FX) return "Default";
    return "User";
}

/* Repaint the 7-row window centered on the selection (lock held). */
static void sfx_render_window(uint16_t sel)
{
    uint16_t range_min = 0, range_max = SFX_NUM_SLOTS - 1;
    sfx_mode_get_slot_range(&range_min, &range_max);

    int32_t start = (int32_t)sel - SFX_ROWS / 2;
    if (start < 0) start = 0;
    if (start > (int32_t)SFX_NUM_SLOTS - SFX_ROWS)
        start = (int32_t)SFX_NUM_SLOTS - SFX_ROWS;
    /* Keep the window inside the active browse range (loader: 258+) */
    if (start < (int32_t)range_min) start = (int32_t)range_min;
    if (start > (int32_t)range_max - (SFX_ROWS - 1))
        start = (int32_t)range_max - (SFX_ROWS - 1);

    for (int i = 0; i < SFX_ROWS; i++) {
        int32_t slot = start + i;
        bool is_sel  = (slot == (int32_t)sel);

        /* Outside the browse range → blank row (loader hides < 258) */
        if (slot < (int32_t)range_min || slot > (int32_t)range_max) {
            lv_label_set_text(s_labels[i], "");
            if (s_markers[i]) lv_label_set_text(s_markers[i], "");
            lv_obj_set_style_bg_color(s_rows[i], lv_color_hex(C_ROW_BG), 0);
            lv_obj_set_style_border_color(s_rows[i],
                                          lv_color_hex(C_ROW_BORDER), 0);
            continue;
        }

        char buf[64];
        if (slot < (int32_t)SFX_NUM_FX) {
            snprintf(buf, sizeof(buf), "%ld  %s", (long)slot,
                     sfx_get_patch_name((uint16_t)slot));
        } else if (s_view == SFX_VIEW_PATCH) {
            /* Free Play user slots read their name from the shared
             * name cache synced from Board C's load_info.json. */
            snprintf(buf, sizeof(buf), "%ld  %s", (long)slot,
                     sfx_get_patch_name((uint16_t)slot));
        } else {
            const char *nm = sfx_user_name((uint16_t)slot);
            if (!nm) {
                snprintf(buf, sizeof(buf), "%ld  - reserved -", (long)slot);
            } else if (nm[0]) {
                snprintf(buf, sizeof(buf), "%ld  %s", (long)slot, nm);
            } else {
                snprintf(buf, sizeof(buf), "%ld  - empty -", (long)slot);
            }
        }
        lv_label_set_text(s_labels[i], buf);

        /* Assign view: mark the row holding the key's assigned slot */
        if (s_markers[i]) {
            const char *mk = (s_view == SFX_VIEW_ASSIGN && s_marker_fn)
                                 ? s_marker_fn((uint16_t)slot) : NULL;
            lv_label_set_text(s_markers[i], mk ? mk : "");
        }

        lv_obj_set_style_bg_color(s_rows[i],
            lv_color_hex(is_sel ? C_ROW_SEL_BG : C_ROW_BG), 0);
        lv_obj_set_style_border_color(s_rows[i],
            lv_color_hex(is_sel ? C_ROW_SEL_BOR : C_ROW_BORDER), 0);
        lv_obj_set_style_text_color(s_labels[i],
            lv_color_hex(is_sel ? C_TEXT_SEL : C_TEXT_IDLE), 0);
    }

    if (s_slot_big) {
        char big[12];
        snprintf(big, sizeof(big), "#%u", (unsigned)sel);
        lv_label_set_text(s_slot_big, big);
    }

    /* Right column — status line per view.  In the LOADER view the left
     * rows already show the selected slot's name and kind, so those two
     * right-column lines are hidden there (they only duplicated the list). */
    bool hide_slot_lines = (s_view == SFX_VIEW_LOADER);
    if (s_slot_cat) {
        char cat[44];
        const char *nm = sfx_user_name(sel);
        switch (s_view) {
        case SFX_VIEW_LOADER:
        case SFX_VIEW_ASSIGN:
            if (sel < SFX_NUM_FX) {
                sfx_trim(cat, sizeof(cat), sfx_get_patch_name(sel));
            } else if (nm && nm[0]) {
                sfx_trim(cat, sizeof(cat), nm);
            } else if (nm) {
                snprintf(cat, sizeof(cat), "EMPTY");
            } else {
                snprintf(cat, sizeof(cat), "-");
            }
            break;
        default:
            snprintf(cat, sizeof(cat), "%s - %u/359",
                     sfx_slot_category(sel), (unsigned)sel);
            break;
        }
        lv_label_set_text(s_slot_cat, cat);
        if (hide_slot_lines) lv_obj_add_flag(s_slot_cat, LV_OBJ_FLAG_HIDDEN);
        else                 lv_obj_remove_flag(s_slot_cat, LV_OBJ_FLAG_HIDDEN);
    }

    /* Dim sub line — slot kind in the slot views */
    if (s_slot_sub) {
        const char *sub = "";
        if (s_view == SFX_VIEW_LOADER || s_view == SFX_VIEW_ASSIGN) {
            if (sel < SFX_NUM_FX)
                sub = "PATCH";
            else if (sel < SFX_NUM_FX + SFX_USER_SLOTS)
                sub = "USER SLOT";
            else
                sub = "NO BANK";
        }
        lv_label_set_text(s_slot_sub, sub);
        if (hide_slot_lines) lv_obj_add_flag(s_slot_sub, LV_OBJ_FLAG_HIDDEN);
        else                 lv_obj_remove_flag(s_slot_sub, LV_OBJ_FLAG_HIDDEN);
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
}

void sfx_page_create(lv_obj_t *parent)
{
    /* Title — same position/style as nav / drum looper */
    s_title_lbl = lv_label_create(parent);
    lv_label_set_text(s_title_lbl, "Sound FX");
    lv_obj_set_style_text_color(s_title_lbl, lv_color_hex(C_TEXT_SEL), 0);
    lv_obj_set_style_text_font(s_title_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_pos(s_title_lbl, 1, -3);

    s_hint_lbl = lv_label_create(parent);
    lv_label_set_text(s_hint_lbl, "M0 select  AUX2 exit");
    lv_obj_set_style_text_color(s_hint_lbl, lv_color_hex(C_TEXT_IDLE), 0);
    lv_obj_set_style_text_font(s_hint_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_pos(s_hint_lbl, 110, -3);

    /* Right-hand info column (mirrors nav's volume display) */
    s_slot_title = lv_label_create(parent);
    lv_label_set_text(s_slot_title, "SLOT");
    lv_obj_set_style_text_color(s_slot_title, lv_color_hex(C_TEXT_IDLE), 0);
    lv_obj_set_style_text_font(s_slot_title, &lv_font_montserrat_14, 0);
    lv_obj_set_pos(s_slot_title, 330, -3);

    s_slot_big = lv_label_create(parent);
    lv_label_set_text(s_slot_big, "#0");
    lv_obj_set_style_text_color(s_slot_big, lv_color_hex(C_TEXT_SEL), 0);
    lv_obj_set_style_text_font(s_slot_big, &lv_font_montserrat_14, 0);
    lv_obj_set_pos(s_slot_big, 310, 12);

    s_slot_cat = lv_label_create(parent);
    lv_label_set_text(s_slot_cat, "Juno - 0/359");
    lv_obj_set_style_text_color(s_slot_cat, lv_color_hex(0xCCCCCC), 0);
    lv_obj_set_style_text_font(s_slot_cat, &lv_font_montserrat_12, 0);
    lv_obj_set_pos(s_slot_cat, 310, 32);
    lv_obj_set_width(s_slot_cat, 116);
    lv_obj_set_height(s_slot_cat, 16);   /* ONE line — DOT clips, no wrap */
    lv_label_set_long_mode(s_slot_cat, LV_LABEL_LONG_DOT);

    s_slot_sub = lv_label_create(parent);
    lv_label_set_text(s_slot_sub, "");
    lv_obj_set_style_text_color(s_slot_sub, lv_color_hex(C_TEXT_DIM), 0);
    lv_obj_set_style_text_font(s_slot_sub, &lv_font_montserrat_12, 0);
    lv_obj_set_pos(s_slot_sub, 310, 50);
    lv_obj_set_width(s_slot_sub, 116);
    lv_label_set_long_mode(s_slot_sub, LV_LABEL_LONG_DOT);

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

    s_tune_both = lv_label_create(parent);
    lv_label_set_text(s_tune_both, "");
    lv_obj_set_style_text_color(s_tune_both, lv_color_hex(C_TEXT_DIM), 0);
    lv_obj_set_style_text_font(s_tune_both, &lv_font_montserrat_12, 0);
    lv_obj_set_pos(s_tune_both, 16, 72);
    lv_obj_add_flag(s_tune_both, LV_OBJ_FLAG_HIDDEN);

    /* Right-column action lines (per view; hidden in PATCH view) */
    for (int a = 0; a < 3; a++) {
        s_act[a] = lv_label_create(parent);
        lv_label_set_text(s_act[a], "");
        lv_obj_set_style_text_color(s_act[a], lv_color_hex(C_TEXT_IDLE), 0);
        lv_obj_set_style_text_font(s_act[a], &lv_font_montserrat_12, 0);
        lv_obj_set_pos(s_act[a], 306, 72 + a * 17);
        lv_obj_set_width(s_act[a], 120);
        lv_label_set_long_mode(s_act[a], LV_LABEL_LONG_DOT);
        lv_obj_add_flag(s_act[a], LV_OBJ_FLAG_HIDDEN);
    }

    for (int i = 0; i < SFX_ROWS; i++) {
        s_rows[i] = lv_obj_create(parent);
        lv_obj_set_size(s_rows[i], SFX_ROW_W, SFX_ROW_H);
        lv_obj_set_pos(s_rows[i], 4, SFX_ROW_Y0 + i * SFX_ROW_H);
        lv_obj_set_style_bg_color(s_rows[i], lv_color_hex(C_ROW_BG), 0);
        lv_obj_set_style_bg_opa(s_rows[i], LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(s_rows[i], 1, 0);
        lv_obj_set_style_border_color(s_rows[i], lv_color_hex(C_ROW_BORDER), 0);
        lv_obj_set_style_pad_all(s_rows[i], 0, 0);
        lv_obj_set_style_radius(s_rows[i], 4, 0);
        lv_obj_clear_flag(s_rows[i], LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scrollbar_mode(s_rows[i], LV_SCROLLBAR_MODE_OFF);

        s_labels[i] = lv_label_create(s_rows[i]);
        lv_label_set_text(s_labels[i], "-");
        lv_obj_set_style_text_color(s_labels[i], lv_color_hex(C_TEXT_IDLE), 0);
        lv_obj_set_style_text_font(s_labels[i], &lv_font_montserrat_14, 0);
        lv_obj_set_width(s_labels[i], SFX_ROW_W - 70);
        lv_obj_set_height(s_labels[i], 16);   /* single line — DOT clips */
        lv_label_set_long_mode(s_labels[i], LV_LABEL_LONG_DOT);
        lv_obj_align(s_labels[i], LV_ALIGN_LEFT_MID, 8, 0);

        s_markers[i] = lv_label_create(s_rows[i]);
        lv_label_set_text(s_markers[i], "");
        lv_obj_set_style_text_color(s_markers[i], lv_color_hex(C_TEXT_IDLE), 0);
        lv_obj_set_style_text_font(s_markers[i], &lv_font_montserrat_12, 0);
        lv_obj_align(s_markers[i], LV_ALIGN_RIGHT_MID, -8, 0);
    }
}

static void sfx_rows_set_hidden(bool hidden)
{
    for (int i = 0; i < SFX_ROWS; i++) {
        if (!s_rows[i]) continue;
        if (hidden) lv_obj_add_flag(s_rows[i], LV_OBJ_FLAG_HIDDEN);
        else        lv_obj_remove_flag(s_rows[i], LV_OBJ_FLAG_HIDDEN);
    }
}

void sfx_page_set_view(sfx_view_t view, const char *title, const char *hint)
{
    s_view = view;
    if (!lvgl_port_lock(0)) return;
    if (s_title_lbl)
        lv_label_set_text(s_title_lbl, title ? title : "Sound FX");
    if (s_hint_lbl) {
        lv_label_set_text(s_hint_lbl, hint ? hint : "M0 select  AUX2 exit");
        lv_obj_set_x(s_hint_lbl, view == SFX_VIEW_PATCH ? 110 : 150);
    }
    /* The "SLOT" tag only fits beside the short PATCH-view hint — the
     * Beat & Sampler views use the long hint and the big "#" instead. */
    if (s_slot_title) {
        if (view == SFX_VIEW_PATCH) lv_obj_remove_flag(s_slot_title, LV_OBJ_FLAG_HIDDEN);
        else                        lv_obj_add_flag(s_slot_title, LV_OBJ_FLAG_HIDDEN);
    }
    /* Pitch-tune variant: hide the list rows, show the value labels */
    bool tune = (view == SFX_VIEW_TUNE);
    sfx_rows_set_hidden(tune);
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
    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}

void sfx_page_set_hooks(sfx_slot_name_fn name_fn, sfx_slot_marker_fn marker_fn)
{
    s_name_fn   = name_fn;
    s_marker_fn = marker_fn;
}

void sfx_page_update(uint16_t fx_id, const char *name)
{
    (void)name;   /* names are fetched fresh from the slot table */
    if (s_view == SFX_VIEW_TUNE) return;   /* tune view owns the labels */
    if (!lvgl_port_lock(0)) return;

    sfx_render_window(fx_id);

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
        char buf[48];
        snprintf(buf, sizeof(buf), "SEMI %+d   FINE %+dc%s", (int)semi,
                 (int)cents, have_values ? "" : "   (READING..)");
        lv_label_set_text(s_tune_both, buf);
    }
    if (s_slot_big) {
        char big[12];
        snprintf(big, sizeof(big), "#%u", (unsigned)slot);
        lv_label_set_text(s_slot_big, big);
    }
    if (s_slot_cat) {
        char cat[44];
        if (name && name[0]) sfx_trim(cat, sizeof(cat), name);
        else                 snprintf(cat, sizeof(cat), "NO FILE");
        lv_label_set_text(s_slot_cat, cat);
        lv_obj_remove_flag(s_slot_cat, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_slot_sub) lv_obj_add_flag(s_slot_sub, LV_OBJ_FLAG_HIDDEN);
    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}
