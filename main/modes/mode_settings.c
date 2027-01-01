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
#include "hw/power_in_midi.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <math.h>
#include <stdio.h>
#include <string.h>


static const char *TAG = "SYNTH";

/* ── Settings navigation state ─────────────────── */
int    s_settings_cursor = 0;
static bool s_settings_editing = false;
bool   s_calibration_active = false;

/* Row labels.  Mic Gain is NOT here — the USB MIC page (Beat & Sampler →
 * loader → AUX3) owns the input-gain knob (same persisted value). */
static const char *s_settings_names[SETTINGS_ITEM_COUNT] = {
    "USB-Audio", "Dual Audio Output", "LED Brightness", "Set Disc Zero Point",
    "Diagnostics", "Firmware Update", "Developer"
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
    SET_ROW_DEVELOPER
};

/* Developer sub-page (Settings → Developer): MIDI Clock and Debug Mode. */
enum {
    DEV_ROW_MIDI_CLOCK = 0,
    DEV_ROW_DEBUG_MODE
};
#define DEV_ITEM_COUNT 2
static const char *s_dev_names[DEV_ITEM_COUNT] = {
    "MIDI Clock", "Debug Mode"
};

/* ── UI objects (set by settings_page_create) ────── */
struct _lv_obj_t *s_settings_labels[SETTINGS_ITEM_COUNT] = { NULL };  /* name labels */

/* ── Layout — Montserrat 22 on a 35 px pitch: four rows fit the 142 px
 * screen while the list has seven, so it lives in a clipped viewport whose
 * content slides to keep the teal selection bar centred, with a thin scroll
 * thumb on the right edge.  The Developer sub-page reuses the geometry. ── */
#define SET_ROW_H     35
#define SET_ROW_Y0    0
#define SET_ROW_X     2
#define SET_ROW_W     (LCD_H_RES - 8)   /* leaves the right strip for the thumb */
#define SET_BAR_Y     2
#define SET_BAR_H     (SET_ROW_H - 4)
#define SET_VAL_W     140               /* right-aligned value column in the bar */
#define SET_NAME_X    (SET_ROW_X + 8)
#define SET_VAL_RIGHT (SET_ROW_X + SET_ROW_W - 8)
#define SET_FONT      (&lv_font_montserrat_22)
#define SET_CONTENT_H (SETTINGS_ITEM_COUNT * SET_ROW_H)
#define SET_TRACK_X   (LCD_H_RES - 4)
#define SET_TRACK_W   3
#define SET_TRACK_Y0  2
#define SET_TRACK_H   (LCD_V_RES - 2 * SET_TRACK_Y0)
#define DEV_Y0        ((LCD_V_RES - DEV_ITEM_COUNT * SET_ROW_H) / 2)

#define C_ROW_SEL_BG   0x123A2C
#define C_ROW_SEL_BOR  0x00FFCC
#define C_TEXT_IDLE    0x7A7F8C
#define C_TEXT_SEL     0x00FFCC
#define C_AMBER        0xFFD700
#define C_TRACK        0x2F7F6C

static lv_obj_t *s_settings_vals[SETTINGS_ITEM_COUNT] = { NULL };
static lv_obj_t *s_settings_page    = NULL;
static lv_obj_t *s_settings_view    = NULL;   /* clipped 142 px viewport */
static lv_obj_t *s_settings_content = NULL;   /* rows, moved to scroll */
static lv_obj_t *s_settings_hl      = NULL;   /* sliding selection bar */
static lv_obj_t *s_settings_sbar    = NULL;   /* scroll thumb */

/* ── Developer sub-page objects/state ───────────── */
static lv_obj_t *s_dev_root   = NULL;
static lv_obj_t *s_dev_hl     = NULL;
static lv_obj_t *s_dev_labels[DEV_ITEM_COUNT] = { NULL };
static lv_obj_t *s_dev_vals[DEV_ITEM_COUNT]   = { NULL };
static bool      s_dev_active    = false;
static int       s_dev_cursor    = 0;
static int       s_dev_last_m0   = -1;
static bool      s_dev_prev_aux1 = false;
static bool      s_dev_prev_back = false;
static char      s_dev_shown[DEV_ITEM_COUNT][16];

/* ── Sliding selection bar ────────────────────────
 * M0's angle is relayed from the octave-poll task (~50 Hz) and the bar
 * rides the disc between detents.  The list is linear on screen, so the
 * bar is clamped to the first/last row and jumps across the 0 <-> last
 * seam together with the cursor — sweeping across the list while the
 * cursor/AUX1 already sit on the seam row misreads as an offset. */
