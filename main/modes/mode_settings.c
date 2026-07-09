/*
 * mode_settings.c — Settings mode (motor-driven menu navigation)
 * Extracted from synthesizer_app.c
 */
#include "mode_settings.h"
#include "state/synth_state.h"
#include "comm/motor_comm.h"
#include "comm/sound_comm.h"
#include "hw/board_led.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>

static const char *TAG = "SYNTH";

/* ── Settings navigation state ─────────────────── */
int    s_settings_cursor = 0;
static bool s_settings_editing = false;
bool   s_calibration_active = false;

static const char *s_settings_names[SETTINGS_ITEM_COUNT] = {
    "Bluetooth", "LED Bright", "Speaker Vol", "HP Volume", "Calibration"
};

/* ── UI labels (set by settings_page_create) ────── */
struct _lv_obj_t *s_settings_labels[SETTINGS_ITEM_COUNT] = { NULL };
struct _lv_obj_t *s_settings_title = NULL;

/* ── Settings values ────────────────────────────── */
static uint8_t s_speaker_vol  = 80;
static uint8_t s_hp_vol       = 60;
uint8_t s_setting_brightness  = 80;

/* ── Motor tracking ─────────────────────────────── */
static int s_last_m0_detent = -1;
static int s_last_m1_detent = -1;

/* ── Extern synth state (needed to save values) ── */
extern synth_state_t s_synth_state;

/* ═══════════════════════════════════════════════════
 *  Public API
 * ═══════════════════════════════════════════════════ */

void settings_page_create(lv_obj_t *parent)
{
    /* Title bar */
    s_settings_title = lv_label_create(parent);
    lv_label_set_text(s_settings_title, "DiskL:choose  DiskR:value  Fn:exit");
    lv_obj_set_style_text_color(s_settings_title, lv_color_hex(0x888888), 0);
    lv_obj_set_pos(s_settings_title, 4, 2);

    for (int i = 0; i < SETTINGS_ITEM_COUNT; i++) {
        s_settings_labels[i] = lv_label_create(parent);
        char buf[128];
        snprintf(buf, sizeof(buf), "  %s", s_settings_names[i]);
        lv_label_set_text(s_settings_labels[i], buf);
        lv_obj_set_style_text_color(s_settings_labels[i], lv_color_hex(0xAAAAAA), 0);
        lv_obj_set_pos(s_settings_labels[i], 4, 22 + i * 24);
    }
    /* Enable recolor on calibration label for yellow "C" */
    lv_label_set_recolor(s_settings_labels[4], true);
}

void settings_mode_enter(void)
{
    s_settings_cursor = 0;
    s_settings_editing = false;
    s_speaker_vol = s_synth_state.speaker_vol;
    s_hp_vol = s_synth_state.hp_vol;
    s_setting_brightness = s_synth_state.led_brightness;
    s_calibration_active = false;
    s_last_m0_detent = -1;
    s_last_m1_detent = -1;
    settings_refresh_ui();
}

bool settings_handle_fn_short_press(void)
{
    if (s_calibration_active) {
        /* Confirm calibration: save zero point */
        ESP_LOGW(TAG, "Calibration save: sending CMD_CALIBRATE_ZERO");
        s_calibration_active = false;
        motor_comm_calibrate_zero();
        vTaskDelay(pdMS_TO_TICKS(1000));
        /* Restore from table — called by caller after mode exit */
        return true;  /* consumed — don't exit settings, caller handles */
    }
    return false;  /* not consumed — exit settings */
}

void settings_handle_c_high(void)
{
    if (s_settings_cursor == 4 && !s_calibration_active) {
        s_calibration_active = true;
        motor_comm_set_mode(0, MOTOR_MODE_FREE_SPIN);
        motor_comm_set_mode(1, MOTOR_MODE_FREE_SPIN);
        ESP_LOGI(TAG, "Calibration: motors freed, set zero then Fn");
        settings_refresh_ui();
    }
}

bool settings_is_calibrating(void)
{
    return s_calibration_active;
}

uint8_t settings_get_speaker_vol(void) { return s_speaker_vol; }
uint8_t settings_get_hp_vol(void)     { return s_hp_vol; }

void settings_refresh_ui(void)
{
    /* Guard: only refresh if settings page is visible */
    if (!lvgl_port_lock(0)) return;

    for (int i = 0; i < SETTINGS_ITEM_COUNT; i++) {
        if (s_settings_labels[i] == NULL) continue;

        char val_buf[16];
        const char *val_str = "";

        switch (i) {
        case 0: val_str = "---"; break;
        case 1: snprintf(val_buf, sizeof(val_buf), "%d%%", s_setting_brightness); val_str = val_buf; break;
        case 2: snprintf(val_buf, sizeof(val_buf), "%d%%", s_speaker_vol); val_str = val_buf; break;
        case 3: snprintf(val_buf, sizeof(val_buf), "%d%%", s_hp_vol); val_str = val_buf; break;
        case 4: val_str = s_calibration_active ? "Rotate Disks to Set Zero, Press Fn to Save" : "#FFD700 C# key to start"; break;
        }

        lv_label_set_text_fmt(s_settings_labels[i],
                 "%c%s: %s",
                 (i == s_settings_cursor) ? '>' : ' ',
                 s_settings_names[i], val_str);

        if (i == s_settings_cursor) {
            lv_obj_set_style_text_color(s_settings_labels[i],
                lv_color_hex(0x00FF88), 0);
        } else {
            lv_obj_set_style_text_color(s_settings_labels[i],
                lv_color_hex(0xAAAAAA), 0);
        }
    }
    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}

void settings_update_notches(uint8_t m0_notch, uint8_t m1_notch)
{
    if (s_calibration_active) return;

    if (m0_notch != s_last_m0_detent) {
        s_last_m0_detent = m0_notch;
        s_settings_cursor = m0_notch;
        settings_refresh_ui();
    }
    if (m1_notch != s_last_m1_detent) {
        s_last_m1_detent = m1_notch;
        uint8_t new_val = m1_notch;
        if (new_val > 100) new_val = 100;
        switch (s_settings_cursor) {
        case 1: s_setting_brightness = new_val;
                led_strip_set_brightness(new_val);
                s_synth_state.led_brightness = new_val;
                ESP_LOGI(TAG, "LED brightness → %u%%", new_val);
                synth_state_save_hw_settings(&s_synth_state);
                break;
        case 2: s_speaker_vol = new_val;
                s_synth_state.speaker_vol = new_val;
                ESP_LOGI(TAG, "Speaker vol → %u%%", new_val);
                sound_comm_set_speaker_vol(new_val);
                synth_state_save_hw_settings(&s_synth_state);
                break;
        case 3: s_hp_vol = new_val;
                s_synth_state.hp_vol = new_val;
                ESP_LOGI(TAG, "HP vol → %u%%", new_val);
                sound_comm_set_hp_vol(new_val);
                synth_state_save_hw_settings(&s_synth_state);
                break;
        default: break;
        }
        settings_refresh_ui();
    }
}
