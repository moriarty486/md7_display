/*
 * mode_settings.c — Settings mode (motor-driven menu navigation)
 * Extracted from synthesizer_app.c
 */
#include "mode_settings.h"
#include "mode_diag.h"
#include "mode_fw_page.h"
#include "midi_clock.h"
#include "state/synth_state.h"
#include "comm/motor_comm.h"
#include "comm/sound_comm.h"
#include "hw/board_led.h"
#include "hw/lcd_nv3007.h"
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

/* Row labels.  Mic Gain is NOT here — the USB MIC page (Beat & Sampler →
 * loader → AUX3) owns the input-gain knob (same persisted value). */
static const char *s_settings_names[SETTINGS_ITEM_COUNT] = {
    "USB-Audio", "Dual Out", "LED Bright", "Disc Notch Zero", "Diagnostics",
    "Firmware", "MIDI Clock"
};

/* Row order — the indices are also used by board_led.c (cursor 0 lights the
 * C# key, cursor 2 shows the brightness, cursor 3 marks calibration). */
enum {
    SET_ROW_USB_AUDIO = 0,
    SET_ROW_DUAL_OUT,
    SET_ROW_LED,
    SET_ROW_CALIBRATION,
    SET_ROW_DIAGNOSTICS,
    SET_ROW_FIRMWARE,
    SET_ROW_MIDI_CLOCK
};

/* ── UI objects (set by settings_page_create) ────── */
struct _lv_obj_t *s_settings_labels[SETTINGS_ITEM_COUNT] = { NULL };  /* name labels */
struct _lv_obj_t *s_settings_title = NULL;

/* ── Layout — like the Fn overlay (ui_mode_nav.c), but on an 18 px pitch with the 16 px font so that seven fit above the
 * caption (the layout pass is still to come). ── */
