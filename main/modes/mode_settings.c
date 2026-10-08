/*
 * mode_settings.c — Settings mode (motor-driven menu navigation)
 * Extracted from synthesizer_app.c
 */
#include "mode_settings.h"
#include "mode_diag.h"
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
    "Bluetooth", "USB-Audio", "LED Bright", "Calibration", "Diagnostics"
};

/* ── UI objects (set by settings_page_create) ────── */
struct _lv_obj_t *s_settings_labels[SETTINGS_ITEM_COUNT] = { NULL };  /* name labels */
struct _lv_obj_t *s_settings_title = NULL;

/* ── Nav-style row bars (matches ui_mode_nav.c) ── */
#define SET_ROW_H    15
#define SET_ROW_Y0   14
#define SET_ROW_W    200

#define C_ROW_BG       0x14161C
#define C_ROW_SEL_BG   0x123A2C
#define C_ROW_BORDER   0x2A2E38
#define C_ROW_SEL_BOR  0x00FFCC
#define C_TEXT_IDLE    0x7A7F8C
#define C_TEXT_SEL     0x00FFCC
#define C_AMBER        0xFFD700

static lv_obj_t *s_settings_bars[SETTINGS_ITEM_COUNT] = { NULL };
static lv_obj_t *s_settings_vals[SETTINGS_ITEM_COUNT] = { NULL };
static lv_obj_t *s_settings_status = NULL;

