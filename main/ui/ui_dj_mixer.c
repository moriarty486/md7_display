/*
 * ui_dj_mixer.c — DJ Mixer mode placeholder page
 */
#include "ui_dj_mixer.h"

void dj_mixer_page_create(lv_obj_t *parent)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, "DJ Mixer");
    lv_obj_set_style_text_color(label, lv_color_hex(0x00FFCC), 0);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_14, 0);
    lv_obj_set_pos(label, 1, -3);  /* same as Drum Looper title */
}
