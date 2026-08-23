/*
 * ui_sfx.c — Sound FX browser UI (navigation-menu list style)
 *
 * 360 M0 slots (1 per degree): 258 real patches + reserved user slots.
 * Layout mirrors ui_mode_nav.c: title + hint on top, a right-hand info
 * column, and 7 rows where the selected one is highlighted teal.
 */
#include "ui_sfx.h"
#include "modes/mode_sfx.h"       /* SFX_NUM_FX / sfx_get_patch_name */
#include "core/pin_config_a.h"
#include "hw/lcd_nv3007.h"
#include "lvgl.h"
#include "esp_lvgl_port.h"
#include <stdio.h>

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

static lv_obj_t *s_rows[SFX_ROWS]   = { NULL };
static lv_obj_t *s_labels[SFX_ROWS] = { NULL };
static lv_obj_t *s_slot_big = NULL;   /* "#132" big number */
static lv_obj_t *s_slot_cat = NULL;   /* category + slot count line */

static const char *sfx_slot_category(uint16_t slot)
{
    if (slot < 128)       return "Juno";
    if (slot < 256)       return "DX7";
    if (slot == 256)      return "Piano";
    if (slot < SFX_NUM_FX) return "Default";
    return "Reserved";
}

/* Repaint the 7-row window centered on the selection (lock held). */
static void sfx_render_window(uint16_t sel)
{
    int32_t start = (int32_t)sel - SFX_ROWS / 2;
    if (start < 0) start = 0;
    if (start > (int32_t)SFX_NUM_SLOTS - SFX_ROWS)
        start = (int32_t)SFX_NUM_SLOTS - SFX_ROWS;

    for (int i = 0; i < SFX_ROWS; i++) {
        int32_t slot = start + i;
        bool is_sel  = (slot == (int32_t)sel);

        char buf[44];
        if (slot < (int32_t)SFX_NUM_FX) {
            snprintf(buf, sizeof(buf), "%ld  %s", (long)slot,
                     sfx_get_patch_name((uint16_t)slot));
        }
        else {
            snprintf(buf, sizeof(buf), "%ld  — reserved —", (long)slot);
        }
        lv_label_set_text(s_labels[i], buf);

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
    if (s_slot_cat) {
        char cat[32];
        snprintf(cat, sizeof(cat), "%s · %u/359",
                 sfx_slot_category(sel), (unsigned)sel);
        lv_label_set_text(s_slot_cat, cat);
    }
}

void sfx_page_create(lv_obj_t *parent)
{
    /* Title — same position/style as nav / drum looper */
    lv_obj_t *title = lv_label_create(parent);
    lv_label_set_text(title, "Sound FX");
    lv_obj_set_style_text_color(title, lv_color_hex(C_TEXT_SEL), 0);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_14, 0);
    lv_obj_set_pos(title, 1, -3);

    lv_obj_t *hint = lv_label_create(parent);
    lv_label_set_text(hint, "M0 select · AUX2 exit");
    lv_obj_set_style_text_color(hint, lv_color_hex(C_TEXT_IDLE), 0);
    lv_obj_set_style_text_font(hint, &lv_font_montserrat_14, 0);
    lv_obj_set_pos(hint, 110, -3);

    /* Right-hand info column (mirrors nav's volume display) */
    lv_obj_t *slot_title = lv_label_create(parent);
    lv_label_set_text(slot_title, "SLOT");
    lv_obj_set_style_text_color(slot_title, lv_color_hex(C_TEXT_IDLE), 0);
    lv_obj_set_style_text_font(slot_title, &lv_font_montserrat_14, 0);
    lv_obj_set_pos(slot_title, 330, -3);

    s_slot_big = lv_label_create(parent);
    lv_label_set_text(s_slot_big, "#0");
    lv_obj_set_style_text_color(s_slot_big, lv_color_hex(C_TEXT_SEL), 0);
    lv_obj_set_style_text_font(s_slot_big, &lv_font_montserrat_14, 0);
    lv_obj_set_pos(s_slot_big, 310, 16);

    s_slot_cat = lv_label_create(parent);
    lv_label_set_text(s_slot_cat, "Juno · 0/359");
    lv_obj_set_style_text_color(s_slot_cat, lv_color_hex(0xCCCCCC), 0);
    lv_obj_set_style_text_font(s_slot_cat, &lv_font_montserrat_14, 0);
    lv_obj_set_pos(s_slot_cat, 310, 40);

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
        lv_label_set_text(s_labels[i], "—");
        lv_obj_set_style_text_color(s_labels[i], lv_color_hex(C_TEXT_IDLE), 0);
        lv_obj_set_style_text_font(s_labels[i], &lv_font_montserrat_14, 0);
        lv_obj_set_width(s_labels[i], SFX_ROW_W - 16);
        lv_label_set_long_mode(s_labels[i], LV_LABEL_LONG_DOT);
        lv_obj_align(s_labels[i], LV_ALIGN_LEFT_MID, 8, 0);
    }
}

void sfx_page_update(uint16_t fx_id, const char *name)
{
    (void)name;   /* names are fetched fresh from the slot table */
    if (!lvgl_port_lock(0)) return;

    sfx_render_window(fx_id);

    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}