/* ── Settings values ────────────────────────────── */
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
    /* Title — same position/style as Mode Nav / Drum Looper */
    s_settings_title = lv_label_create(parent);
    lv_label_set_text(s_settings_title, "Settings");
    lv_obj_set_style_text_color(s_settings_title, lv_color_hex(C_TEXT_SEL), 0);
    lv_obj_set_style_text_font(s_settings_title, &lv_font_montserrat_14, 0);
    lv_obj_set_pos(s_settings_title, 1, -3);

    /* Status line — right side, same spot as nav hint */
    s_settings_status = lv_label_create(parent);
    lv_label_set_text(s_settings_status, "M0 select · M1 adjust");
    lv_obj_set_style_text_color(s_settings_status, lv_color_hex(C_TEXT_IDLE), 0);
    lv_obj_set_style_text_font(s_settings_status, &lv_font_montserrat_14, 0);
    lv_obj_set_pos(s_settings_status, 110, -3);

    for (int i = 0; i < SETTINGS_ITEM_COUNT; i++) {
        s_settings_bars[i] = lv_obj_create(parent);
        lv_obj_set_size(s_settings_bars[i], SET_ROW_W, SET_ROW_H);
        lv_obj_set_pos(s_settings_bars[i], 4, SET_ROW_Y0 + i * SET_ROW_H);
        lv_obj_set_style_bg_color(s_settings_bars[i], lv_color_hex(C_ROW_BG), 0);
        lv_obj_set_style_bg_opa(s_settings_bars[i], LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(s_settings_bars[i], 1, 0);
        lv_obj_set_style_border_color(s_settings_bars[i], lv_color_hex(C_ROW_BORDER), 0);
        lv_obj_set_style_pad_all(s_settings_bars[i], 0, 0);
        lv_obj_set_style_radius(s_settings_bars[i], 4, 0);
        lv_obj_clear_flag(s_settings_bars[i], LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scrollbar_mode(s_settings_bars[i], LV_SCROLLBAR_MODE_OFF);

        /* Name (left inside bar) */
        s_settings_labels[i] = lv_label_create(s_settings_bars[i]);
        lv_label_set_text(s_settings_labels[i], s_settings_names[i]);
        lv_obj_set_style_text_color(s_settings_labels[i], lv_color_hex(C_TEXT_IDLE), 0);
        lv_obj_set_style_text_font(s_settings_labels[i], &lv_font_montserrat_14, 0);
        lv_obj_align(s_settings_labels[i], LV_ALIGN_LEFT_MID, 8, 0);

        /* Value (right inside bar) */
        s_settings_vals[i] = lv_label_create(s_settings_bars[i]);
        lv_label_set_text(s_settings_vals[i], " ");
        lv_obj_set_style_text_color(s_settings_vals[i], lv_color_hex(C_TEXT_IDLE), 0);
        lv_obj_set_style_text_font(s_settings_vals[i], &lv_font_montserrat_14, 0);
        lv_obj_align(s_settings_vals[i], LV_ALIGN_RIGHT_MID, -8, 0);
    }
}

void settings_mode_enter(void)
{
    s_settings_cursor = 0;
    s_settings_editing = false;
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
    if (s_settings_cursor == 3 && !s_calibration_active) {
        s_calibration_active = true;
        motor_comm_set_mode(0, MOTOR_MODE_FREE_SPIN);
        motor_comm_set_mode(1, MOTOR_MODE_FREE_SPIN);
        ESP_LOGI(TAG, "Calibration: motors freed, set zero then Fn");
        settings_refresh_ui();
    }
}

void settings_handle_c_sharp(void)
{
    /* Diagnostics row: C# opens the factory self-test page. */
    if (s_settings_cursor == 4 && !s_calibration_active) {
        diag_mode_enter();
        return;
    }

    if (s_settings_cursor != 1 || s_calibration_active) return;

    s_synth_state.usb_audio_enabled = !s_synth_state.usb_audio_enabled;
    synth_state_save_hw_settings(&s_synth_state);
    sound_comm_set_usb_audio(s_synth_state.usb_audio_enabled);
    ESP_LOGI(TAG, "USB-Audio -> %s; Board C reboot requested",
             s_synth_state.usb_audio_enabled ? "ON" : "OFF");
    settings_refresh_ui();
}

bool settings_is_calibrating(void)
{
    return s_calibration_active;
}

void settings_refresh_ui(void)
{
    /* Guard: only refresh if settings page is visible */
    if (!lvgl_port_lock(0)) return;

    for (int i = 0; i < SETTINGS_ITEM_COUNT; i++) {
        if (s_settings_labels[i] == NULL || s_settings_bars[i] == NULL) continue;

        bool sel = (i == s_settings_cursor);

        char val_buf[16];
        const char *val_str = "";
        switch (i) {
        case 0: val_str = "Beacon"; break;
        case 1: val_str = s_synth_state.usb_audio_enabled ? "ON" : "OFF"; break;
        case 2: snprintf(val_buf, sizeof(val_buf), "%d%%", s_setting_brightness); val_str = val_buf; break;
        case 3: val_str = s_calibration_active ? "set zero" : "C-high"; break;
        case 4: val_str = "C# enter"; break;
        }
        lv_label_set_text(s_settings_vals[i], val_str);

        /* Bar colours — same palette as mode nav */
        lv_obj_set_style_bg_color(s_settings_bars[i],
                                  lv_color_hex(sel ? C_ROW_SEL_BG : C_ROW_BG), 0);
        lv_obj_set_style_border_color(s_settings_bars[i],
                                      lv_color_hex(sel ? C_ROW_SEL_BOR : C_ROW_BORDER), 0);
        lv_obj_set_style_text_color(s_settings_labels[i],
                                    lv_color_hex(sel ? C_TEXT_SEL : C_TEXT_IDLE), 0);

        /* Calibration row: amber accents while active */
        uint32_t val_col = sel ? C_TEXT_SEL : C_TEXT_IDLE;
        if (i == 3 && s_calibration_active) {
            val_col = C_AMBER;
            lv_obj_set_style_border_color(s_settings_bars[i], lv_color_hex(C_AMBER), 0);
        }
        lv_obj_set_style_text_color(s_settings_vals[i], lv_color_hex((int)val_col), 0);
    }

    /* Status line */
    if (s_settings_status) {
        lv_label_set_text(s_settings_status,
                          s_calibration_active
                          ? "rotate disks · Fn save"
                                  : (s_settings_cursor == 1
                                      ? "C# toggle · Board C reboots"
                                      : (s_settings_cursor == 4
                                          ? "C# opens factory diag"
                                          : "M0 select · M1 adjust")));
        lv_obj_set_style_text_color(s_settings_status,
                                    lv_color_hex(s_calibration_active ? C_AMBER : C_TEXT_IDLE), 0);
    }

    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}

void settings_update_notches(uint8_t m0_notch, uint8_t m1_notch)
{
    /* The factory diagnostics overlay owns both motors while it is open. */
    if (diag_mode_is_active()) {
        diag_update_notches(m0_notch, m1_notch);
        return;
    }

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
        case 2: s_setting_brightness = new_val;
                led_strip_set_brightness(new_val);
                s_synth_state.led_brightness = new_val;
                ESP_LOGI(TAG, "LED brightness → %u%%", new_val);
                synth_state_save_hw_settings(&s_synth_state);
                break;
        default: break;
        }
        settings_refresh_ui();
    }
}
