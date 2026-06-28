/*
 * ui_sequencer.c — Drum Sequencer LVGL page (8-step × 4-voice grid)
 */
#include "ui_sequencer.h"
#include "modes/mode_looper.h"
#include "core/pin_config_a.h"
#include "hw/lcd_nv3007.h"
#include "lvgl.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include <stdio.h>

static lv_obj_t *s_title     = NULL;
static lv_obj_t *s_step_labels[8] = { NULL };
static lv_obj_t *s_info      = NULL;
static lv_obj_t *s_status    = NULL;

void sequencer_page_create(lv_obj_t *parent)
{
    /* Title */
    s_title = lv_label_create(parent);
    lv_label_set_text(s_title, "Drum Sequencer");
    lv_obj_set_style_text_color(s_title, lv_color_hex(0x888888), 0);
    lv_obj_set_pos(s_title, 4, 2);

    /* 8 step labels in a row */
    for (int i = 0; i < 8; i++) {
        s_step_labels[i] = lv_label_create(parent);
        lv_label_set_text(s_step_labels[i], "----");
        lv_obj_set_style_text_color(s_step_labels[i], lv_color_hex(0xAAAAAA), 0);
        lv_obj_set_pos(s_step_labels[i], 4 + i * 52, 22);
    }

    /* Info line: current step + BPM */
    s_info = lv_label_create(parent);
    lv_label_set_text(s_info, "Step:0  BPM:120");
    lv_obj_set_style_text_color(s_info, lv_color_hex(0x00FF88), 0);
    lv_obj_set_pos(s_info, 4, 48);

    /* Status line */
    s_status = lv_label_create(parent);
    lv_label_set_text(s_status, "STOP  AUX1:toggle  AUX3:play");
    lv_obj_set_style_text_color(s_status, lv_color_hex(0x8888FF), 0);
    lv_obj_set_pos(s_status, 4, 66);
}

void sequencer_page_refresh(void)
{
    if (!lvgl_port_lock(0)) return;

    /* Build step display strings */
    for (int i = 0; i < 8; i++) {
        if (s_step_labels[i]) {
            uint8_t bits = looper_get_step(i);
            char buf[16];
            /* K=Kick, S=Snare, H=CHH, O=OHH */
            snprintf(buf, sizeof(buf), "%c%c%c%c",
                     (bits & 0x01) ? 'K' : '-',
                     (bits & 0x02) ? 'S' : '-',
                     (bits & 0x04) ? 'H' : '-',
                     (bits & 0x08) ? 'O' : '-');
            lv_label_set_text(s_step_labels[i], buf);
        }
    }

    /* Highlight current step */
    if (s_info) {
        char buf[48];
        /* Need access to current step/voice from looper state */
        snprintf(buf, sizeof(buf), "Step:%d  BPM:%d",
                 /* step and voice accessed via extern */ 0,
                 looper_get_bpm());
        lv_label_set_text(s_info, buf);
    }

    if (s_status) {
        lv_label_set_text(s_status,
                          looper_is_playing() ? "▶ PLAY   AUX3:stop" : "▪ STOP   AUX3:play");
    }

    lvgl_port_unlock();
}