#define SET_ROW_H    18
#define SET_ROW_Y0   0
#define SET_ROW_X    4
#define SET_ROW_W    (LCD_H_RES - 8)
#define SET_FONT     (&lv_font_montserrat_16)
#define SET_HINT_FONT (&lv_font_montserrat_14)
#define SET_HINT_Y   126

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
    /* Caption line under the list — the settings page has no title bar: five
     * large rows are the page, and this line says what the buttons do. */
    s_settings_status = lv_label_create(parent);
    lv_label_set_text(s_settings_status, "AUX1 = act, M1 = adjust");
    lv_obj_set_style_text_color(s_settings_status, lv_color_hex(C_TEXT_IDLE), 0);
    lv_obj_set_style_text_font(s_settings_status, SET_HINT_FONT, 0);
    lv_obj_set_style_text_align(s_settings_status, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(s_settings_status, SET_ROW_W);
    lv_obj_set_pos(s_settings_status, SET_ROW_X, SET_HINT_Y);
    s_settings_title = s_settings_status;   /* no separate title any more */

    for (int i = 0; i < SETTINGS_ITEM_COUNT; i++) {
        s_settings_bars[i] = lv_obj_create(parent);
        lv_obj_set_size(s_settings_bars[i], SET_ROW_W, SET_ROW_H);
        lv_obj_set_pos(s_settings_bars[i], SET_ROW_X, SET_ROW_Y0 + i * SET_ROW_H);
        lv_obj_set_style_bg_color(s_settings_bars[i], lv_color_hex(C_ROW_BG), 0);
        lv_obj_set_style_bg_opa(s_settings_bars[i], LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(s_settings_bars[i], 1, 0);
        lv_obj_set_style_border_color(s_settings_bars[i], lv_color_hex(C_ROW_BORDER), 0);
        lv_obj_set_style_pad_all(s_settings_bars[i], 0, 0);
        lv_obj_set_style_radius(s_settings_bars[i], 4, 0);
        lv_obj_clear_flag(s_settings_bars[i], LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scrollbar_mode(s_settings_bars[i], LV_SCROLLBAR_MODE_OFF);

        /* Name (left inside the bar) — the label box is 24 px tall like the
         * font's line box, so LEFT_MID lets it overhang into the leading the
         * way the nav rows do. */
        s_settings_labels[i] = lv_label_create(s_settings_bars[i]);
        lv_label_set_text(s_settings_labels[i], s_settings_names[i]);
        lv_obj_set_style_text_color(s_settings_labels[i], lv_color_hex(C_TEXT_IDLE), 0);
        lv_obj_set_style_text_font(s_settings_labels[i], SET_FONT, 0);
        lv_obj_align(s_settings_labels[i], LV_ALIGN_LEFT_MID, 8, 0);

        /* Value (right inside the bar) */
        s_settings_vals[i] = lv_label_create(s_settings_bars[i]);
        lv_label_set_text(s_settings_vals[i], " ");
        lv_obj_set_style_text_color(s_settings_vals[i], lv_color_hex(C_TEXT_IDLE), 0);
        lv_obj_set_style_text_font(s_settings_vals[i], SET_FONT, 0);
        lv_obj_align(s_settings_vals[i], LV_ALIGN_RIGHT_MID, -8, 0);
    }
}

/* ── M1 ↔ value ───────────────────────────────────
 * M1 is a 101-detent absolute knob, so a value row reads its position
 * directly.  When the cursor lands on a value row the disc is snapped to that
 * value first, otherwise the first notch would jump the setting to wherever
 * the disc happened to be parked — and the notches the disc crosses while it
 * travels have to be ignored, or the snap would rewrite the value. */
#define SET_M1_SETTLE_US     900000   /* ignore M1 while it is travelling */
#define SET_M1_SNAP_DELAY_US 1300000  /* after the enter sequence's 1 s park */
/* Entering Settings parks both discs on their home notch.  Every notch they
 * cross on the way would otherwise be applied — which is how the LED
 * brightness got written to 0 % on entry — so nothing is accepted until the
 * park and the following M1 snap have both finished. */
#define SET_ENTER_GUARD_US   (SET_M1_SNAP_DELAY_US + SET_M1_SETTLE_US)

static bool    s_m1_snap_pending  = false;
static int64_t s_m1_snap_at_us    = 0;
static int64_t s_m1_settle_us     = 0;   /* M1 only: it is being snapped */
static int64_t s_entry_guard_us   = 0;   /* both discs: mode entry park */

static bool settings_row_is_knob(int row)
{
    return row == SET_ROW_LED;
}

static uint8_t settings_row_value(int row)
{
    switch (row) {
    case SET_ROW_LED: return s_setting_brightness;
    default:          return 0;
    }
}

static void settings_snap_m1(void)
{
    if (!settings_row_is_knob(s_settings_cursor)) return;
    /* 101 detents over the full turn: notch N sits at N * 360 centidegrees. */
    motor_comm_set_angle(1, (uint16_t)((uint32_t)settings_row_value(s_settings_cursor) *
                                       360u));
    s_m1_settle_us = esp_timer_get_time() + SET_M1_SETTLE_US;
}

void settings_mode_enter(void)
{
    s_settings_cursor = 0;
    s_settings_editing = false;
    s_setting_brightness = s_synth_state.led_brightness;
    s_calibration_active = false;
    s_last_m0_detent = -1;
    s_last_m1_detent = -1;
    /* The mode-entry sequence parks both discs a second from now, so the snap
     * onto the first row's value is deferred past that. */
    s_m1_snap_pending = true;
    s_m1_snap_at_us   = esp_timer_get_time() + SET_M1_SNAP_DELAY_US;
    s_m1_settle_us    = s_m1_snap_at_us + SET_M1_SETTLE_US;
    s_entry_guard_us  = s_m1_settle_us;
    settings_refresh_ui();
}

/* Disc notch zero-point calibration: both discs go free so the zero can be
 * set by hand, then Fn saves it. */
static void settings_enter_calibration(void)
{
    if (s_calibration_active) return;
    s_calibration_active = true;
    s_m1_snap_pending    = false;
    motor_comm_set_mode(0, MOTOR_MODE_FREE_SPIN);
    motor_comm_set_mode(1, MOTOR_MODE_FREE_SPIN);
    ESP_LOGI(TAG, "Disc zero: motors freed, set zero then Fn");
    settings_refresh_ui();
}

/* USB-audio boot mode for Board C (USB *audio* host, not the USB-MIDI role
 * the MIDI / USB page owns — the two are separate transports). */
static void settings_toggle_usb_audio(void)
{
    s_synth_state.usb_audio_enabled = !s_synth_state.usb_audio_enabled;
    synthesizer_app_save_hw_deferred();
    synthesizer_app_save_hw_flush();   /* a switch commits immediately */
    sound_comm_set_usb_audio(s_synth_state.usb_audio_enabled);
    ESP_LOGI(TAG, "USB-Audio -> %s; Board C reboot requested",
             s_synth_state.usb_audio_enabled ? "ON" : "OFF");
    settings_refresh_ui();
}

/* Speaker + headphones together.  Board C keeps the speaker amp enabled
 * while the jack is in and drives OUT2 alongside OUT1; OFF restores the
 * exclusive speaker-or-headphone behaviour. */
static void settings_toggle_dual_out(void)
{
    s_synth_state.dual_out_enabled = !s_synth_state.dual_out_enabled;
    synthesizer_app_save_hw_deferred();
    synthesizer_app_save_hw_flush();   /* a switch commits immediately */
    sound_comm_set_dual_out(s_synth_state.dual_out_enabled);
    ESP_LOGI(TAG, "Dual Out -> %s",
             s_synth_state.dual_out_enabled ? "ON" : "OFF");
    settings_refresh_ui();
}

/* AUX1 is the one action button for this page: it acts on the highlighted row
 * (toggle a switch, open a sub-page) so the UX matches every other mode, where
 * AUX1 enters or acts and the discs adjust. */
void settings_handle_aux1(void)
{
    if (s_calibration_active) return;          /* Fn confirms instead */
    switch (s_settings_cursor) {
    case SET_ROW_USB_AUDIO:   settings_toggle_usb_audio();   break;
    case SET_ROW_DUAL_OUT:    settings_toggle_dual_out();    break;
    case SET_ROW_CALIBRATION: settings_enter_calibration();  break;
    case SET_ROW_DIAGNOSTICS: diag_mode_enter();             break;
    case SET_ROW_FIRMWARE:    fw_page_open();                break;
    case SET_ROW_MIDI_CLOCK:
        midi_clock_cycle(1);
        settings_refresh_ui();
        break;
    default: break;   /* LED Bright is adjusted with M1 */
    }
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
    /* Kept as an alias — AUX1 is the documented way in (C-high is still the
     * factory-diag harness's key). */
    if (s_settings_cursor == SET_ROW_CALIBRATION) settings_enter_calibration();
}

void settings_handle_c_sharp(void)
{
    /* Aliases for the highlighted row; AUX1 does the same thing. */
    if (s_calibration_active) return;
    if (s_settings_cursor == SET_ROW_DIAGNOSTICS) { diag_mode_enter(); return; }
    if (s_settings_cursor == SET_ROW_FIRMWARE)    { fw_page_open();    return; }
    if (s_settings_cursor == SET_ROW_USB_AUDIO)   settings_toggle_usb_audio();
    if (s_settings_cursor == SET_ROW_DUAL_OUT)    settings_toggle_dual_out();
    if (s_settings_cursor == SET_ROW_MIDI_CLOCK) {
        midi_clock_cycle(1);
        settings_refresh_ui();
    }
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
        case SET_ROW_USB_AUDIO:
            val_str = s_synth_state.usb_audio_enabled ? "ON" : "OFF";
            break;
        case SET_ROW_DUAL_OUT:
            val_str = s_synth_state.dual_out_enabled ? "ON" : "OFF";
            break;
        case SET_ROW_LED:
            snprintf(val_buf, sizeof(val_buf), "%u%%",
                     (unsigned)s_setting_brightness);
            val_str = val_buf;
            break;
        case SET_ROW_CALIBRATION:
            val_str = s_calibration_active ? "saving…" : "AUX1";
            break;
        case SET_ROW_DIAGNOSTICS:
        case SET_ROW_FIRMWARE:
            val_str = "AUX1";
            break;
        case SET_ROW_MIDI_CLOCK:
            val_str = midi_clock_label();
            break;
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
        if (i == SET_ROW_CALIBRATION && s_calibration_active) {
            val_col = C_AMBER;
            lv_obj_set_style_border_color(s_settings_bars[i], lv_color_hex(C_AMBER), 0);
        }
        lv_obj_set_style_text_color(s_settings_vals[i], lv_color_hex((int)val_col), 0);
    }

    /* Caption under the list */
    if (s_settings_status) {
        lv_label_set_text(s_settings_status,
                          s_calibration_active
                          ? "rotate discs to zero, Fn saves"
                          : "AUX1 = act, M1 = adjust");
        lv_obj_set_style_text_color(s_settings_status,
                                    lv_color_hex(s_calibration_active ? C_AMBER : C_TEXT_IDLE), 0);
    }

    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}

void settings_value_changed(bool led)
{
    settings_refresh_ui();
    if (led && synthesizer_app_get_mode() == SYNTH_MODE_SETTINGS &&
        !s_calibration_active && !diag_mode_is_active()) {
        settings_snap_m1();
    }
}

void settings_update_notches(uint8_t m0_notch, uint8_t m1_notch)
{
    /* The factory diagnostics overlay owns both motors while it is open. */
    if (diag_mode_is_active()) {
        diag_update_notches(m0_notch, m1_notch);
        return;
    }

    if (s_calibration_active) return;

    int64_t now = esp_timer_get_time();

    /* Deferred snap onto the first row's value (see settings_mode_enter). */
    if (s_m1_snap_pending && now >= s_m1_snap_at_us) {
        s_m1_snap_pending = false;
        settings_snap_m1();
    }

    /* Still inside the entry guard: track the discs but change nothing. */
    if (now < s_entry_guard_us) {
        s_last_m0_detent = m0_notch;
        s_last_m1_detent = m1_notch;
        return;
    }

    if (m0_notch != s_last_m0_detent) {
        s_last_m0_detent = m0_notch;
        if (m0_notch < SETTINGS_ITEM_COUNT) s_settings_cursor = m0_notch;
        settings_snap_m1();       /* land the value knob on this row's value */
        settings_refresh_ui();
    }
    if (m1_notch != s_last_m1_detent) {
        /* Ignore the notches the disc crosses while it is being snapped, but
         * do NOT re-baseline yet: Board B only reports a notch when it
         * changes, so if we swallowed the final frame the resting value would
         * never be applied.  Leaving the baseline stale means the settled
         * notch is picked up on the first pass after the guard expires. */
        if (now < s_m1_settle_us) return;
        s_last_m1_detent = m1_notch;

        uint8_t new_val = m1_notch;
        if (new_val > 100) new_val = 100;
        switch (s_settings_cursor) {
        case SET_ROW_LED:
            s_setting_brightness = new_val;
            led_strip_set_brightness(new_val);
            s_synth_state.led_brightness = new_val;
            ESP_LOGI(TAG, "LED brightness → %u%%", new_val);
            synthesizer_app_save_hw_deferred();
            break;
        default:
            break;
        }
        settings_refresh_ui();
    }
}