#define SET_GLIDE_PERIOD_MS  10
#define SET_TRACK_DEADBAND   0.02f

static lv_timer_t *s_settings_glide = NULL;
static float    s_sel_m0_deg     = 0.0f;
static bool     s_sel_m0_valid   = false;
static float    s_sel_pos        = 0.0f;   /* bar position, in rows */
static bool     s_sel_reposition = true;   /* land on the disc on next tick */
static volatile bool s_ui_refresh_pending = false;

static void settings_refresh_locked(void);

/* ── Settings values ────────────────────────────── */
uint8_t s_setting_brightness  = 80;

/* ── Motor tracking ─────────────────────────────── */
static int s_last_m0_detent = -1;
static int s_last_m1_detent = -1;
static int64_t s_entry_guard_us = 0;   /* both discs: mode entry park */

/* ── Extern synth state (needed to save values) ── */
extern synth_state_t s_synth_state;

/* ═══════════════════════════════════════════════════
 *  Public API
 * ═══════════════════════════════════════════════════ */

void settings_track_angle(float m0_deg)
{
    if (!(m0_deg >= 0.0f && m0_deg < 360.0f)) {
        /* Written so a NaN (bad frame) cannot poison the bar position. */
        s_sel_m0_valid = false;
        return;
    }
    s_sel_m0_deg   = m0_deg;
    s_sel_m0_valid = true;
}

/* Runs in the LVGL task (timer created by settings_page_create), so it may
 * touch objects directly.  It tracks M0's angle every tick and only moves
 * the bar while it actually changes. */
static void settings_glide_cb(lv_timer_t *timer)
{
    (void)timer;
    /* A refresh requested while the LVGL task held the lock is applied here
     * (LVGL task context, lock already held) instead of being dropped. */
    if (s_ui_refresh_pending) {
        s_ui_refresh_pending = false;
        settings_refresh_locked();
    }
    if (!s_settings_hl || !s_settings_page) return;
    if (lv_obj_has_flag(s_settings_page, LV_OBJ_FLAG_HIDDEN)) return;
    if (s_dev_active) return;   /* main list is hidden behind the sub-page */

    float pos;
    if (s_sel_m0_valid && !s_calibration_active &&
        esp_timer_get_time() >= s_entry_guard_us) {
        /* Notch N is centred on row N; while calibrating both discs are
         * free-spinning, and during the entry guard the discs are still on
         * their way to the home notch, so the bar stays on the cursor. */
        const float step = 360.0f / (float)SETTINGS_ITEM_COUNT;
        pos = s_sel_m0_deg / step;
        /* Angles just below 360° belong to the first row's detent: the disc
         * parks a fraction short of a full turn on row 0. */
        if (pos >= (float)SETTINGS_ITEM_COUNT - 0.5f) {
            pos -= (float)SETTINGS_ITEM_COUNT;
        }
        if (pos < 0.0f) pos = 0.0f;
        if (pos > (float)(SETTINGS_ITEM_COUNT - 1)) {
            pos = (float)(SETTINGS_ITEM_COUNT - 1);
        }
    } else {
        pos = (float)s_settings_cursor;
    }

    if (s_sel_reposition) {
        /* First tick after the page opened: land on the disc instead of
         * sweeping there from the previous session's position. */
        s_sel_pos        = pos;
        s_sel_reposition = false;
    } else {
        float delta = pos - s_sel_pos;
        if (delta > SET_TRACK_DEADBAND || delta < -SET_TRACK_DEADBAND) {
            s_sel_pos = pos;                          /* realtime tracking */
        }
    }

    /* Rounded, not truncated: integer positions would bias the bar upwards. */
    lv_coord_t bar_y = SET_ROW_Y0 +
                       (lv_coord_t)(s_sel_pos * SET_ROW_H +
                                    (s_sel_pos >= 0.0f ? 0.5f : -0.5f));
    lv_obj_set_y(s_settings_hl, bar_y + SET_BAR_Y);

    /* Scroll the row content so the bar stays centred in the 142 px
     * viewport, clamped at both ends of the list. */
    const int32_t max_scroll = SET_CONTENT_H - LCD_V_RES;
    int32_t scroll = (int32_t)bar_y + SET_ROW_H / 2 - LCD_V_RES / 2;
    if (scroll < 0) scroll = 0;
    if (scroll > max_scroll) scroll = max_scroll;
    if (s_settings_content) lv_obj_set_y(s_settings_content, -scroll);

    if (s_settings_sbar && max_scroll > 0) {
        lv_coord_t thumb_h = (lv_coord_t)((LCD_V_RES * LCD_V_RES) /
                                          SET_CONTENT_H);
        if (thumb_h < 16) thumb_h = 16;
        lv_coord_t travel = SET_TRACK_H - thumb_h;
        lv_obj_set_size(s_settings_sbar, SET_TRACK_W, thumb_h);
        lv_obj_set_y(s_settings_sbar,
                     SET_TRACK_Y0 +
                         (lv_coord_t)((int32_t)scroll * travel / max_scroll));
    }
}

