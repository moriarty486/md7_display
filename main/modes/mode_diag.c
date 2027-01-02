/*
 * mode_diag.c — Factory diagnostics page (Settings → Diagnostics)
 *
 * Self-test sequence for a factory/production check:
 *   1. Keys      — all 12 piano keys register
 *   2. Buttons   — Fn, C-High, AUX1..AUX3 register
 *   3. Screen    — solid R/G/B/W/K patterns (dead pixels, backlight)
 *   4. WS2812    — LED strip R/G/B/W/chase/off patterns
 *   5. USB       — Board A USB-CDC console + Board C USB-audio state
 *   6. ES8388    — codec register readback via Board C (CMD_DIAG_CODEC)
 *   7. Speaker   — 880 Hz test tone via Board C (CMD_DIAG_TONE)
 *   8. Motors    — MT6701 magnet health + spin test via Board B
 *                  (CMD_DIAG_MOTOR + existing mode/velocity commands)
 *   9. Motor drive — per-phase winding response (CMD_DIAG_MOTOR_DRIVE)
 *  10. SD card   — read/write/verify speed via Board C (CMD_DIAG_SD)
 *
 * (Board build ids live on their own Settings page, not in this self-test.)
 *
 * Controls: M0 selects a step, M1 advances / runs the selected test,
 * hold AUX2 (~1.5 s) to leave the page.
 */
#include "esp_attr.h"
#include "mode_diag.h"
#include "mode_settings.h"
#include "core/synthesizer_app.h"
#include "comm/motor_comm.h"
#include "comm/sound_comm.h"
#include "hw/board_led.h"
#include "driver/usb_serial_jtag.h"
#include "hw/power_in_midi.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <math.h>

static const char *TAG = "DIAG";

/* ── Geometry / palette (matches mode_settings.c) ── */
#define DIAG_W            428
#define DIAG_H            142
#define DIAG_BODY_Y       16
#define DIAG_FOOT_Y       124

#define C_BOX_BG       0x14161C
#define C_BOX_SEEN     0x123A2C
#define C_BOX_DOWN     0x1A5C46
#define C_BORDER       0x2A2E38
#define C_CYAN         0x00FFCC
#define C_IDLE         0x7A7F8C
#define C_AMBER        0xFFD700
#define C_GREEN        0x33E066
#define C_RED          0xFF5555

#define DIAG_KEY_COUNT    12
#define DIAG_BTN_COUNT    5

/* Exit gesture: hold AUX2 this long. */
#define DIAG_EXIT_HOLD_MS 1500
/* Motor self-test motion. */
#define DIAG_SPIN_MS      1500
#define DIAG_SPIN_CDEG_S  9000   /* 90°/s, restores the step detent after */
#define DIAG_SPIN_MIN_DEG 20.0f  /* spin-test pass threshold per motor    */
/* Codec readback retries. */
#define DIAG_CODEC_RETRY_MS 1200
#define DIAG_CODEC_MAX_TRIES 4
#define DIAG_TONE_MS      1200
#define DIAG_TONE_TIMEOUT_MS 12000
#define DIAG_TONE_FREQ_HZ 880
/* Motor electrical test (Board B parks its FOC loops — slower than a readback) */
#define DIAG_ELEC_TIMEOUT_MS 5000
#define DIAG_ELEC_MAX_TRIES  2
#define DIAG_DRIVE_MIN_MRAD   80     /* displacement floor for a live phase */
#define DIAG_DRIVE_MAX_RATIO  16     /* tenths: max/min must stay < 1.6  */
/* SD card speed test (Board C writes/reads/deletes a test file) */
#define DIAG_SD_TIMEOUT_MS  10000
#define DIAG_SD_SIZE_KB     1024
#define DIAG_SD_WR_MIN_KBPS 200      /* Class-10-ish floor for 4-bit SDMMC */
#define DIAG_SD_RD_MIN_KBPS 200

/* ── State ──────────────────────────────────────── */
static bool     s_diag_active = false;
static diag_step_t s_step = DIAG_STEP_KEYS;

static uint32_t s_last_motor_cfg_ms = 0;
/* While the host harness drives a run the physical knobs must not page the
 * UI around (the motor spin test moves the M0 knob by design). */
static volatile bool s_harness_run = false;

/* Keys / buttons */
static bool s_key_seen[DIAG_KEY_COUNT];
static bool s_key_down[DIAG_KEY_COUNT];
static bool s_btn_seen[DIAG_BTN_COUNT];
static bool s_btn_down[DIAG_BTN_COUNT];

/* Screen / RGB */
static uint8_t s_colour_idx = 0;
static uint8_t s_rgb_idx = 0;

/* Codec — pending/ok are polled cross-task by the host harness. */
static volatile bool     s_codec_pending = false;
static uint8_t  s_codec_tries = 0;
static uint32_t s_codec_last_tx_ms = 0;
static volatile bool     s_codec_ok = false;
static volatile bool     s_codec_timeout = false;
static volatile uint8_t  s_codec_count = 0;
static uint8_t  s_codec_vals[SOUND_DIAG_CODEC_REGS * 2];

/* Tone — pending is polled cross-task by the host harness. */
static volatile bool     s_tone_pending = false;
static uint32_t s_tone_last_tx_ms = 0;
static volatile bool     s_tone_ok = false;
static volatile bool     s_tone_timeout = false;
static volatile uint16_t s_tone_peak = 0;
static volatile uint16_t s_tone_peak_l = 0;
static volatile uint16_t s_tone_peak_r = 0;
static volatile bool     s_tone_usb = false;
static volatile uint8_t  s_tone_attempts = 0;

/* Motors — the spin result is polled cross-task by the host harness. */
static bool  s_motor_recv[2];
static uint32_t s_motor_retry_ms = 0;
static uint8_t  s_motor_tries = 0;
static uint8_t s_motor_status[2];
static bool  s_motor_healthy[2];
static float s_live_angle[2];
static volatile bool  s_spin_running = false;
static volatile bool  s_spin_done = false;
static uint32_t s_spin_start_ms = 0;
static float s_spin_start_angle[2];
static volatile float s_spin_delta[2];

/* Motor drive test (Board B, CMD_DIAG_MOTOR_DRIVE). */
static float s_elec_start_angle[2];   /* knob positions before the test */
static volatile bool s_elec_pending = false;

static uint32_t s_elec_last_tx_ms = 0;
static uint8_t  s_elec_tries = 0;
static bool     s_elec_recv[2];
static uint8_t  s_elec_ok[2];
static uint16_t s_elec_resp[2][3];
static volatile bool s_elec_timeout = false;

/* SD card speed test (Board C, CMD_DIAG_SD). */
static volatile bool s_sd_pending = false;
static uint32_t s_sd_last_tx_ms = 0;
static uint8_t  s_sd_tries = 0;
static volatile bool     s_sd_recv = false;
static volatile bool     s_sd_timeout = false;
static volatile bool     s_sd_mounted = false;
static volatile uint8_t  s_sd_ok = 0;
static volatile uint8_t  s_sd_verified = 0;
static volatile uint16_t s_sd_wr_kbps = 0;
static volatile uint16_t s_sd_rd_kbps = 0;
static volatile uint16_t s_sd_size_kb = 0;
static volatile uint16_t s_sd_free_mb = 0;

/* UI */
static bool     s_ui_dirty = true;
static uint32_t s_last_ui_ms = 0;
static uint32_t s_last_dyn_ui_ms = 0;

static lv_obj_t *s_page = NULL;
static lv_obj_t *s_title = NULL;
static lv_obj_t *s_step_label = NULL;
static lv_obj_t *s_hint = NULL;
static lv_obj_t *s_colour_fill = NULL;
static lv_obj_t *s_panel[DIAG_STEP_COUNT];
static lv_obj_t *s_key_box[DIAG_KEY_COUNT];
static lv_obj_t *s_btn_box[DIAG_BTN_COUNT];
static lv_obj_t *s_keys_status = NULL;
static lv_obj_t *s_rgb_label = NULL;
static lv_obj_t *s_rgb_note = NULL;
static lv_obj_t *s_usb_label = NULL;
static lv_obj_t *s_codec_label = NULL;
static lv_obj_t *s_tone_label = NULL;
static lv_obj_t *s_motor_label = NULL;
static lv_obj_t *s_elec_label = NULL;
static lv_obj_t *s_sd_label = NULL;


static const uint32_t s_colours[5] = {
    0xFF0000, 0x00FF00, 0x0000FF, 0xFFFFFF, 0x000000
};
static const char *s_colour_names[5] = {
    "RED", "GREEN", "BLUE", "WHITE", "BLACK"
};
static const char *s_rgb_names[LED_TEST_PATTERN_COUNT] = {
    "ALL RED", "ALL GREEN", "ALL BLUE", "ALL WHITE", "CHASE", "ALL OFF"
};
static const char *s_step_names[DIAG_STEP_COUNT] = {
    "Keys+Buttons", "Screen", "RGB", "USB", "ES8388", "Speaker", "Motors",
    "Motor Drive", "SD Card"
};
static const char *s_btn_names[DIAG_BTN_COUNT] = {
    "Fn", "C-High", "AUX1", "AUX2", "AUX3"
};

