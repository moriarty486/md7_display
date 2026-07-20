/*
 * ui_sfx.c — Sound FX browser UI
 */
#include "ui_sfx.h"
#include "core/pin_config_a.h"
#include "hw/lcd_nv3007.h"
#include "lvgl.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include <stdio.h>

static lv_obj_t *s_sfx_title = NULL;
static lv_obj_t *s_sfx_name  = NULL;
static lv_obj_t *s_sfx_index = NULL;

void sfx_page_create(lv_obj_t *parent)
{
    /* Title — same position/style as Drum Looper */
    s_sfx_title = lv_label_create(parent);
    lv_label_set_text(s_sfx_title, "Sound FX");
    lv_obj_set_style_text_color(s_sfx_title, lv_color_hex(0x00FFCC), 0);
    lv_obj_set_style_text_font(s_sfx_title, &lv_font_montserrat_14, 0);
    lv_obj_set_pos(s_sfx_title, 1, -3);

    /* FX name — large, centered */
    s_sfx_name = lv_label_create(parent);
    lv_obj_set_style_text_color(s_sfx_name, lv_color_hex(0x00FF88), 0);
    lv_obj_set_pos(s_sfx_name, 4, 24);
    lv_obj_set_width(s_sfx_name, LCD_H_RES - 8);
    lv_label_set_long_mode(s_sfx_name, LV_LABEL_LONG_SCROLL_CIRCULAR);

    /* Index display */
    s_sfx_index = lv_label_create(parent);
    lv_obj_set_style_text_color(s_sfx_index, lv_color_hex(0x8888FF), 0);
    lv_obj_set_pos(s_sfx_index, 4, LCD_V_RES - 18);
}

void sfx_page_update(uint16_t fx_id, const char *name)
{
    if (!lvgl_port_lock(0)) return;

    if (s_sfx_name) {
        lv_label_set_text(s_sfx_name, name);
    }
    if (s_sfx_index) {
        char buf[48];
        const char *cat = (fx_id < 128) ? "Juno" :
                          (fx_id < 256) ? "DX7"  :
                          (fx_id == 256) ? "Piano" : "Default";
        snprintf(buf, sizeof(buf), "#%d/%d  [%s]  AUX2:exit", fx_id, 257, cat);
        lv_label_set_text(s_sfx_index, buf);
    }

    lvgl_port_unlock();
}