static lv_obj_t *settings_make_row_bar(lv_obj_t *parent, lv_coord_t y)
{
    lv_obj_t *bar = lv_obj_create(parent);
    lv_obj_set_size(bar, SET_ROW_W, SET_BAR_H);
    lv_obj_set_pos(bar, SET_ROW_X, y);
    lv_obj_set_style_bg_color(bar, lv_color_hex(C_ROW_SEL_BG), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(bar, 1, 0);
    lv_obj_set_style_border_color(bar, lv_color_hex(C_ROW_SEL_BOR), 0);
    lv_obj_set_style_pad_all(bar, 0, 0);
    lv_obj_set_style_radius(bar, 6, 0);
    lv_obj_set_style_shadow_width(bar, 0, 0);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(bar, LV_SCROLLBAR_MODE_OFF);
    return bar;
}

static void settings_make_row_pair(lv_obj_t *parent, lv_coord_t y,
                                   const char *name,
                                   lv_obj_t **name_out, lv_obj_t **val_out)
{
    *name_out = lv_label_create(parent);
    lv_label_set_text(*name_out, name);
    lv_obj_set_style_text_color(*name_out, lv_color_hex(C_TEXT_IDLE), 0);
    lv_obj_set_style_text_font(*name_out, SET_FONT, 0);
    lv_obj_set_pos(*name_out, SET_NAME_X, y);

    /* Value (right-aligned in its own column inside the bar) */
    *val_out = lv_label_create(parent);
    lv_label_set_text(*val_out, " ");
    lv_obj_set_style_text_color(*val_out, lv_color_hex(C_TEXT_IDLE), 0);
    lv_obj_set_style_text_font(*val_out, SET_FONT, 0);
    lv_obj_set_width(*val_out, SET_VAL_W);
    lv_obj_set_style_text_align(*val_out, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_long_mode(*val_out, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_pos(*val_out, SET_VAL_RIGHT - SET_VAL_W, y);
}

void settings_page_create(lv_obj_t *parent)
{
    s_settings_page = parent;

    /* Clipped 142 px viewport; the row content below is moved vertically to
     * scroll.  LVGL clips children to their parent by default (no
     * LV_OBJ_FLAG_OVERFLOW_VISIBLE), so rows roll in and out of view. */
    s_settings_view = lv_obj_create(parent);
    lv_obj_set_size(s_settings_view, LCD_H_RES, LCD_V_RES);
    lv_obj_set_pos(s_settings_view, 0, 0);
    lv_obj_set_style_bg_opa(s_settings_view, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_settings_view, 0, 0);
    lv_obj_set_style_pad_all(s_settings_view, 0, 0);
    lv_obj_set_style_radius(s_settings_view, 0, 0);
    lv_obj_set_style_shadow_width(s_settings_view, 0, 0);
    lv_obj_set_scrollbar_mode(s_settings_view, LV_SCROLLBAR_MODE_OFF);
    lv_obj_clear_flag(s_settings_view, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(s_settings_view, LV_OBJ_FLAG_CLICKABLE);

    s_settings_content = lv_obj_create(s_settings_view);
    lv_obj_set_size(s_settings_content, LCD_H_RES, SET_CONTENT_H);
    lv_obj_set_pos(s_settings_content, 0, 0);
    lv_obj_set_style_bg_opa(s_settings_content, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_settings_content, 0, 0);
    lv_obj_set_style_pad_all(s_settings_content, 0, 0);
    lv_obj_set_style_radius(s_settings_content, 0, 0);
    lv_obj_set_style_shadow_width(s_settings_content, 0, 0);
    lv_obj_set_scrollbar_mode(s_settings_content, LV_SCROLLBAR_MODE_OFF);
    lv_obj_clear_flag(s_settings_content, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(s_settings_content, LV_OBJ_FLAG_CLICKABLE);

    /* Selection bar first so it draws behind the row labels; like the Fn
     * overlay it is the only highlight — the rows themselves are transparent. */
    s_settings_hl = settings_make_row_bar(s_settings_content,
                                          SET_ROW_Y0 + SET_BAR_Y);

    const lv_coord_t row_lh = lv_font_get_line_height(SET_FONT);
    for (int i = 0; i < SETTINGS_ITEM_COUNT; i++) {
        lv_coord_t y = SET_ROW_Y0 + i * SET_ROW_H + (SET_ROW_H - row_lh) / 2;
        settings_make_row_pair(s_settings_content, y, s_settings_names[i],
                               &s_settings_labels[i], &s_settings_vals[i]);
    }

    /* Thin scroll thumb on the page (not scrolled with the content). */
    s_settings_sbar = lv_obj_create(parent);
    lv_obj_set_size(s_settings_sbar, SET_TRACK_W, 24);
    lv_obj_set_pos(s_settings_sbar, SET_TRACK_X, SET_TRACK_Y0);
    lv_obj_set_style_bg_color(s_settings_sbar, lv_color_hex(C_TRACK), 0);
    lv_obj_set_style_bg_opa(s_settings_sbar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_settings_sbar, 0, 0);
    lv_obj_set_style_pad_all(s_settings_sbar, 0, 0);
    lv_obj_set_style_radius(s_settings_sbar, 2, 0);
    lv_obj_set_style_shadow_width(s_settings_sbar, 0, 0);
    lv_obj_clear_flag(s_settings_sbar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(s_settings_sbar, LV_OBJ_FLAG_CLICKABLE);

    /* Developer sub-page — opaque overlay covering the settings list. */
    s_dev_root = lv_obj_create(parent);
    lv_obj_set_size(s_dev_root, LCD_H_RES, LCD_V_RES);
    lv_obj_set_pos(s_dev_root, 0, 0);
    lv_obj_set_style_bg_color(s_dev_root, lv_color_hex(0x0a0a0e), 0);
    lv_obj_set_style_bg_opa(s_dev_root, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_dev_root, 0, 0);
    lv_obj_set_style_pad_all(s_dev_root, 0, 0);
    lv_obj_set_style_radius(s_dev_root, 0, 0);
    lv_obj_set_style_shadow_width(s_dev_root, 0, 0);
    lv_obj_set_scrollbar_mode(s_dev_root, LV_SCROLLBAR_MODE_OFF);
    lv_obj_clear_flag(s_dev_root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_dev_root, LV_OBJ_FLAG_HIDDEN);

    s_dev_hl = settings_make_row_bar(s_dev_root, DEV_Y0 + SET_BAR_Y);
    for (int i = 0; i < DEV_ITEM_COUNT; i++) {
        lv_coord_t y = DEV_Y0 + i * SET_ROW_H + (SET_ROW_H - row_lh) / 2;
        settings_make_row_pair(s_dev_root, y, s_dev_names[i],
                               &s_dev_labels[i], &s_dev_vals[i]);
    }

    s_settings_glide = lv_timer_create(settings_glide_cb,
                                       SET_GLIDE_PERIOD_MS, NULL);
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

/* M1 is a 101-detent knob: notch N sits at N * 360/101 degrees.  A snap
 * target must be that exact centre — value * 3.6° lands between the notch
 * centres (50 % sits on the 50|51 boundary, 100 % is notch 0), which makes
 * the detent spring hunt and the brightness flip while it settles. */
#define SETTINGS_M1_DETENTS  101
#define SET_M1_SNAP_RETRY_US    150000
#define SET_M1_SNAP_MAX_US     1500000
#define SET_M1_SNAP_NEAR_DEG     1.0f
#define SET_M1_SNAP_VEL_DEG_S    8.0f
#define SET_M1_SNAP_STABLE_TICKS 4
#define SET_M1_RELEASE_SETTLE_US 300000

static bool     s_m1_snap_pending       = false;
static int64_t  s_m1_snap_at_us         = 0;
static int64_t  s_m1_settle_us          = 0;   /* M1 only: it is being snapped */
static bool     s_m1_track_active       = false;
static int64_t  s_m1_track_start_us     = 0;
static int64_t  s_m1_track_last_send_us = 0;
static uint16_t s_m1_track_target_cd    = 0;
static int      s_m1_track_stable       = 0;

/* M0 snap used when entering and leaving the Developer sub-page. */
enum { SET_SNAP_NONE = 0, SET_SNAP_M0 };
#define SET_SNAP_RETRY_US   150000
#define SET_SNAP_SETTLE_US  1200000
static int      s_snap_phase        = SET_SNAP_NONE;
static int64_t  s_snap_start_us     = 0;
static int64_t  s_snap_last_send_us = 0;
static uint16_t s_snap_target_cd    = 0;
static uint16_t s_snap_detents      = 0;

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

static uint16_t settings_m1_value_cd(uint8_t value)
{
    if (value > 100) value = 100;
    return (uint16_t)(((uint32_t)value * 36000u + SETTINGS_M1_DETENTS / 2) /
                      SETTINGS_M1_DETENTS);
}

/* Release the position spring only when the disc is at rest on the target
 * notch; cutting it mid-travel hands the detent law a moving rotor and the
 * fine-detent spring then rings (wobbles) for seconds. */
static void settings_m1_track_release(void)
{
    s_m1_track_active = false;
    motor_comm_set_mode(1, MOTOR_MODE_DETENT);
    motor_comm_set_detents(1, SETTINGS_M1_DETENTS);
    s_m1_settle_us = esp_timer_get_time() + SET_M1_RELEASE_SETTLE_US;
}

static void settings_snap_m1(void)
{
    if (!settings_row_is_knob(s_settings_cursor)) return;
    int64_t now = esp_timer_get_time();
    uint16_t target = settings_m1_value_cd(settings_row_value(s_settings_cursor));
    s_m1_track_active       = true;
    s_m1_track_start_us     = now;
    s_m1_track_last_send_us = now;
    s_m1_track_target_cd    = target;
    s_m1_track_stable       = 0;
    motor_comm_set_mode(1, MOTOR_MODE_DETENT);
    motor_comm_set_detents(1, SETTINGS_M1_DETENTS);
    motor_comm_set_angle(1, target);
    s_m1_settle_us = now + SET_M1_SETTLE_US;
}

static void settings_m1_track_tick(void)
{
    if (!s_m1_track_active) return;
    if (synthesizer_app_get_mode() != SYNTH_MODE_SETTINGS ||
        synthesizer_app_nav_busy()) {
        /* Another page/mode took the motors: hand M1 back to detents. */
        settings_m1_track_release();
        return;
    }
    int64_t now = esp_timer_get_time();
    if (now - s_m1_track_last_send_us >= SET_M1_SNAP_RETRY_US) {
        s_m1_track_last_send_us = now;
        motor_comm_set_angle(1, s_m1_track_target_cd);
    }

    float deg = 0.0f, vel = 0.0f;
    motor_comm_get_angle_f(1, &deg);
    motor_comm_get_velocity_f(1, &vel);
    float diff = deg - (float)s_m1_track_target_cd / 100.0f;
    if (diff > 180.0f) diff -= 360.0f;
    if (diff < -180.0f) diff += 360.0f;
    bool near = fabsf(diff) <= SET_M1_SNAP_NEAR_DEG;
    bool still = fabsf(vel) <= SET_M1_SNAP_VEL_DEG_S;
    if (near && still) {
        if (++s_m1_track_stable >= SET_M1_SNAP_STABLE_TICKS) {
            settings_m1_track_release();
            return;
        }
    } else {
        s_m1_track_stable = 0;
    }
    if (now - s_m1_track_start_us >= SET_M1_SNAP_MAX_US) {
        settings_m1_track_release();
    }
}

void settings_mode_enter(void)
{
    s_settings_cursor = 0;
    s_settings_editing = false;
    s_setting_brightness = s_synth_state.led_brightness;
    s_calibration_active = false;
    s_dev_active = false;
    s_dev_cursor = 0;
    s_dev_last_m0 = -1;
    s_snap_phase = SET_SNAP_NONE;
    s_m1_track_active = false;
    s_last_m0_detent = -1;
    s_last_m1_detent = -1;
    /* The mode-entry sequence parks both discs a second from now, so the snap
     * onto the first row's value is deferred past that. */
    s_m1_snap_pending = true;
    s_m1_snap_at_us   = esp_timer_get_time() + SET_M1_SNAP_DELAY_US;
    s_m1_settle_us    = s_m1_snap_at_us + SET_M1_SETTLE_US;
    s_entry_guard_us  = s_m1_settle_us;
    s_sel_pos         = 0.0f;
    s_sel_reposition  = true;          /* land the bar on the disc */
    if (lvgl_port_lock(0)) {
        if (s_dev_root) lv_obj_add_flag(s_dev_root, LV_OBJ_FLAG_HIDDEN);
        if (s_settings_view) lv_obj_remove_flag(s_settings_view, LV_OBJ_FLAG_HIDDEN);
        if (s_settings_sbar) lv_obj_remove_flag(s_settings_sbar, LV_OBJ_FLAG_HIDDEN);
        lvgl_port_unlock();
    }
    settings_refresh_ui();
}

/* ═══════════════════════════════════════════════════
 *  Developer sub-page (Settings → Developer)
 *  Rows: MIDI Clock (Internal / Send / External) and Debug Mode (ON / OFF).
 *  M0 selects the row while the sub-page is open; AUX1 changes the value,
 *  AUX2 or Fn returns to the Settings list.
 * ═══════════════════════════════════════════════════ */

bool settings_developer_is_active(void)
{
    return s_dev_active;
}

bool settings_developer_snap_active(void)
{
    return s_snap_phase != SET_SNAP_NONE;
}

/* ── M0 snap for the Developer sub-page ───────────
 * Entering parks M0 on its row 0, leaving parks it back on the Settings
 * Developer row.  Board B drops a SET_ANGLE that arrives during its grab
 * cooldown and its auto-position timeout can fall back to detents mid-travel,
 * so the command is re-sent every 150 ms and the new detent grid is only
 * armed after the disc has arrived — the same pattern as the Fn overlay's
 * nav_m0_snap in synthesizer_app.c. */
static void settings_m0_snap_begin(uint16_t target_cd, uint16_t detents)
{
    motor_comm_set_mode(0, MOTOR_MODE_DETENT);
    motor_comm_set_detents(0, detents);
    motor_comm_set_angle(0, target_cd);
    s_snap_phase        = SET_SNAP_M0;
    s_snap_start_us     = esp_timer_get_time();
    s_snap_last_send_us = s_snap_start_us;
    s_snap_target_cd    = target_cd;
    s_snap_detents      = detents;
}

static void settings_m0_snap_tick(void)
{
    if (s_snap_phase == SET_SNAP_NONE) return;
    int64_t now = esp_timer_get_time();
    if (now - s_snap_start_us >= SET_SNAP_SETTLE_US) {
        s_snap_phase = SET_SNAP_NONE;
        motor_comm_set_mode(0, MOTOR_MODE_DETENT);
        motor_comm_set_detents(0, s_snap_detents);
        return;
    }
    if (now - s_snap_last_send_us >= SET_SNAP_RETRY_US) {
        s_snap_last_send_us = now;
        motor_comm_set_angle(0, s_snap_target_cd);
    }
}

void settings_developer_open(void)
{
    if (s_dev_active) return;
    s_dev_active = true;
    s_dev_cursor = 0;
    s_dev_last_m0 = -1;
    s_dev_prev_aux1 = true;   /* AUX1 is still held from opening the row */
    s_dev_prev_back = false;

    if (lvgl_port_lock(0)) {
        if (s_settings_view) lv_obj_add_flag(s_settings_view, LV_OBJ_FLAG_HIDDEN);
        if (s_settings_sbar) lv_obj_add_flag(s_settings_sbar, LV_OBJ_FLAG_HIDDEN);
        if (s_dev_root) lv_obj_remove_flag(s_dev_root, LV_OBJ_FLAG_HIDDEN);
        if (s_dev_hl) lv_obj_set_y(s_dev_hl, DEV_Y0 + SET_BAR_Y);
        lvgl_port_unlock();
    }
    /* Two rows: M0 gets two detents and parks on row 0 for this page. */
    settings_m0_snap_begin(0, DEV_ITEM_COUNT);
    settings_refresh_ui();
    ESP_LOGI(TAG, "Developer page open");
}

void settings_developer_close(void)
{
    if (!s_dev_active) return;
    s_dev_active = false;
    s_settings_cursor = SET_ROW_DEVELOPER;
    s_sel_pos = (float)s_settings_cursor;
    s_sel_reposition = true;
    s_m1_snap_pending = false;
    s_last_m0_detent = -1;
    s_last_m1_detent = -1;
    /* Keep the bar on the Developer row while M0 travels back to notch 6. */
    s_entry_guard_us = esp_timer_get_time() + SET_ENTER_GUARD_US;

    if (lvgl_port_lock(0)) {
        if (s_dev_root) lv_obj_add_flag(s_dev_root, LV_OBJ_FLAG_HIDDEN);
        if (s_settings_view) lv_obj_remove_flag(s_settings_view, LV_OBJ_FLAG_HIDDEN);
        if (s_settings_sbar) lv_obj_remove_flag(s_settings_sbar, LV_OBJ_FLAG_HIDDEN);
        lvgl_port_unlock();
    }
    /* Back to the seven-row Settings grid, parked on the Developer row. */
    settings_m0_snap_begin((uint16_t)((uint32_t)SET_ROW_DEVELOPER * 36000u /
                                      SETTINGS_ITEM_COUNT),
                           SETTINGS_ITEM_COUNT);
    settings_refresh_ui();
    ESP_LOGI(TAG, "Developer page closed");
}

static void settings_developer_handle_aux1(void)
{
    if (!s_dev_active) return;
    switch (s_dev_cursor) {
    case DEV_ROW_MIDI_CLOCK:
        midi_clock_cycle(1);
        break;
    case DEV_ROW_DEBUG_MODE: {
        bool on = !power_in_midi_debug_mode_enabled();
        power_in_midi_set_debug_mode(on);
        ESP_LOGI(TAG, "Debug Mode -> %s", on ? "ON" : "OFF");
        break;
    }
    default:
        break;
    }
    settings_refresh_ui();
}

void settings_developer_update_buttons(bool fn, bool aux1, bool aux2, bool aux3)
{
    (void)aux3;
    if (!s_dev_active) return;

    bool back = aux2 || fn;
    if (back && !s_dev_prev_back) settings_developer_close();
    s_dev_prev_back = back;

    if (aux1 && !s_dev_prev_aux1 && s_dev_active) {
        settings_developer_handle_aux1();
    }
    s_dev_prev_aux1 = aux1;
}

void settings_developer_tick(void)
{
    if (s_snap_phase != SET_SNAP_NONE &&
        (synthesizer_app_get_mode() != SYNTH_MODE_SETTINGS ||
         synthesizer_app_nav_busy())) {
        /* The Fn overlay or another mode has taken M0: stop the snap. */
        s_snap_phase = SET_SNAP_NONE;
    } else {
        settings_m0_snap_tick();
    }
    settings_m1_track_tick();
    if (!s_dev_active) return;
    static int64_t s_next_us = 0;
    int64_t now = esp_timer_get_time();
    if (now < s_next_us) return;
    s_next_us = now + 250000;

    char mc[16];
    snprintf(mc, sizeof(mc), "%s", midi_clock_label());
    const char *dbg = power_in_midi_debug_mode_enabled() ? "ON" : "OFF";
    if (strcmp(mc, s_dev_shown[DEV_ROW_MIDI_CLOCK]) != 0 ||
        strcmp(dbg, s_dev_shown[DEV_ROW_DEBUG_MODE]) != 0) {
        settings_refresh_ui();
    }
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
    if (s_dev_active) { settings_developer_handle_aux1(); return; }
    switch (s_settings_cursor) {
    case SET_ROW_USB_AUDIO:   settings_toggle_usb_audio();   break;
    case SET_ROW_DUAL_OUT:    settings_toggle_dual_out();    break;
    case SET_ROW_CALIBRATION: settings_enter_calibration();  break;
    case SET_ROW_DIAGNOSTICS: diag_mode_enter();             break;
    case SET_ROW_FIRMWARE:    fw_page_open();                break;
    case SET_ROW_DEVELOPER:   settings_developer_open();     break;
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
    if (s_dev_active) { settings_developer_handle_aux1(); return; }
    if (s_settings_cursor == SET_ROW_DIAGNOSTICS) { diag_mode_enter(); return; }
    if (s_settings_cursor == SET_ROW_FIRMWARE)    { fw_page_open();    return; }
    if (s_settings_cursor == SET_ROW_DEVELOPER)   { settings_developer_open(); return; }
    if (s_settings_cursor == SET_ROW_USB_AUDIO)   settings_toggle_usb_audio();
    if (s_settings_cursor == SET_ROW_DUAL_OUT)    settings_toggle_dual_out();
}

bool settings_is_calibrating(void)
{
    return s_calibration_active;
}

void settings_debug_dump(void)
{
    ESP_LOGI(TAG, "SETTINGS? cursor=%d dev=%d cal=%d sel_pos=%.2f "
             "m0_deg=%.1f m0_valid=%d guard=%d",
             s_settings_cursor, (int)s_dev_active, (int)s_calibration_active,
             (double)s_sel_pos, (double)s_sel_m0_deg, (int)s_sel_m0_valid,
             (int)(esp_timer_get_time() < s_entry_guard_us));
}

/* Called with the LVGL lock held. */
static void settings_dev_refresh_locked(void)
{
    if (!s_dev_labels[0] || !s_dev_vals[0]) return;

    char mc[16];
    snprintf(mc, sizeof(mc), "%s", midi_clock_label());
    const char *vals[DEV_ITEM_COUNT] = {
        mc,
        power_in_midi_debug_mode_enabled() ? "ON" : "OFF",
    };
    for (int i = 0; i < DEV_ITEM_COUNT; i++) {
        bool sel = (i == s_dev_cursor);
        lv_label_set_text(s_dev_vals[i], vals[i]);
        lv_obj_set_style_text_color(s_dev_labels[i],
                                    lv_color_hex(sel ? C_TEXT_SEL : C_TEXT_IDLE), 0);
        lv_obj_set_style_text_color(s_dev_vals[i],
                                    lv_color_hex(sel ? C_TEXT_SEL : C_TEXT_IDLE), 0);
        snprintf(s_dev_shown[i], sizeof(s_dev_shown[i]), "%s", vals[i]);
    }
    if (s_dev_hl) {
        lv_obj_set_y(s_dev_hl, DEV_Y0 + s_dev_cursor * SET_ROW_H + SET_BAR_Y);
        lv_obj_set_style_border_color(s_dev_hl, lv_color_hex(C_ROW_SEL_BOR), 0);
    }
}

/* Called with the LVGL lock held. */
static void settings_refresh_locked(void)
{
    for (int i = 0; i < SETTINGS_ITEM_COUNT; i++) {
        if (s_settings_labels[i] == NULL || s_settings_vals[i] == NULL) continue;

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
            val_str = s_calibration_active ? "Fn = save" : "AUX1";
            break;
        case SET_ROW_DIAGNOSTICS:
        case SET_ROW_FIRMWARE:
        case SET_ROW_DEVELOPER:
            val_str = "AUX1";
            break;
        }
        lv_label_set_text(s_settings_vals[i], val_str);

        lv_obj_set_style_text_color(s_settings_labels[i],
                                    lv_color_hex(sel ? C_TEXT_SEL : C_TEXT_IDLE), 0);

        /* Calibration row: amber accents while active */
        uint32_t val_col = sel ? C_TEXT_SEL : C_TEXT_IDLE;
        if (i == SET_ROW_CALIBRATION && s_calibration_active) {
            val_col = C_AMBER;
        }
        lv_obj_set_style_text_color(s_settings_vals[i], lv_color_hex((int)val_col), 0);
    }

    /* Selection bar: amber while the discs are free for calibration. */
    if (s_settings_hl) {
        lv_obj_set_style_border_color(s_settings_hl,
                                      lv_color_hex(s_calibration_active
                                                       ? C_AMBER : C_ROW_SEL_BOR),
                                      0);
    }

    if (s_dev_active) settings_dev_refresh_locked();
}

void settings_refresh_ui(void)
{
    if (!lvgl_port_lock(0)) {
        /* The LVGL task is painting/flushing: let its glide timer apply the
         * refresh on the next tick instead of dropping it and leaving the
         * text highlight stale against the bar/cursor. */
        s_ui_refresh_pending = true;
        return;
    }
    s_ui_refresh_pending = false;
    settings_refresh_locked();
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

    /* Developer sub-page: M0 selects one of its two rows, M1 is unused.
     * Notches are ignored while the page's entry snap is moving the disc. */
    if (s_dev_active) {
        if (s_snap_phase != SET_SNAP_NONE) {
            /* Leave the baseline unset so the first frame after the snap
             * syncs the cursor with wherever the disc really rests. */
            s_dev_last_m0 = -1;
            return;
        }
        if (m0_notch != s_dev_last_m0) {
            s_dev_last_m0 = m0_notch;
            if (m0_notch < DEV_ITEM_COUNT && m0_notch != s_dev_cursor) {
                s_dev_cursor = m0_notch;
                settings_refresh_ui();
            }
        }
        return;
    }

    int64_t now = esp_timer_get_time();

    /* Deferred snap onto the first row's value (see settings_mode_enter). */
    if (s_m1_snap_pending && now >= s_m1_snap_at_us) {
        s_m1_snap_pending = false;
        settings_snap_m1();
    }

    /* Still inside the entry guard: track the discs but change nothing.
     * Leave the M0 baseline unset so the first frame after the guard syncs
     * the cursor (highlighted text + AUX1 target) with wherever the disc
     * really rests, even if the park did not land on row 0. */
    if (now < s_entry_guard_us) {
        s_last_m0_detent = -1;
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