static uint32_t diag_now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* ── UI helpers ─────────────────────────────────── */

static lv_obj_t *make_panel(lv_obj_t *parent)
{
    lv_obj_t *p = lv_obj_create(parent);
    lv_obj_set_size(p, DIAG_W, DIAG_H - DIAG_BODY_Y - 20);
    lv_obj_set_pos(p, 0, DIAG_BODY_Y);
    lv_obj_set_style_bg_opa(p, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(p, 0, 0);
    lv_obj_set_style_pad_all(p, 0, 0);
    lv_obj_clear_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(p, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(p, LV_OBJ_FLAG_HIDDEN);
    return p;
}

static lv_obj_t *make_label(lv_obj_t *parent, const char *text, uint32_t colour,
                            int x, int y)
{
    lv_obj_t *lbl = lv_label_create(parent);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_color(lbl, lv_color_hex(colour), 0);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_pos(lbl, x, y);
    return lbl;
}

static lv_obj_t *make_box(lv_obj_t *parent, const char *text, int x, int y,
                          int w, int h)
{
    lv_obj_t *box = lv_obj_create(parent);
    lv_obj_set_size(box, w, h);
    lv_obj_set_pos(box, x, y);
    lv_obj_set_style_bg_color(box, lv_color_hex(C_BOX_BG), 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(box, 1, 0);
    lv_obj_set_style_border_color(box, lv_color_hex(C_BORDER), 0);
    lv_obj_set_style_radius(box, 4, 0);
    lv_obj_set_style_pad_all(box, 0, 0);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(box, LV_SCROLLBAR_MODE_OFF);

    lv_obj_t *lbl = lv_label_create(box);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_color(lbl, lv_color_hex(C_IDLE), 0);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
    lv_obj_align(lbl, LV_ALIGN_CENTER, 0, 0);
    return box;
}

static void set_box_state(lv_obj_t *box, bool seen, bool down)
{
    if (!box) return;
    uint32_t bg = down ? C_BOX_DOWN : (seen ? C_BOX_SEEN : C_BOX_BG);
    uint32_t fg = (seen || down) ? C_CYAN : C_IDLE;
    lv_obj_set_style_bg_color(box, lv_color_hex(bg), 0);
    lv_obj_set_style_border_color(box,
                                  lv_color_hex((seen || down) ? C_CYAN : C_BORDER), 0);
    lv_obj_t *lbl = lv_obj_get_child(box, 0);
    if (lbl) lv_obj_set_style_text_color(lbl, lv_color_hex(fg), 0);
}

void diag_page_create(lv_obj_t *parent)
{
    s_page = parent;

    /* Full-screen colour layer first: header/footer stay above it. */
    s_colour_fill = lv_obj_create(parent);
    lv_obj_set_size(s_colour_fill, DIAG_W, DIAG_H);
    lv_obj_set_pos(s_colour_fill, 0, 0);
    lv_obj_set_style_border_width(s_colour_fill, 0, 0);
    lv_obj_set_style_radius(s_colour_fill, 0, 0);
    lv_obj_set_style_pad_all(s_colour_fill, 0, 0);
    lv_obj_clear_flag(s_colour_fill, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(s_colour_fill, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(s_colour_fill, LV_OBJ_FLAG_HIDDEN);

    s_title = make_label(parent, "Factory Diag", C_CYAN, 1, -3);
    s_step_label = make_label(parent, "1/8", C_IDLE, 0, -3);
    lv_obj_align(s_step_label, LV_ALIGN_TOP_RIGHT, -2, -3);
    s_hint = make_label(parent, "", C_IDLE, 1, DIAG_FOOT_Y);

    /* ── Step 0: all inputs ──
     * Upper row: AUX1..3.  Lower row: the 12 piano keys with C-High and Fn
     * following B, mirroring the physical panel order. */
    s_panel[DIAG_STEP_KEYS] = make_panel(parent);
    for (int i = 0; i < DIAG_BTN_COUNT - 2; i++) {
        s_btn_box[2 + i] = make_box(s_panel[DIAG_STEP_KEYS], s_btn_names[2 + i],
                                    4 + i * 140, 2, 136, 32);
    }
    for (int i = 0; i < DIAG_KEY_COUNT; i++) {
        static const char *names[DIAG_KEY_COUNT] = {
            "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"
        };
        s_key_box[i] = make_box(s_panel[DIAG_STEP_KEYS], names[i],
                                2 + i * 28, 38, 27, 42);
    }
    s_btn_box[1] = make_box(s_panel[DIAG_STEP_KEYS], s_btn_names[1],
                            340, 38, 50, 42);       /* C-High, next to B */
    s_btn_box[0] = make_box(s_panel[DIAG_STEP_KEYS], s_btn_names[0],
                            393, 38, 31, 42);       /* Fn */
    s_keys_status = make_label(s_panel[DIAG_STEP_KEYS], "0/12", C_IDLE, 2, 84);

    /* ── Step 2: screen colours (uses s_colour_fill) ── */
    s_panel[DIAG_STEP_SCREEN] = make_panel(parent);

    /* ── Step 3: WS2812 patterns ── */
    s_panel[DIAG_STEP_RGB] = make_panel(parent);
    s_rgb_label = make_label(s_panel[DIAG_STEP_RGB], "", C_CYAN, 4, 10);
    s_rgb_note = make_label(s_panel[DIAG_STEP_RGB],
                            "Check all 18 LEDs: 12 keys, Fn, C-High, extras.",
                            C_IDLE, 4, 40);

    /* ── Step 4: USB ── */
    s_panel[DIAG_STEP_USB] = make_panel(parent);
    s_usb_label = make_label(s_panel[DIAG_STEP_USB], "", C_IDLE, 4, 6);

    /* ── Step 5: ES8388 ── */
    s_panel[DIAG_STEP_CODEC] = make_panel(parent);
    s_codec_label = make_label(s_panel[DIAG_STEP_CODEC], "", C_IDLE, 4, 6);

    /* ── Step 6: speaker tone ── */
    s_panel[DIAG_STEP_TONE] = make_panel(parent);
    s_tone_label = make_label(s_panel[DIAG_STEP_TONE], "", C_IDLE, 4, 6);

    /* ── Step 7: motors ── */
    s_panel[DIAG_STEP_MOTOR] = make_panel(parent);
    s_motor_label = make_label(s_panel[DIAG_STEP_MOTOR], "", C_IDLE, 4, 6);

    /* ── Step 8: per-phase motor drive response ── */
    s_panel[DIAG_STEP_MOTOR_DRIVE] = make_panel(parent);
    s_elec_label = make_label(s_panel[DIAG_STEP_MOTOR_DRIVE], "", C_IDLE, 4, 6);

    /* ── Step 9: SD card speed ── */
    s_panel[DIAG_STEP_SD] = make_panel(parent);
    s_sd_label = make_label(s_panel[DIAG_STEP_SD], "", C_IDLE, 4, 6);


    s_ui_dirty = true;
}

/* ── Motor / LED session helpers ────────────────── */

static void diag_apply_motors(void)
{
    motor_comm_set_mode(0, MOTOR_MODE_DETENT);
    motor_comm_set_mode(1, MOTOR_MODE_DETENT);
    motor_comm_set_detents(0, DIAG_STEP_COUNT);
    motor_comm_set_detents(1, 101);
}

/* Restore the Settings menu's own motor layout when the page closes. */
static void diag_restore_settings_motors(void)
{
    motor_comm_set_mode(0, MOTOR_MODE_DETENT);
    motor_comm_set_mode(1, MOTOR_MODE_DETENT);
    motor_comm_set_detents(0, SETTINGS_ITEM_COUNT);
    motor_comm_set_detents(1, 101);
}

static void diag_stop_led_test(void)
{
    led_strip_test_pattern_off();
}

/* Defined below (step lifecycle needs it on entry). */
static void diag_set_screen_colour(uint8_t idx);

static void diag_stop_motors(void)
{
    if (s_spin_running) {
        motor_comm_set_velocity(0, 0);
        motor_comm_set_velocity(1, 0);
        s_spin_running = false;
    }
}

/* ── Step lifecycle ─────────────────────────────── */

/* Put both knobs back where they were before an invasive test.  The spin
 * test and the per-phase drive test rotate the rotors by design; restoring
 * keeps the panel in the state the operator left it. */
static void diag_restore_knobs(const float *target_deg)
{
    for (int i = 0; i < 2; i++) {
        float d = target_deg[i];
        while (d < 0.0f) d += 360.0f;
        while (d >= 360.0f) d -= 360.0f;
        motor_comm_set_angle((uint8_t)i, (uint16_t)(d * 100.0f));
    }
}

static void diag_spin_finish(void)
{
    uint32_t now = diag_now_ms();
    float m0 = 0.0f, m1 = 0.0f;

    motor_comm_set_velocity(0, 0);
    motor_comm_set_velocity(1, 0);
    diag_apply_motors();
    diag_restore_knobs(s_spin_start_angle);

    motor_comm_get_angle_f(0, &m0);
    motor_comm_get_angle_f(1, &m1);
    for (int i = 0; i < 2; i++) {
        float start = s_spin_start_angle[i];
        float end = (i == 0) ? m0 : m1;
        float delta = end - start;
        if (delta < 0) delta = -delta;
        if (delta > 180.0f) delta = 360.0f - delta;  /* shortest way round */
        s_spin_delta[i] = delta;
    }
    s_spin_running = false;
    s_spin_done = true;
    s_ui_dirty = true;
    ESP_LOGI(TAG, "Spin test done: M0 %.1f deg M1 %.1f deg",
             (double)s_spin_delta[0], (double)s_spin_delta[1]);
}

static void diag_step_enter(diag_step_t step)
{
    s_step = step;
    uint32_t now = diag_now_ms();

    switch (step) {
    case DIAG_STEP_KEYS:
        memset(s_key_seen, 0, sizeof(s_key_seen));
        memset(s_key_down, 0, sizeof(s_key_down));
        memset(s_btn_seen, 0, sizeof(s_btn_seen));
        memset(s_btn_down, 0, sizeof(s_btn_down));
        break;
    case DIAG_STEP_SCREEN:
        s_colour_idx = 0;
        break;
    case DIAG_STEP_RGB:
        s_rgb_idx = 0;
        led_strip_test_pattern(s_rgb_idx);
        break;
    case DIAG_STEP_CODEC:
        s_codec_pending = true;
        s_codec_tries = 0;
        s_codec_timeout = false;
        s_codec_last_tx_ms = now;
        s_codec_ok = false;
        s_codec_count = 0;           /* drop the old values → show Loading */
        sound_comm_diag_codec();
        break;
    case DIAG_STEP_TONE:
        s_tone_pending = true;
        s_tone_timeout = false;
        s_tone_last_tx_ms = now;
        sound_comm_diag_tone(DIAG_TONE_FREQ_HZ, DIAG_TONE_MS);
        break;
    case DIAG_STEP_MOTOR:
        s_spin_running = false;
        s_spin_done = false;
        s_spin_delta[0] = s_spin_delta[1] = 0.0f;
        s_motor_recv[0] = s_motor_recv[1] = false;
        s_motor_tries = 1;
        s_motor_retry_ms = now;
        motor_comm_diag_motor(0);
        motor_comm_diag_motor(1);
        break;
    case DIAG_STEP_MOTOR_DRIVE:
        s_elec_recv[0] = s_elec_recv[1] = false;
        s_elec_ok[0] = s_elec_ok[1] = 0;
        memset(s_elec_resp, 0, sizeof(s_elec_resp));
        s_elec_timeout = false;
        s_elec_tries = 1;
        s_elec_pending = true;
        s_elec_last_tx_ms = now;
        for (int i = 0; i < 2; i++) {
            motor_comm_get_angle_f((uint8_t)i, &s_elec_start_angle[i]);
        }
        motor_comm_diag_motor_drive(0);
        motor_comm_diag_motor_drive(1);
        break;
    case DIAG_STEP_SD:
        s_sd_pending = true;
        s_sd_timeout = false;
        s_sd_recv = false;
        s_sd_tries = 1;
        s_sd_last_tx_ms = now;
        sound_comm_diag_sd(DIAG_SD_SIZE_KB);
        break;
    default:
        break;
    }

    if (step != DIAG_STEP_RGB) diag_stop_led_test();
    if (step == DIAG_STEP_SCREEN) diag_set_screen_colour(0);
    /* The colour layer is (hidden/)shown inside diag_ui_refresh() — LVGL
     * calls must stay under the port lock. */
    s_ui_dirty = true;
    ESP_LOGI(TAG, "Step %d (%s)", (int)step, s_step_names[step]);
}

void diag_mode_enter(void)
{
    if (s_diag_active) return;

    s_diag_active = true;
    s_spin_running = false;
    s_spin_done = false;
    s_codec_pending = false;
    s_tone_pending = false;
    s_elec_pending = false;
    s_sd_pending = false;

    synthesizer_app_show_page(PAGE_DIAGNOSE);
    diag_apply_motors();
    s_last_motor_cfg_ms = diag_now_ms();
    diag_step_enter(DIAG_STEP_KEYS);
    ESP_LOGI(TAG, "Factory diagnostics entered");
}

void diag_mode_abort(void)
{
    if (!s_diag_active) return;

    /* Stop any running spin before dropping the active flag. */
    diag_stop_motors();
    diag_restore_settings_motors();

    s_diag_active = false;
    s_spin_running = false;
    s_codec_pending = false;
    s_tone_pending = false;
    s_elec_pending = false;
    s_sd_pending = false;
    s_harness_run = false;
    diag_stop_led_test();

    /* Hide the colour layer — this runs under the LVGL lock. */
    if (s_colour_fill && lvgl_port_lock(0)) {
        lv_obj_add_flag(s_colour_fill, LV_OBJ_FLAG_HIDDEN);
        lvgl_port_unlock();
    }
    s_ui_dirty = true;
}

void diag_mode_exit(void)
{
    if (!s_diag_active) return;

    diag_mode_abort();

    /* Hand the motors back to the Settings menu configuration. */
    synthesizer_app_restore_mode_motors();
    synthesizer_app_show_page(PAGE_SETTINGS);
    settings_refresh_ui();
    led_refresh();
    ESP_LOGI(TAG, "Factory diagnostics exited");
}

bool diag_mode_is_active(void)
{
    return s_diag_active;
}

/* ── Input routing ──────────────────────────────── */

static void diag_goto_step(int step)
{
    if (step < 0) step = 0;
    if (step >= DIAG_STEP_COUNT) step = 0;
    diag_step_enter((diag_step_t)step);
}

/* Start (or restart) the motor spin comparison. */
static void diag_start_spin(void)
{
    s_spin_done = false;
    s_spin_running = true;
    s_spin_start_ms = diag_now_ms();
    for (int i = 0; i < 2; i++) {
        float a = 0.0f;
        motor_comm_get_angle_f((uint8_t)i, &a);
        s_spin_start_angle[i] = a;
    }
    motor_comm_set_mode(0, MOTOR_MODE_FREE_SPIN);
    motor_comm_set_mode(1, MOTOR_MODE_FREE_SPIN);
    motor_comm_set_velocity(0, DIAG_SPIN_CDEG_S);
    motor_comm_set_velocity(1, DIAG_SPIN_CDEG_S);
    s_ui_dirty = true;
    ESP_LOGI(TAG, "Spin test start");
}

/* Switch the screen-colour check to one colour and light the WS2812 strip
 * in the same colour, so one operator can check both together. */
static void diag_set_screen_colour(uint8_t idx)
{
    s_colour_idx = (uint8_t)(idx % 5);
    /* Studio patterns 0..3 are the solid colours; BLACK turns them off. */
    led_strip_test_pattern(s_colour_idx < 4 ? s_colour_idx : 5);
    s_ui_dirty = true;
}

/* C-High runs/re-runs the current check — it never advances (Fn cycles). */
static void diag_run_action(void)
{
    switch (s_step) {
    case DIAG_STEP_SCREEN:
        diag_set_screen_colour((uint8_t)(s_colour_idx + 1));
        break;
    case DIAG_STEP_RGB:
        s_rgb_idx = (uint8_t)((s_rgb_idx + 1) % LED_TEST_PATTERN_COUNT);
        led_strip_test_pattern(s_rgb_idx);
        s_ui_dirty = true;
        break;
    case DIAG_STEP_MOTOR:
        if (!s_spin_running) {
            diag_start_spin();     /* first press or re-run after a result */
        }
        break;
    case DIAG_STEP_CODEC:
    case DIAG_STEP_TONE:
    case DIAG_STEP_MOTOR_DRIVE:
    case DIAG_STEP_SD:
        diag_step_enter(s_step);   /* re-run this check */
        break;
    default:
        break;                     /* keys/USB: nothing to run */
    }
}

void diag_update_notches(uint8_t m0_notch, uint8_t m1_notch)
{
    /* Both knobs are test targets only: Fn cycles the checks and C-High
     * runs/re-runs the current one, so notch traffic is ignored entirely. */
    (void)m0_notch;
    (void)m1_notch;
}

bool diag_handle_key(uint8_t note, bool on)
{
    if (!s_diag_active) return false;

    int idx = -1;
    if (note >= 60 && note < 60 + DIAG_KEY_COUNT) idx = note - 60;
    if (idx >= 0) {
        s_key_down[idx] = on;
        if (on) s_key_seen[idx] = true;
        /* Screen-colour check: C/D/E/F/G pick red/green/blue/white/black on
         * both the LCD and the WS2812 strip. */
        if (on && s_step == DIAG_STEP_SCREEN) {
            static const int8_t colour_key[DIAG_KEY_COUNT] = {
                0, -1, 1, -1, 2, 3, -1, 4, -1, -1, -1, -1  /* C D E F G */
            };
            if (colour_key[idx] >= 0) {
                diag_set_screen_colour((uint8_t)colour_key[idx]);
            }
        }
    } else if (note == 72) {
        /* C-High is button index 1 in the buttons test — and the run/re-run
         * control for the current check (never during a harness run, where
         * it is injected purely to mark the button as tested). */
        s_btn_down[1] = on;
        if (on) {
            s_btn_seen[1] = true;
            if (!s_harness_run) diag_run_action();
        }
    }
    s_ui_dirty = true;
    return true;
}

void diag_update_buttons(bool fn, bool aux1, bool aux2, bool aux3)
{
    if (!s_diag_active) return;

    static uint32_t s_aux2_hold_start_ms = 0;
    static bool s_fn_prev = false;
    uint32_t now = diag_now_ms();

    /* Fn is the check-cycler: every fresh press moves to the next step.
     * Suppressed while the spin test runs (the motors are under test and a
     * step change would fight it) and during a harness run, where Fn is
     * injected purely to mark the button as tested. */
    if (fn && !s_fn_prev && !s_harness_run && !s_spin_running) {
        diag_goto_step(s_step + 1);
    }
    s_fn_prev = fn;

    if (aux2) {
        if (s_aux2_hold_start_ms == 0) {
            s_aux2_hold_start_ms = now;
        } else if ((now - s_aux2_hold_start_ms) >= DIAG_EXIT_HOLD_MS) {
            s_aux2_hold_start_ms = 0;
            diag_mode_exit();
            return;
        }
    } else {
        s_aux2_hold_start_ms = 0;
    }

    bool levels[DIAG_BTN_COUNT] = { fn, false, aux1, aux2, aux3 };
    for (int i = 0; i < DIAG_BTN_COUNT; i++) {
        if (i == 1) continue;  /* C-High arrives via diag_handle_key() */
        s_btn_down[i] = levels[i];
        if (levels[i]) s_btn_seen[i] = true;
    }
    s_ui_dirty = true;
}

/* ── UI refresh (LVGL context) ──────────────────── */

/* Per-phase drive verdict: all three phase-orientation steps produced a
 * response above the liveness floor and the three stay within 60% of each
 * other (a dead phase, open winding or stuck half-bridge makes one stand
 * out — the two remaining phases carry the torque at a different angle). */
static bool diag_elec_motor_pass(int i)
{
    if (!s_elec_recv[i] || s_elec_ok[i] != 0x07) return false;
    uint16_t lo = s_elec_resp[i][0], hi = s_elec_resp[i][0];
    for (int k = 1; k < 3; k++) {
        if (s_elec_resp[i][k] < lo) lo = s_elec_resp[i][k];
        if (s_elec_resp[i][k] > hi) hi = s_elec_resp[i][k];
    }
    if (lo < DIAG_DRIVE_MIN_MRAD) return false;
    return (hi * 10) <= (lo * DIAG_DRIVE_MAX_RATIO);
}

static bool diag_elec_pass(void)
{
    return diag_elec_motor_pass(0) && diag_elec_motor_pass(1);
}

static const char *diag_elec_verdict(int i)
{
    if (!s_elec_recv[i]) return "NO REPLY";
    if (s_elec_ok[i] != 0x07) {
        return "FAIL - a phase produced no drive response";
    }
    uint16_t lo = s_elec_resp[i][0], hi = s_elec_resp[i][0];
    for (int k = 1; k < 3; k++) {
        if (s_elec_resp[i][k] < lo) lo = s_elec_resp[i][k];
        if (s_elec_resp[i][k] > hi) hi = s_elec_resp[i][k];
    }
    if (lo < DIAG_DRIVE_MIN_MRAD) return "FAIL - response below floor";
    if ((hi * 10) > (lo * DIAG_DRIVE_MAX_RATIO)) {
        return "FAIL - phases uneven (open winding / stuck bridge?)";
    }
    return "PASS";
}

/* SD verdict: mounted, both transfers completed, content verified, and
 * throughput above the floor for a healthy 4-bit SDMMC card. */
static bool diag_sd_pass(void)
{
    if (s_sd_pending || s_sd_timeout || !s_sd_mounted) return false;
    if ((s_sd_ok & 0x03) != 0x03) return false;
    if (!s_sd_verified) return false;
    if (s_sd_wr_kbps < DIAG_SD_WR_MIN_KBPS) return false;
    if (s_sd_rd_kbps < DIAG_SD_RD_MIN_KBPS) return false;
    return true;
}

/* Safe append: never lets a truncated snprintf walk past the buffer. */
static int append_fmt(char *buf, size_t size, int off, const char *fmt, ...)
{
    if (off < 0 || (size_t)off >= size) return (int)size;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + off, size - (size_t)off, fmt, ap);
    va_end(ap);
    if (n < 0) return off;
    size_t used = (size_t)n;
    if (used > size - (size_t)off) used = size - (size_t)off;
    return (int)((size_t)off + used);
}

/* ── ES8388 verdict ──────────────────────────────
 * Board C's init leaves these control registers at fixed values; volume
 * registers (0x2E/0x2F) vary with the gain setting.  A readback that only
 * answers but shows unexpected control values means the codec never got
 * configured (or was reprogrammed) — fail the factory check. */
static bool diag_codec_value_expected(uint8_t reg, uint8_t value)
{
    switch (reg) {
    case 0x00: return value == 0x35;   /* CONTROL1 — chip configured    */
    case 0x01: return value == 0x40;   /* CONTROL2                      */
    case 0x04: return value == 0x3C;   /* DACPOWER — DACs + outputs on  */
    default:   return true;            /* volume registers vary         */
    }
}

/* Returns true when the last readback is usable (I2C ok + values match). */
static bool diag_codec_configured(void)
{
    if (!s_codec_ok || s_codec_timeout || s_codec_count == 0) return false;
    for (uint8_t i = 0; i < s_codec_count; i++) {
        if (!diag_codec_value_expected(s_codec_vals[i * 2],
                                       s_codec_vals[i * 2 + 1])) {
            return false;
        }
    }
    return true;
}

static void diag_ui_refresh(void)
{
    if (!s_page) return;
    if (!lvgl_port_lock(0)) return;

    char buf[160];

    /* Panels */
    for (int i = 0; i < DIAG_STEP_COUNT; i++) {
        if (s_panel[i] == NULL) continue;
        if (i == (int)s_step) lv_obj_remove_flag(s_panel[i], LV_OBJ_FLAG_HIDDEN);
        else                  lv_obj_add_flag(s_panel[i], LV_OBJ_FLAG_HIDDEN);
    }
    if (s_colour_fill) {
        if (s_step == DIAG_STEP_SCREEN) {
            lv_obj_set_style_bg_color(s_colour_fill,
                                      lv_color_hex(s_colours[s_colour_idx]), 0);
            lv_obj_set_style_bg_opa(s_colour_fill, LV_OPA_COVER, 0);
            lv_obj_remove_flag(s_colour_fill, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_colour_fill, LV_OBJ_FLAG_HIDDEN);
        }
    }

    /* Header / hint — the screen-colour check hides every piece of text so
     * the operator sees an uncluttered colour field (dead pixels, tint). */
    const bool bare_screen = (s_step == DIAG_STEP_SCREEN);
    if (bare_screen) {
        lv_obj_add_flag(s_title, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_step_label, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_hint, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_remove_flag(s_title, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_step_label, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_hint, LV_OBJ_FLAG_HIDDEN);
    }

    snprintf(buf, sizeof(buf), "%d/%d %s", (int)s_step + 1, (int)DIAG_STEP_COUNT,
             s_step_names[s_step]);
    lv_label_set_text(s_step_label, buf);

    const char *hint = "";
    uint32_t hint_col = C_IDLE;
    switch (s_step) {
    case DIAG_STEP_KEYS:
        hint = "Press every key/button • Fn = next • hold AUX2 exit"; break;
    case DIAG_STEP_SCREEN:
        hint = "Keys C/D/E/F/G = red/green/blue/white/black"; break;
    case DIAG_STEP_RGB:
        hint = "C-High next pattern • Fn = next check"; break;
    case DIAG_STEP_USB:
        hint = "Fn = next check"; break;
    case DIAG_STEP_CODEC:
        hint = "C-High re-run • Fn = next check"; break;
    case DIAG_STEP_TONE:
        hint = "C-High re-run • plays LEFT then RIGHT"; break;
    case DIAG_STEP_MOTOR:
        hint = s_spin_running ? "Spinning both motors..."
                              : "C-High spin test • Fn = next check";
        hint_col = s_spin_running ? C_AMBER : C_IDLE;
        break;
    case DIAG_STEP_MOTOR_DRIVE:
        hint = s_elec_pending ? "Driving each phase in turn (motors parked)..."
                              : "C-High re-run • Fn = next check";
        hint_col = s_elec_pending ? C_AMBER : C_IDLE;
        break;
    case DIAG_STEP_SD:
        hint = s_sd_pending ? "Writing / reading / deleting test file..."
                            : "C-High re-run • Fn = next check";
        hint_col = s_sd_pending ? C_AMBER : C_IDLE;
        break;
    default: break;
    }
    lv_label_set_text(s_hint, hint);
    lv_obj_set_style_text_color(s_hint, lv_color_hex(hint_col), 0);

    switch (s_step) {
    case DIAG_STEP_KEYS: {
        int kseen = 0, bseen = 0;
        for (int i = 0; i < DIAG_KEY_COUNT; i++) {
            set_box_state(s_key_box[i], s_key_seen[i], s_key_down[i]);
            if (s_key_seen[i]) kseen++;
        }
        for (int i = 0; i < DIAG_BTN_COUNT; i++) {
            set_box_state(s_btn_box[i], s_btn_seen[i], s_btn_down[i]);
            if (s_btn_seen[i]) bseen++;
        }
        snprintf(buf, sizeof(buf), "Keys %d/%d • Buttons %d/%d",
                 kseen, DIAG_KEY_COUNT, bseen, DIAG_BTN_COUNT);
        lv_label_set_text(s_keys_status, buf);
        lv_obj_set_style_text_color(s_keys_status,
            lv_color_hex((kseen == DIAG_KEY_COUNT &&
                          bseen == DIAG_BTN_COUNT) ? C_GREEN : C_IDLE), 0);
        break;
    }
    case DIAG_STEP_SCREEN:
        snprintf(buf, sizeof(buf), "%d/%d • %s (%d/5)", (int)s_step + 1,
                 (int)DIAG_STEP_COUNT, s_colour_names[s_colour_idx],
                 (int)s_colour_idx + 1);
        lv_label_set_text(s_step_label, buf);
        break;
    case DIAG_STEP_RGB:
        snprintf(buf, sizeof(buf), "Pattern %d/%d: %s",
                 (int)s_rgb_idx + 1, (int)LED_TEST_PATTERN_COUNT,
                 s_rgb_names[s_rgb_idx]);
        lv_label_set_text(s_rgb_label, buf);
        break;
    case DIAG_STEP_USB: {
        uint8_t usb_status = 0;
        uint16_t usb_error = 0;
        static const char *usb_names[] = {
            "disabled", "waiting", "streaming", "unsupported", "init-error",
            "open-error", "start-error", "transfer-error", "write-error",
            "loading"
        };
        sound_comm_get_usb_status(&usb_status, &usb_error);
        bool cdc = usb_serial_jtag_is_connected() || power_in_midi_connected();
        bool link_c = sound_comm_is_alive();
        bool link_b = motor_comm_is_alive();
        snprintf(buf, sizeof(buf),
                 "USB Power In: %s\n"
                 "Board C link: %s   USB-Audio: %s (err 0x%04X)\n"
                 "Board B link: %s",
                 cdc ? "CONNECTED" : "not connected",
                 link_c ? "alive" : "NO LINK",
                 usb_status < 10 ? usb_names[usb_status] : "unknown",
                 (unsigned)usb_error,
                 link_b ? "alive" : "NO LINK");
        lv_label_set_text(s_usb_label, buf);
        lv_obj_set_style_text_color(s_usb_label,
            lv_color_hex((cdc && link_c) ? C_GREEN : C_AMBER), 0);
        break;
    }
    case DIAG_STEP_CODEC:
        if (s_codec_pending) {
            snprintf(buf, sizeof(buf),
                     "Loading...\nReading ES8388 registers (Board C)");
        } else if (s_codec_timeout) {
            snprintf(buf, sizeof(buf),
                     "ES8388 FAIL - no response\nCheck Board C link/audio power (AVDD_EN).");
        } else if (s_codec_ok && s_codec_count >= 2) {
            bool pass = diag_codec_configured();
            int off = append_fmt(buf, sizeof(buf), 0, "ES8388 %s   ",
                                 pass ? "PASS" : "FAIL");
            for (uint8_t i = 0; i < s_codec_count; i++) {
                uint8_t reg = s_codec_vals[i * 2], val = s_codec_vals[i * 2 + 1];
                off = append_fmt(buf, sizeof(buf), off, "%02X=%02X%s ",
                                 reg, val,
                                 diag_codec_value_expected(reg, val) ? "" : "!");
            }
            if (pass) {
                append_fmt(buf, sizeof(buf), off, "\n00/01/04 = 35/40/3C (runtime invariants)");
            } else {
                append_fmt(buf, sizeof(buf), off,
                           "\n(!) != expected   00=35  01=40  04=3C");
            }
        } else {
            snprintf(buf, sizeof(buf),
                     "ES8388 FAIL - I2C read failed\nCheck codec power and I2C bus (Board C).");
        }
        lv_label_set_text(s_codec_label, buf);
        lv_obj_set_style_text_color(s_codec_label,
            lv_color_hex(diag_codec_configured()
                         ? C_GREEN : (s_codec_pending ? C_IDLE : C_RED)), 0);
        break;
    case DIAG_STEP_TONE:
        if (s_tone_pending) {
            snprintf(buf, sizeof(buf),
                     "Playing %d Hz test tone:\n"
                     "LEFT channel first, then RIGHT...",
                     DIAG_TONE_FREQ_HZ);
        } else if (s_tone_timeout) {
            snprintf(buf, sizeof(buf),
                     "Tone test: NO RESPONSE from Board C\nCheck the UART link.");
        } else {
            snprintf(buf, sizeof(buf),
                     "Heard LEFT then RIGHT?  %s\n"
                     "left peak %u • right peak %u (%u attempt%s)",
                     s_tone_ok ? "yes, PASS" : "CHECK AMP/SPEAKER",
                     (unsigned)s_tone_peak_l, (unsigned)s_tone_peak_r,
                     (unsigned)s_tone_attempts,
                     s_tone_attempts == 1 ? "" : "s");
        }
        lv_label_set_text(s_tone_label, buf);
        lv_obj_set_style_text_color(s_tone_label,
            lv_color_hex(!s_tone_pending && !s_tone_timeout && s_tone_ok
                         ? C_GREEN : (s_tone_pending ? C_IDLE : C_RED)), 0);
        break;
    case DIAG_STEP_MOTOR: {
        int off = append_fmt(buf, sizeof(buf), 0, "Encoders: ");
        for (int i = 0; i < 2; i++) {
            const char *state;
            if (!s_motor_recv[i])            state = "no reply";
            else if (!s_motor_healthy[i])    state = "NO SIGNAL";
            else if (s_motor_status[i] & 0x8) state = "mag HIGH";
            else if (s_motor_status[i] & 0x4) state = "mag LOW";
            else if (s_motor_status[i] != 0)  state = "check";
            else                              state = "OK";
            off = append_fmt(buf, sizeof(buf), off, "M%d %s  ", i, state);
        }
        off = append_fmt(buf, sizeof(buf), off, "\nM0 %.1f°  M1 %.1f°",
                         (double)s_live_angle[0], (double)s_live_angle[1]);
        if (s_spin_running) {
            append_fmt(buf, sizeof(buf), off,
                       "\nSpinning 1.5 s - watch the knobs move...");
        } else if (s_spin_done) {
            append_fmt(buf, sizeof(buf), off,
                       "\nSpin: M0 %s (%.1f°)  M1 %s (%.1f°)",
                       s_spin_delta[0] > DIAG_SPIN_MIN_DEG ? "OK" : "FAIL",
                       (double)s_spin_delta[0],
                       s_spin_delta[1] > DIAG_SPIN_MIN_DEG ? "OK" : "FAIL",
                       (double)s_spin_delta[1]);
        } else {
            append_fmt(buf, sizeof(buf), off,
                       "\nPress C-High to spin both motors.");
        }
        lv_label_set_text(s_motor_label, buf);
        bool motors_ok = s_motor_recv[0] && s_motor_recv[1] &&
                         s_motor_healthy[0] && s_motor_healthy[1] &&
                         (s_motor_status[0] & 0xC) == 0 && (s_motor_status[1] & 0xC) == 0;
        lv_obj_set_style_text_color(s_motor_label,
            lv_color_hex(motors_ok ? C_GREEN : C_AMBER), 0);
        break;
    }
    case DIAG_STEP_MOTOR_DRIVE: {
        if (s_elec_pending && !s_elec_recv[0] && !s_elec_recv[1]) {
            snprintf(buf, sizeof(buf),
                     "Driving each phase in turn...\n"
                     "Both FOC loops are parked (~1.2 s per motor).");
        } else if (s_elec_timeout && !s_elec_recv[0] && !s_elec_recv[1]) {
            snprintf(buf, sizeof(buf),
                     "FAIL - no reply from Board B\nCheck the inter-board UART link.");
        } else {
            int off = 0;
            for (int i = 0; i < 2; i++) {
                if (!s_elec_recv[i]) {
                    off = append_fmt(buf, sizeof(buf), off, "M%d: no reply\n", i);
                    continue;
                }
                off = append_fmt(buf, sizeof(buf), off,
                                 "M%d: phase A/B/C  %.2f/%.2f/%.2f rad  %s\n",
                                 i,
                                 (double)s_elec_resp[i][0] / 1000.0,
                                 (double)s_elec_resp[i][1] / 1000.0,
                                 (double)s_elec_resp[i][2] / 1000.0,
                                 diag_elec_verdict(i));
            }
        }
        lv_label_set_text(s_elec_label, buf);
        lv_obj_set_style_text_color(s_elec_label,
            lv_color_hex(diag_elec_pass() ? C_GREEN
                          : (s_elec_pending ? C_AMBER : C_RED)), 0);
        break;
    }
    case DIAG_STEP_SD: {
        if (s_sd_pending) {
            snprintf(buf, sizeof(buf),
                     "SD card: writing %d KB, reading back, deleting...",
                     DIAG_SD_SIZE_KB);
        } else if (s_sd_timeout) {
            snprintf(buf, sizeof(buf),
                     "FAIL - no reply from Board C\nCheck the inter-board UART link.");
        } else if (!s_sd_mounted) {
            snprintf(buf, sizeof(buf),
                     "FAIL - no SD card mounted\nInsert a card and press C-High.");
        } else if (!(s_sd_ok & 0x03)) {
            snprintf(buf, sizeof(buf),
                     "FAIL - SD I/O error (write %s, read %s)\nFile system or card fault.",
                     (s_sd_ok & 0x01) ? "ok" : "failed",
                     (s_sd_ok & 0x02) ? "ok" : "failed");
        } else {
            snprintf(buf, sizeof(buf),
                     "SD %s: write %u KB/s   read %u KB/s\n"
                     "%u KB verified %s   free %u MB",
                     diag_sd_pass() ? "PASS" : "SLOW",
                     (unsigned)s_sd_wr_kbps, (unsigned)s_sd_rd_kbps,
                     (unsigned)s_sd_size_kb,
                     s_sd_verified ? "OK" : "MISMATCH",
                     (unsigned)s_sd_free_mb);
        }
        lv_label_set_text(s_sd_label, buf);
        lv_obj_set_style_text_color(s_sd_label,
            lv_color_hex(diag_sd_pass() ? C_GREEN
                          : (s_sd_pending ? C_AMBER : C_RED)), 0);
        break;
    }
    default:
        break;
    }

    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}

/* ── Host harness (USB console: "diag" / "dfake" / "dauto" / "dres") ──
 * The factory page can be driven remotely because the physical keys and
 * buttons may not be reachable on a bare board.  Injected inputs take the
 * real input paths (synthesizer_app_simulate_key → kb_note_handler, and
 * diag_update_buttons — the same function btn_gpio_poll calls), so the
 * harness exercises the app routing, not just the diag module.
 *
 * Results are recorded in RAM and logged as machine-readable lines:
 *   DIAG_RESULT seq=N test=<name> <test fields> pass=0|1 [manual=1]
 *   DIAG_SUMMARY seq=N total=8 pass=A fail=B manual=C
 * "manual=1" marks a step whose final verification is visual (screen/RGB);
 * pass=1 there means the pattern sequence ran to completion. */

#define DIAG_RESULT_MAX 12

static uint32_t s_result_seq = 0;          /* increments per test run */
EXT_RAM_BSS_ATTR static char s_results[DIAG_RESULT_MAX][128];
static uint8_t  s_result_count = 0;
static uint8_t  s_run_pass = 0, s_run_fail = 0, s_run_manual = 0;
static char     s_summary[96];
static bool     s_summary_valid = false;

void diag_harness_open(void)
{
    if (synthesizer_app_get_mode() != SYNTH_MODE_SETTINGS) {
        /* Enters Settings (motor snap + page switch) — blocks ~1 s. */
        synthesizer_app_set_mode(SYNTH_MODE_SETTINGS);
        vTaskDelay(pdMS_TO_TICKS(250));
    }
    if (!s_diag_active) {
        diag_mode_enter();
        vTaskDelay(pdMS_TO_TICKS(150));
    }
    ESP_LOGI(TAG, "DIAG: page open (active=%d step=%d)",
             s_diag_active ? 1 : 0, (int)s_step);
}

/* Append one result line ("test=... ") and count it. */
static void diag_harness_record(const char *fields, bool pass, bool manual)
{
    if (s_result_count < DIAG_RESULT_MAX) {
        snprintf(s_results[s_result_count], sizeof(s_results[0]),
                 "seq=%u %s pass=%d%s",
                 (unsigned)s_result_seq, fields, pass ? 1 : 0,
                 manual ? " manual=1" : "");
        ESP_LOGI(TAG, "DIAG_RESULT %s", s_results[s_result_count]);
        s_result_count++;
    }
    if (manual)      s_run_manual++;
    else if (pass)   s_run_pass++;
    else             s_run_fail++;
}

static void diag_harness_begin_run(void)
{
    s_result_seq++;
    s_result_count = 0;
    s_run_pass = s_run_fail = s_run_manual = 0;
    s_summary_valid = false;
    memset(s_summary, 0, sizeof(s_summary));
}

static void diag_harness_finish_run(void)
{
    snprintf(s_summary, sizeof(s_summary),
             "seq=%u total=%d pass=%d fail=%d manual=%d",
             (unsigned)s_result_seq, (int)DIAG_STEP_COUNT,
             s_run_pass, s_run_fail, s_run_manual);
    s_summary_valid = true;
    ESP_LOGI(TAG, "DIAG_SUMMARY %s", s_summary);
}

/* ── Step drivers (blocking; run in the console task) ── */

/* Inject every input on the combined page: the 12 piano keys through the
 * real key handler and Fn/C-High/AUX1..3 through the button path; returns
 * how many the page registered. */
static int diag_harness_inputs(void)
{
    diag_step_enter(DIAG_STEP_KEYS);
    vTaskDelay(pdMS_TO_TICKS(80));
    for (int i = 0; i < DIAG_KEY_COUNT; i++) {
        synthesizer_app_simulate_key((uint8_t)(60 + i), 100, true);
        vTaskDelay(pdMS_TO_TICKS(25));
        synthesizer_app_simulate_key((uint8_t)(60 + i), 100, false);
        vTaskDelay(pdMS_TO_TICKS(25));
    }
    /* C-High through the real key path... */
    synthesizer_app_simulate_key(72, 100, true);
    vTaskDelay(pdMS_TO_TICKS(30));
    synthesizer_app_simulate_key(72, 100, false);
    vTaskDelay(pdMS_TO_TICKS(30));
    /* ...Fn/AUX1..3 through the button path (btn_gpio_poll's callee). */
    diag_update_buttons(true, true, true, true);
    vTaskDelay(pdMS_TO_TICKS(60));
    diag_update_buttons(false, false, false, false);
    vTaskDelay(pdMS_TO_TICKS(60));
    vTaskDelay(pdMS_TO_TICKS(100));   /* let diag_tick repaint the page */

    int seen = 0;
    for (int i = 0; i < DIAG_KEY_COUNT; i++) {
        if (s_key_seen[i]) seen++;
    }
    for (int i = 0; i < DIAG_BTN_COUNT; i++) {
        if (s_btn_seen[i]) seen++;
    }
    return seen;
}

void diag_harness_fake_keys(void)
{
    if (!s_diag_active) diag_harness_open();
    if (!s_diag_active) {
        ESP_LOGE(TAG, "DIAG: cannot open diagnostics page");
        return;
    }

    diag_harness_begin_run();
    s_harness_run = true;
    char fields[80];
    int seen = diag_harness_inputs();
    snprintf(fields, sizeof(fields),
             "page=%d step=%d test=keys seen=%d/%d injected=1",
             s_diag_active ? 1 : 0, (int)s_step, seen,
             DIAG_KEY_COUNT + DIAG_BTN_COUNT);
    diag_harness_record(fields, seen == DIAG_KEY_COUNT + DIAG_BTN_COUNT, false);
    s_ui_dirty = true;
    s_harness_run = false;
}

/* Auto-run every step: injected input tests, pattern sequences, and the
 * machine-checked links/codec/speaker/motor tests.  ~12 s total. */
void diag_harness_auto_all(void)
{
    if (!s_diag_active) diag_harness_open();
    if (!s_diag_active) {
        ESP_LOGE(TAG, "DIAG: cannot open diagnostics page");
        return;
    }

    diag_harness_begin_run();
    s_harness_run = true;
    char fields[112];
    uint32_t t0;

    /* 1 — all inputs on the combined page (keys + Fn/AUX buttons) */
    int iseen = diag_harness_inputs();
    snprintf(fields, sizeof(fields),
             "test=keys seen=%d/%d injected=1", iseen,
             DIAG_KEY_COUNT + DIAG_BTN_COUNT);
    diag_harness_record(fields, iseen == DIAG_KEY_COUNT + DIAG_BTN_COUNT,
                        false);

    /* 3 — screen colours: sequence runs itself, verify visually */
    diag_step_enter(DIAG_STEP_SCREEN);
    vTaskDelay(pdMS_TO_TICKS(120));
    for (int i = 0; i < 4; i++) {          /* RED on entry + 4 = all five */
        diag_run_action();
        vTaskDelay(pdMS_TO_TICKS(450));
    }
    diag_harness_record("test=screen colours=5 manual=1", true, true);

    /* 4 — WS2812 patterns: sequence runs itself, verify visually */
    diag_step_enter(DIAG_STEP_RGB);
    vTaskDelay(pdMS_TO_TICKS(120));
    for (int i = 0; i < LED_TEST_PATTERN_COUNT - 1; i++) {
        diag_run_action();
        vTaskDelay(pdMS_TO_TICKS(450));
    }
    snprintf(fields, sizeof(fields), "test=rgb patterns=%d manual=1",
             (int)LED_TEST_PATTERN_COUNT);
    diag_harness_record(fields, true, true);

    /* 5 — USB console + inter-board links (machine-checked) */
    diag_step_enter(DIAG_STEP_USB);
    vTaskDelay(pdMS_TO_TICKS(300));
    bool cdc = usb_serial_jtag_is_connected() || power_in_midi_connected();
    bool link_c = sound_comm_is_alive();
    bool link_b = motor_comm_is_alive();
    uint8_t usb_status = 0;
    uint16_t usb_error = 0;
    sound_comm_get_usb_status(&usb_status, &usb_error);
    snprintf(fields, sizeof(fields),
             "test=usb cdc=%d link_c=%d link_b=%d usb=%u err=0x%04X",
             cdc ? 1 : 0, link_c ? 1 : 0, link_b ? 1 : 0,
             (unsigned)usb_status, (unsigned)usb_error);
    diag_harness_record(fields, cdc && link_c, false);

    /* 6 — ES8388 register readback (machine-checked) */
    diag_step_enter(DIAG_STEP_CODEC);
    t0 = diag_now_ms();
    while (s_codec_pending && (diag_now_ms() - t0) < 6000) {
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    int off = append_fmt(fields, sizeof(fields), 0,
                         "test=es8388 ok=%d timeout=%d bad=%d",
                         s_codec_ok ? 1 : 0, s_codec_timeout ? 1 : 0,
                         diag_codec_configured() ? 0 : 1);
    if (s_codec_ok) {
        off = append_fmt(fields, sizeof(fields), off, " regs=");
        for (uint8_t i = 0; i < s_codec_count; i++) {
            off = append_fmt(fields, sizeof(fields), off, "%s%02X:%02X",
                             i ? "," : "", s_codec_vals[i * 2], s_codec_vals[i * 2 + 1]);
        }
    }
    diag_harness_record(fields, diag_codec_configured(), false);

    /* 7 — speaker test tone (machine-checked at the DAC) */
    diag_step_enter(DIAG_STEP_TONE);
    t0 = diag_now_ms();
    while (s_tone_pending && (diag_now_ms() - t0) < 12000) {
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    snprintf(fields, sizeof(fields),
             "test=speaker peak=%u l=%u r=%u attempts=%u usb=%d timeout=%d",
             (unsigned)s_tone_peak, (unsigned)s_tone_peak_l,
             (unsigned)s_tone_peak_r, (unsigned)s_tone_attempts,
             s_tone_usb ? 1 : 0, s_tone_timeout ? 1 : 0);
    diag_harness_record(fields, !s_tone_timeout && s_tone_ok, false);

    /* 8 — motors: encoder health + spin test (machine-checked).
     * The replies can be dropped (shared 200 Hz status traffic), so the
     * request is retried per motor before the step is judged. */
    diag_step_enter(DIAG_STEP_MOTOR);
    for (int attempt = 0; attempt < 3 && (!s_motor_recv[0] || !s_motor_recv[1]);
         attempt++) {
        if (!s_motor_recv[0]) motor_comm_diag_motor(0);
        if (!s_motor_recv[1]) motor_comm_diag_motor(1);
        t0 = diag_now_ms();
        while ((!s_motor_recv[0] || !s_motor_recv[1]) &&
               (diag_now_ms() - t0) < 1200) {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }
    if (!s_spin_running && !s_spin_done) diag_run_action();  /* start spin */
    t0 = diag_now_ms();
    while (!s_spin_done && (diag_now_ms() - t0) < (DIAG_SPIN_MS + 3000)) {
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    bool enc_ok = s_motor_recv[0] && s_motor_recv[1] &&
                  s_motor_healthy[0] && s_motor_healthy[1] &&
                  (s_motor_status[0] & 0xC) == 0 && (s_motor_status[1] & 0xC) == 0;
    bool motion_ok = s_spin_done && s_spin_delta[0] > DIAG_SPIN_MIN_DEG &&
                     s_spin_delta[1] > DIAG_SPIN_MIN_DEG;
    snprintf(fields, sizeof(fields),
             "test=motors enc0=%d enc1=%d st0=0x%X st1=0x%X "
             "d0=%.1f d1=%.1f spin=%d",
             s_motor_recv[0] ? (s_motor_healthy[0] ? 1 : 0) : -1,
             s_motor_recv[1] ? (s_motor_healthy[1] ? 1 : 0) : -1,
             (unsigned)s_motor_status[0], (unsigned)s_motor_status[1],
             (double)s_spin_delta[0], (double)s_spin_delta[1],
             s_spin_done ? 1 : 0);
    diag_harness_record(fields, enc_ok && motion_ok, false);

    /* 9 — motor drive response: three phase orientations stepped and
     * compared (Board B parks its FOC loops for ~1.2 s per motor). */
    diag_step_enter(DIAG_STEP_MOTOR_DRIVE);
    t0 = diag_now_ms();
    while (!(s_elec_recv[0] && s_elec_recv[1]) && !s_elec_timeout &&
           (diag_now_ms() - t0) < (2 * DIAG_ELEC_TIMEOUT_MS + 3000)) {
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    snprintf(fields, sizeof(fields),
             "test=motor_drive m0_ok=0x%X m0_a=%u m0_b=%u m0_c=%u "
             "m1_ok=0x%X m1_a=%u m1_b=%u m1_c=%u",
             (unsigned)s_elec_ok[0], (unsigned)s_elec_resp[0][0],
             (unsigned)s_elec_resp[0][1], (unsigned)s_elec_resp[0][2],
             (unsigned)s_elec_ok[1], (unsigned)s_elec_resp[1][0],
             (unsigned)s_elec_resp[1][1], (unsigned)s_elec_resp[1][2]);
    diag_harness_record(fields, diag_elec_pass(), false);

    /* 10 — SD card speed test (Board C writes / verifies / deletes a file). */
    diag_step_enter(DIAG_STEP_SD);
    t0 = diag_now_ms();
    while (s_sd_pending && !s_sd_timeout &&
           (diag_now_ms() - t0) < (DIAG_SD_TIMEOUT_MS + 4000)) {
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    snprintf(fields, sizeof(fields),
             "test=sd mounted=%d ok=0x%X wr_kbps=%u rd_kbps=%u size_kb=%u "
             "verified=%u free_mb=%u",
             s_sd_mounted ? 1 : 0, (unsigned)s_sd_ok,
             (unsigned)s_sd_wr_kbps, (unsigned)s_sd_rd_kbps,
             (unsigned)s_sd_size_kb, (unsigned)s_sd_verified,
             (unsigned)s_sd_free_mb);
    diag_harness_record(fields, diag_sd_pass(), false);

    diag_harness_finish_run();
    s_harness_run = false;
    s_ui_dirty = true;
}

void diag_harness_key(uint8_t note)
{
    if (!s_diag_active) diag_harness_open();
    if (!s_diag_active) return;
    synthesizer_app_simulate_key(note, 100, true);
    vTaskDelay(pdMS_TO_TICKS(60));
    synthesizer_app_simulate_key(note, 100, false);
}

void diag_harness_chigh(void)
{
    if (!s_diag_active) diag_harness_open();
    if (!s_diag_active) return;
    diag_handle_key(72, true);
    vTaskDelay(pdMS_TO_TICKS(60));
    diag_handle_key(72, false);
}

void diag_harness_fn(void)
{
    if (!s_diag_active) diag_harness_open();
    if (!s_diag_active) return;
    diag_update_buttons(true, false, false, false);
    vTaskDelay(pdMS_TO_TICKS(80));
    diag_update_buttons(false, false, false, false);
}

void diag_harness_goto(uint8_t step)
{
    if (!s_diag_active) diag_harness_open();
    if (!s_diag_active) {
        ESP_LOGE(TAG, "DIAG: cannot open diagnostics page");
        return;
    }
    if (step >= DIAG_STEP_COUNT) step = DIAG_STEP_COUNT - 1;
    diag_step_enter((diag_step_t)step);
    /* The motor layout re-applies on entry, which moves the notches; ignore
     * those (as the auto-run does) so the page stays on the chosen step. */
    vTaskDelay(pdMS_TO_TICKS(200));      /* let diag_tick repaint the panel */
    s_ui_dirty = true;
    ESP_LOGI(TAG, "DIAG: parked on step %u (%s)", (unsigned)step,
             s_step_names[step]);
}

void diag_harness_report(void)
{
    if (s_result_count == 0) {
        ESP_LOGI(TAG, "DIAG_RESULT seq=%u page=%d step=%d test=none",
                 (unsigned)s_result_seq, s_diag_active ? 1 : 0, (int)s_step);
        return;
    }
    for (uint8_t i = 0; i < s_result_count; i++) {
        ESP_LOGI(TAG, "DIAG_RESULT %s", s_results[i]);
    }
    if (s_summary_valid) {
        ESP_LOGI(TAG, "DIAG_SUMMARY %s", s_summary);
    }
}

/* ── Periodic service ───────────────────────────── */

void diag_tick(void)
{
    if (!s_diag_active) return;
    uint32_t now = diag_now_ms();

    /* Keep the diag motor layout asserted (Settings re-send is suppressed). */
    if (!s_spin_running && (now - s_last_motor_cfg_ms) >= 500) {
        s_last_motor_cfg_ms = now;
        diag_apply_motors();
    }

    if (s_spin_running && (now - s_spin_start_ms) >= DIAG_SPIN_MS) {
        diag_spin_finish();
    }

    /* The encoder readback can lose a reply on the shared status UART —
     * keep asking, like the codec step does. */
    if (s_step == DIAG_STEP_MOTOR && !s_spin_running && !s_spin_done &&
        !(s_motor_recv[0] && s_motor_recv[1]) &&
        (now - s_motor_retry_ms) >= 1200 && s_motor_tries < 8) {
        s_motor_tries++;
        s_motor_retry_ms = now;
        ESP_LOGI(TAG, "Motor readback retry %u (m0=%d m1=%d)",
                 (unsigned)s_motor_tries, s_motor_recv[0] ? 1 : 0,
                 s_motor_recv[1] ? 1 : 0);
        if (!s_motor_recv[0]) motor_comm_diag_motor(0);
        if (!s_motor_recv[1]) motor_comm_diag_motor(1);
    }

    /* Encoder diagnostic replies (Board B). */
    uint8_t motor_idx = 0, field_status = 0;
    bool healthy = false;
    float angle = 0.0f, velocity = 0.0f;
    while (motor_comm_poll_diag_motor(&motor_idx, &field_status, &healthy,
                                      &angle, &velocity)) {
        if (motor_idx < 2) {
            s_motor_recv[motor_idx] = true;
            s_motor_status[motor_idx] = field_status;
            s_motor_healthy[motor_idx] = healthy;
            s_live_angle[motor_idx] = angle;
        }
        s_ui_dirty = true;
    }

    /* Live angles on the motor step. */
    if (s_step == DIAG_STEP_MOTOR) {
        float m0 = 0.0f, m1 = 0.0f;
        if (motor_comm_poll_angles(&m0, &m1)) {
            s_live_angle[0] = m0;
            s_live_angle[1] = m1;
            s_ui_dirty = true;
        }
    }

    /* Codec readback. */
    bool ok = false;
    uint16_t peak = 0;
    bool usb_stream = false;
    uint8_t vals[SOUND_DIAG_CODEC_REGS * 2];
    uint8_t count = 0;
    if (s_codec_pending && sound_comm_poll_diag_codec(&ok, vals, &count)) {
        s_codec_pending = false;
        s_codec_ok = ok;
        s_codec_count = count;
        memcpy(s_codec_vals, vals, sizeof(s_codec_vals));
        s_ui_dirty = true;
    }
    if (s_codec_pending && (now - s_codec_last_tx_ms) >= DIAG_CODEC_RETRY_MS) {
        if (s_codec_tries < DIAG_CODEC_MAX_TRIES) {
            s_codec_tries++;
            s_codec_last_tx_ms = now;
            sound_comm_diag_codec();
        } else {
            s_codec_pending = false;
            s_codec_timeout = true;
            s_ui_dirty = true;
        }
    }

    /* Test tone result. */
    uint8_t attempts = 0;
    uint16_t peak_l = 0, peak_r = 0;
    if (s_tone_pending && sound_comm_poll_diag_tone(&ok, &peak, &usb_stream,
                                                    &attempts, &peak_l,
                                                    &peak_r)) {
        s_tone_pending = false;
        s_tone_ok = ok;
        s_tone_peak = peak;
        s_tone_peak_l = peak_l;
        s_tone_peak_r = peak_r;
        s_tone_usb = usb_stream;
        s_tone_attempts = attempts;
        s_ui_dirty = true;
    }
    if (s_tone_pending && (now - s_tone_last_tx_ms) >= DIAG_TONE_TIMEOUT_MS) {
        s_tone_pending = false;
        s_tone_timeout = true;
        s_ui_dirty = true;
    }

    /* Motor electrical replies (Board B): one per motor, retried while a
     * motor is still missing (the measurement parks the FOC loops). */
    uint8_t elec_motor = 0, elec_ok = 0;
    uint16_t elec_resp[3];
    while (motor_comm_poll_diag_motor_drive(&elec_motor, &elec_ok,
                                            elec_resp)) {
        if (elec_motor < 2) {
            s_elec_recv[elec_motor] = true;
            s_elec_ok[elec_motor] = elec_ok;
            for (int k = 0; k < 3; k++) {
                s_elec_resp[elec_motor][k] = elec_resp[k];
            }
        }
        s_ui_dirty = true;
    }
    if (s_elec_pending && s_elec_recv[0] && s_elec_recv[1]) {
        s_elec_pending = false;
        diag_restore_knobs(s_elec_start_angle);
        s_ui_dirty = true;
    }
    if (s_elec_pending && (now - s_elec_last_tx_ms) >= DIAG_ELEC_TIMEOUT_MS) {
        s_elec_last_tx_ms = now;
        if (s_elec_tries < DIAG_ELEC_MAX_TRIES) {
            s_elec_tries++;
            if (!s_elec_recv[0]) motor_comm_diag_motor_drive(0);
            if (!s_elec_recv[1]) motor_comm_diag_motor_drive(1);
        } else {
            s_elec_pending = false;
            s_elec_timeout = true;
            diag_restore_knobs(s_elec_start_angle);
            s_ui_dirty = true;
        }
    }

    /* SD speed test reply (Board C). */
    bool sd_mounted = false;
    uint8_t sd_ok = 0, sd_verified = 0;
    uint16_t sd_wr = 0, sd_rd = 0, sd_size = 0, sd_free = 0;
    if (s_sd_pending && sound_comm_poll_diag_sd(&sd_mounted, &sd_ok, &sd_wr,
                                                &sd_rd, &sd_size, &sd_verified,
                                                &sd_free)) {
        s_sd_pending = false;
        s_sd_recv = true;
        s_sd_mounted = sd_mounted;
        s_sd_ok = sd_ok;
        s_sd_wr_kbps = sd_wr;
        s_sd_rd_kbps = sd_rd;
        s_sd_size_kb = sd_size;
        s_sd_verified = sd_verified;
        s_sd_free_mb = sd_free;
        s_ui_dirty = true;
    }
    if (s_sd_pending && (now - s_sd_last_tx_ms) >= DIAG_SD_TIMEOUT_MS) {
        s_sd_last_tx_ms = now;
        if (s_sd_tries < 2) {
            s_sd_tries++;
            sound_comm_diag_sd(DIAG_SD_SIZE_KB);
        } else {
            s_sd_pending = false;
            s_sd_timeout = true;
            s_ui_dirty = true;
        }
    }

    /* Periodic refresh for live panels. */
    bool dynamic = (s_step == DIAG_STEP_USB || s_step == DIAG_STEP_MOTOR ||
                    s_step == DIAG_STEP_TONE || s_step == DIAG_STEP_CODEC ||
                    s_step == DIAG_STEP_MOTOR_DRIVE || s_step == DIAG_STEP_SD);
    if (dynamic && (now - s_last_dyn_ui_ms) >= 250) {
        s_last_dyn_ui_ms = now;
        s_ui_dirty = true;
    }

    if (s_ui_dirty || (now - s_last_ui_ms) >= 500) {
        s_ui_dirty = false;
        s_last_ui_ms = now;
        diag_ui_refresh();
    }
}
