/*
 * mode_freeplay.c — Free Play mode handler
 * Extracted from synthesizer_app.c
 */
#include "mode_freeplay.h"
#include "core/patch_names.h"
#include "comm/motor_comm.h"
#include "comm/sound_comm.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <math.h>
#include <stdio.h>

static const char *TAG = "SYNTH";

/* ── UI labels (set by create_ui) ──────────────── */
lv_obj_t *s_fp_engine_label = NULL;
lv_obj_t *s_fp_octave_label = NULL;
lv_obj_t *s_fp_pitch_label  = NULL;

/* ── Patch browsing ────────────────────────────── */
#define NUM_PATCHES  258
static uint16_t s_current_patch = 0;
static int16_t  s_last_sound_fx  = -1;

/* ── M0 auto-positioning state ─────────────────── */
atomic_bool s_m0_manual_override = false;
int     s_held_note_count = 0;
static uint8_t s_held_midi_notes[12] = {0};
int64_t s_m0_cycle_dwell_us = 300000;
int     s_m0_cycle_idx = 0;
int64_t s_last_cycle_us = -1;

/* ── M1 expression role state ──────────────────── */
typedef enum { M1_BEND=0, M1_MOD, M1_FILTER, M1_RES, M1_ROLE_COUNT } m1_role_t;
static m1_role_t s_m1_role = M1_BEND;
static const char *s_m1_role_names[M1_ROLE_COUNT] = {"BEND","MOD","FILTER","RES"};
static int16_t s_m1_value = 0;
#define M1_BEND_TRAVEL_DEG          90.0f
#define M1_BEND_CENTER_DEADBAND_DEG 1.5f

/* ── Vibrant UI objects ────────────────────────── */
static lv_obj_t *s_fp_ui_root      = NULL;   /* hidden outside Free Play */
static lv_obj_t *s_fp_engine_chip  = NULL;   /* patch chip (shared w/ sampler) */
static lv_obj_t *s_fp_patch_lbl    = NULL;   /* "#123" inside chip */
static lv_obj_t *s_fp_role_chip    = NULL;   /* M1 role chip */
static lv_obj_t *s_fp_oct_cap      = NULL;   /* "OCT" caption */
static lv_obj_t *s_fp_oct_seg[5]   = { NULL };  /* octave meter segments */
static lv_obj_t *s_fp_val_bar      = NULL;   /* M1 value meter track */
static lv_obj_t *s_fp_val_fill     = NULL;   /* M1 value meter fill */
static lv_obj_t *s_fp_val_txt      = NULL;   /* M1 value text */
static int8_t    s_fp_last_octave  = -99;
static uint32_t  s_fp_accent_color = 0x00FFCC;

/* Per-role vibrant colours: BEND amber, MOD magenta, FILTER cyan, RES purple */
static const uint32_t s_fp_role_colors[M1_ROLE_COUNT] = {
    0xFFAA00, 0xFF55CC, 0x55CCFF, 0xAA88FF
};
/* Patch accent palette — cycles with the patch number */
static const uint32_t s_fp_patch_accents[6] = {
    0x00FFCC, 0xFFAA00, 0xFF55CC, 0x55CCFF, 0x88FF66, 0xAA88FF
};

/* Octave meter colours — match WS2812 `octave_to_rgb()` in board_led.c
 * (-2 purple, -1 deep blue, 0 white, +1 yellow, +2 orange); inactive = black */
static const uint32_t s_fp_oct_colors[5] = {
    0x640064, 0x001EB4, 0x787878, 0xB4B400, 0xC83C00
};

/* ── Helpers ───────────────────────────────────── */

static uint16_t key_octave_to_centideg(uint8_t note, int8_t octave)
{
    /* Physical octave detent centre = +octave*72° (Board B: new_oct = raw).
     * Notes are laid out AROUND the centre: C4 = centre-36°, F# = centre,
     * C5 = centre+36° — higher notes at higher angles (user-requested
     * direction), and every note stays inside its own ±36° octave band so
     * the octave detents keep reading the played octave after tracking. */
    int32_t cd = (int32_t)octave * 7200 + ((int32_t)note - 60) * 600 - 3600;
    while (cd < 0) cd += 36000;
    while (cd >= 36000) cd -= 36000;
    return (uint16_t)cd;
}

static void m0_update_position(uint8_t note, int8_t octave)
{
    if (s_m0_manual_override) return;
    uint16_t cd = key_octave_to_centideg(note, octave);
    motor_comm_set_angle_fast(0, cd);
}

static void m0_update_cycling(void)
{
    if (s_m0_manual_override || s_held_note_count == 0) return;
    extern int8_t s_key_octave[12];       /* per-key press-time octave */
    extern int8_t s_btn_c_high_octave;     /* C_HIGH press-time octave */
    for (int tries = 0; tries < 12; tries++) {
        s_m0_cycle_idx = (s_m0_cycle_idx + 1) % 12;
        uint8_t raw = s_held_midi_notes[s_m0_cycle_idx];
        if (raw != 0) {
            uint8_t key_note;
            int8_t  oct;
            if (raw == 13) {
                key_note = 72;
                oct = s_btn_c_high_octave;
            } else {
                uint8_t idx = raw - 1;   /* 0..11 */
                key_note = 59 + raw;
                oct = s_key_octave[idx];
            }
            m0_update_position(key_note, oct);
            return;
        }
    }
}

/* ── Public API ─────────────────────────────────── */

/* ── UI helpers ─────────────────────────────────── */

static lv_obj_t *fp_make_rect(lv_obj_t *parent, lv_coord_t x, lv_coord_t y,
                              lv_coord_t w, lv_coord_t h, uint32_t bg,
                              uint32_t bord)
{
    lv_obj_t *r = lv_obj_create(parent);
    lv_obj_set_size(r, w, h);
    lv_obj_set_pos(r, x, y);
    lv_obj_set_style_bg_color(r, lv_color_hex((int)bg), 0);
    lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(r, 1, 0);
    lv_obj_set_style_border_color(r, lv_color_hex((int)bord), 0);
    lv_obj_set_style_pad_all(r, 0, 0);
    lv_obj_set_style_radius(r, 6, 0);
    lv_obj_clear_flag(r, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(r, LV_SCROLLBAR_MODE_OFF);
    return r;
}

/* Recolour octave meter with WS2812 colours (LVGL lock held) */
static void fp_ui_oct_segments_locked(void)
{
    for (int i = 0; i < 5; i++) {
        if (!s_fp_oct_seg[i]) continue;
        bool act = (i == (int)s_fp_last_octave + 2);
        lv_obj_set_style_bg_color(s_fp_oct_seg[i],
            lv_color_hex((int)(act ? s_fp_oct_colors[i] : 0x000000)), 0);
        lv_obj_set_style_border_color(s_fp_oct_seg[i],
            lv_color_hex(act ? 0xFFFFFF : 0x2A3448), 0);
    }
}

/* Recolour engine chip border with patch accent (LVGL lock held) */
static void fp_ui_apply_accent_locked(void)
{
    s_fp_accent_color = s_fp_patch_accents[s_current_patch % 6];
    if (s_fp_engine_chip)
        lv_obj_set_style_border_color(s_fp_engine_chip,
                                      lv_color_hex((int)s_fp_accent_color), 0);
}

/* Recolour role chip / value bar for the active M1 role (locks LVGL) */
static void freeplay_ui_refresh_role(void)
{
    uint32_t c = s_fp_role_colors[s_m1_role];
    if (lvgl_port_lock(0)) {
        if (s_fp_role_chip)
            lv_obj_set_style_border_color(s_fp_role_chip, lv_color_hex((int)c), 0);
        if (s_fp_pitch_label) {
            lv_label_set_text(s_fp_pitch_label, s_m1_role_names[s_m1_role]);
            lv_obj_set_style_text_color(s_fp_pitch_label, lv_color_hex((int)c), 0);
        }
        if (s_fp_val_fill)
            lv_obj_set_style_bg_color(s_fp_val_fill, lv_color_hex((int)c), 0);
        if (s_fp_val_txt)
            lv_obj_set_style_text_color(s_fp_val_txt, lv_color_hex((int)c), 0);
        lvgl_port_unlock();
    }
}

void freeplay_ui_create(lv_obj_t *parent)
{
    /* Engine chip — centred horizontally (always visible) */
    s_fp_engine_chip = fp_make_rect(parent, 109, 0, 210, 20, 0x141B2A,
                                    s_fp_accent_color);

    /* Patch name — child of chip, centred, ellipsised if too long */
    s_fp_engine_label = lv_label_create(s_fp_engine_chip);
    lv_label_set_text(s_fp_engine_label, "Engine: --");
    lv_obj_set_style_text_color(s_fp_engine_label, lv_color_hex(0x00FFCC), 0);
    lv_obj_set_style_text_font(s_fp_engine_label, &lv_font_montserrat_14, 0);
    lv_obj_set_width(s_fp_engine_label, 160);  /* leaves a gap before #patch */
    /* No infinite scroll animation — a repeat animation keeps invalidating
     * the label forever and the display never goes idle. */
    lv_label_set_long_mode(s_fp_engine_label, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(s_fp_engine_label, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_set_style_pad_all(s_fp_engine_label, 0, 0);
    lv_obj_align(s_fp_engine_label, LV_ALIGN_LEFT_MID, 8, 0);  /* same Y as #patch */

    s_fp_patch_lbl = lv_label_create(s_fp_engine_chip);
    lv_label_set_text(s_fp_patch_lbl, "#0");
    lv_obj_set_style_text_color(s_fp_patch_lbl, lv_color_hex(0x7A7F8C), 0);
    lv_obj_set_style_text_font(s_fp_patch_lbl, &lv_font_montserrat_14, 0);
    lv_obj_align(s_fp_patch_lbl, LV_ALIGN_RIGHT_MID, -8, 0);

    /* Free Play-only decorations live under this transparent root */
    s_fp_ui_root = lv_obj_create(parent);
    lv_obj_set_size(s_fp_ui_root, 428, 142);
    lv_obj_set_pos(s_fp_ui_root, 0, 0);
    lv_obj_set_style_bg_opa(s_fp_ui_root, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_fp_ui_root, 0, 0);
    lv_obj_set_style_pad_all(s_fp_ui_root, 0, 0);
    lv_obj_clear_flag(s_fp_ui_root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(s_fp_ui_root, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(s_fp_ui_root, LV_OBJ_FLAG_HIDDEN);

    /* OCT caption + 5-segment octave meter */
    s_fp_oct_cap = lv_label_create(s_fp_ui_root);
    lv_label_set_text(s_fp_oct_cap, "OCT");
    lv_obj_set_style_text_color(s_fp_oct_cap, lv_color_hex(0x556077), 0);
    lv_obj_set_style_text_font(s_fp_oct_cap, &lv_font_montserrat_14, 0);
    lv_obj_set_pos(s_fp_oct_cap, 4, 30);

    for (int i = 0; i < 5; i++) {
        s_fp_oct_seg[i] = fp_make_rect(s_fp_ui_root, 36 + i * 34, 30, 30, 16,
                                       0x000000, 0x2A3448);
    }

    /* M1 role chip — slim, stuck to the right edge */
    s_fp_role_chip = fp_make_rect(s_fp_ui_root, 334, 0, 90, 20, 0x1E1428,
                                  s_fp_role_colors[s_m1_role]);
    s_fp_pitch_label = lv_label_create(s_fp_role_chip);
    lv_label_set_text(s_fp_pitch_label, s_m1_role_names[s_m1_role]);
    lv_obj_set_style_text_color(s_fp_pitch_label,
                                lv_color_hex((int)s_fp_role_colors[s_m1_role]), 0);
    lv_obj_set_style_text_font(s_fp_pitch_label, &lv_font_montserrat_14, 0);
    lv_obj_set_width(s_fp_pitch_label, 90);   /* full chip width → always centred */
    lv_obj_set_style_text_align(s_fp_pitch_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_pad_all(s_fp_pitch_label, 0, 0);
    lv_obj_center(s_fp_pitch_label);

    /* M1 value meter — radius-6 track + radius-6 fill, built from plain
     * rounded rects (the exact element class used everywhere else in the
     * project, proven safe).  An lv_bar crashes at radius ≥5 on this
     * build.  The fill must NEVER be 0 pixels wide: a 0-width object
     * invalidates a degenerate area that wedges the renderer — so it is
     * hidden at value 0 and clamped to ≥12px otherwise. */
    s_fp_val_bar = fp_make_rect(s_fp_ui_root, 334, 22, 90, 20,
                                0x141B2A, 0x2A3448);   /* radius-6 track */

    s_fp_val_fill = fp_make_rect(s_fp_val_bar, 0, 0, 12, 18,
                                 s_fp_role_colors[s_m1_role],
                                 s_fp_role_colors[s_m1_role]);
    lv_obj_set_style_border_width(s_fp_val_fill, 0, 0);
    lv_obj_add_flag(s_fp_val_fill, LV_OBJ_FLAG_HIDDEN);  /* shown once value > 0 */

    s_fp_val_txt = lv_label_create(s_fp_val_bar);
    lv_label_set_text(s_fp_val_txt, "0");
    lv_obj_set_style_text_color(s_fp_val_txt,
                                lv_color_hex((int)s_fp_role_colors[s_m1_role]), 0);
    lv_obj_set_style_text_font(s_fp_val_txt, &lv_font_montserrat_14, 0);
    lv_obj_set_width(s_fp_val_txt, 40);  /* fixed width: 1/2/3-digit changes
                                            never resize the label */
    lv_obj_set_style_text_align(s_fp_val_txt, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(s_fp_val_txt);
}

void freeplay_ui_enter(void)
{
    if (!s_fp_ui_root) return;
    /* Force patch re-send — another mode (sampler/SFX/drum looper) may have
     * changed Board C's active FX while we were away. */
    s_last_sound_fx = -1;
    freeplay_ui_hide_shared(false);  /* make sure chip + octave label visible */
    if (lvgl_port_lock(0)) {
        lv_obj_remove_flag(s_fp_ui_root, LV_OBJ_FLAG_HIDDEN);
        fp_ui_apply_accent_locked();  /* paint chip border with current patch accent */
        fp_ui_oct_segments_locked();  /* paint meter with WS2812 octave colours */
        lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
        lvgl_port_unlock();
    }
    freeplay_ui_refresh_role();
}

void freeplay_ui_exit(void)
{
    if (!s_fp_ui_root) return;
    if (lvgl_port_lock(0)) {
        lv_obj_add_flag(s_fp_ui_root, LV_OBJ_FLAG_HIDDEN);
        lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
        lvgl_port_unlock();
    }
}

void freeplay_ui_hide_shared(bool hidden)
{
    if (!lvgl_port_lock(0)) return;
    if (s_fp_engine_chip) {
        if (hidden) lv_obj_add_flag(s_fp_engine_chip, LV_OBJ_FLAG_HIDDEN);
        else        lv_obj_remove_flag(s_fp_engine_chip, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_fp_octave_label) {
        if (hidden) lv_obj_add_flag(s_fp_octave_label, LV_OBJ_FLAG_HIDDEN);
        else        lv_obj_remove_flag(s_fp_octave_label, LV_OBJ_FLAG_HIDDEN);
    }
    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}

void freeplay_patch_next(void) {
    if (s_current_patch < NUM_PATCHES - 1) s_current_patch++;
    else s_current_patch = 0;
    s_last_sound_fx = -1;
}

void freeplay_patch_prev(void) {
    if (s_current_patch > 0) s_current_patch--;
    else s_current_patch = NUM_PATCHES - 1;
    s_last_sound_fx = -1;
}

void m1_cycle_role(void)
{
    if (s_m1_role == M1_BEND) {
        sound_comm_pitch_bend(8192);
    }
    s_m1_role = (m1_role_t)(((int)s_m1_role + 1) % M1_ROLE_COUNT);
    motor_mode_t foc = (s_m1_role <= M1_MOD) ? MOTOR_MODE_SPRING_RETURN
                                              : MOTOR_MODE_FREE_SPIN;
    motor_comm_set_mode(1, foc);
    s_m1_value = 0;
    freeplay_ui_refresh_role();
    ESP_LOGI(TAG, "M1 role → %s (FOC=%s)", s_m1_role_names[s_m1_role],
             (foc == MOTOR_MODE_SPRING_RETURN) ? "spring" : "free");
}

void freeplay_restore_motor_state(void)
{
    motor_mode_t m1_mode = (s_m1_role <= M1_MOD)
        ? MOTOR_MODE_SPRING_RETURN : MOTOR_MODE_FREE_SPIN;
    motor_comm_set_mode(1, m1_mode);

    if (s_held_note_count > 0 && !s_m0_manual_override) {
        m0_update_cycling();
    }
}

uint16_t freeplay_get_current_patch(void)
{
    return s_current_patch;
}

const char *freeplay_get_patch_name(void)
{
    if (s_current_patch < NUM_PATCHES)
        return s_patch_names[s_current_patch];
    return "?";
}

void freeplay_set_patch(uint16_t fx_id)
{
    if (fx_id < NUM_PATCHES) {
        s_current_patch = fx_id;
        s_last_sound_fx = -1;  /* force re-send on next freeplay_update */
    }
}

void freeplay_note_on(uint8_t note, int8_t octave)
{
    int idx = (int)note - 60;
    if (idx < 0 || idx > 12) return;  /* idx 12 = C_HIGH virtual key */
    uint8_t raw = (uint8_t)(idx + 1);  /* raw 1-12 for piano keys, 13 for C_HIGH */

    /* Skip if already held — prevents duplicate entries from repeat presses */
    for (int i = 0; i < 12; i++) {
        if (s_held_midi_notes[i] == raw) return;
    }

    for (int i = 0; i < 12; i++) {
        if (s_held_midi_notes[i] == 0) {
            s_held_midi_notes[i] = raw;
            break;
        }
    }
    s_held_note_count++;
    if (s_held_note_count == 1) s_m0_cycle_idx = 0;
    s_m0_manual_override = false;
    m0_update_position(note, octave);
}

void freeplay_note_off(uint8_t idx)
{
    uint8_t raw = (uint8_t)(idx + 1);
    for (int i = 0; i < 12; i++) {
        if (s_held_midi_notes[i] == raw) {
            s_held_midi_notes[i] = 0;
            if (s_held_note_count > 0) s_held_note_count--;
            break;
        }
    }
}

void freeplay_cycle_tick(void)
{
    int64_t now = esp_timer_get_time();
    if (s_last_cycle_us < 0) s_last_cycle_us = now;
    if (s_held_note_count >= 2 && !s_m0_manual_override &&
        (now - s_last_cycle_us) >= s_m0_cycle_dwell_us) {
        s_last_cycle_us = now;
        m0_update_cycling();
    }
}

void freeplay_update(float m0_deg, float m1_deg, int8_t octave)
{
    /* ── Send current patch to Board C if changed ── */
    if ((int16_t)s_current_patch != s_last_sound_fx) {
        s_last_sound_fx = (int16_t)s_current_patch;
        sound_comm_set_sound_fx(s_current_patch);
        ESP_LOGI(TAG, "FreePlay: patch %d → %s", s_current_patch,
                 (s_current_patch < NUM_PATCHES) ? s_patch_names[s_current_patch] : "?");
        if (lvgl_port_lock(0)) {
            if (s_fp_engine_label) {
                const char *name = (s_current_patch < NUM_PATCHES) ? s_patch_names[s_current_patch] : "?";
                lv_label_set_text(s_fp_engine_label, name);
            }
            if (s_fp_patch_lbl) {
                lv_label_set_text_fmt(s_fp_patch_lbl, "#%d", (int)s_current_patch);
            }
            fp_ui_apply_accent_locked();
            lvgl_port_unlock();
        }
    }

    /* ── M1: map angle to active role parameter ── */
    {
        float norm = m1_deg / 360.0f;
        if (norm < 0.0f) norm = 0.0f;
        if (norm > 1.0f) norm = 1.0f;
        if (s_m1_role == M1_BEND) {
            float signed_deg = m1_deg;
            if (signed_deg > 180.0f) signed_deg -= 360.0f;
            float magnitude = fabsf(signed_deg);
            float signed_norm = 0.0f;
            if (magnitude > M1_BEND_CENTER_DEADBAND_DEG) {
                signed_norm = copysignf(
                    (magnitude - M1_BEND_CENTER_DEADBAND_DEG) /
                    (M1_BEND_TRAVEL_DEG - M1_BEND_CENTER_DEADBAND_DEG),
                    signed_deg);
            }
            if (signed_norm < -1.0f) signed_norm = -1.0f;
            if (signed_norm > 1.0f) signed_norm = 1.0f;
            s_m1_value = (int16_t)lroundf(signed_norm * 127.0f);
        } else if (s_m1_role == M1_MOD) {
            norm = m1_deg / 180.0f;
            if (norm < 0.0f) norm = 0.0f;
            if (norm > 1.0f) norm = 1.0f;
            s_m1_value = (int16_t)(norm * 127.0f);
        } else {
            s_m1_value = (int16_t)(norm * 127.0f);
        }

        static int16_t s_last_m1_val = INT16_MIN;
        static int8_t s_last_m1_role = -1;
        static int64_t s_last_m1_update_us = 0;

        /* 20Hz gate: angle packets arrive every ~5ms (200Hz). Repainting
         * the bar/label on every packet keeps the display permanently
         * dirty and the refr passes back-to-back.  A change that lands
         * while the gate is closed is re-detected at the next slot. */
        if (s_m1_value != s_last_m1_val ||
            (int8_t)s_m1_role != s_last_m1_role) {
            int64_t now_us = esp_timer_get_time();
            if (now_us - s_last_m1_update_us >= 50000) {
                s_last_m1_update_us = now_us;
                s_last_m1_val = s_m1_value;
                s_last_m1_role = (int8_t)s_m1_role;

                uint8_t param_id;
                switch (s_m1_role) {
                    case M1_BEND: {
                        int32_t raw = 8192;
                        if (s_m1_value >= 0) {
                            raw += ((int32_t)s_m1_value * 8191) / 127;
                        } else {
                            raw += ((int32_t)s_m1_value * 8192) / 127;
                        }
                        sound_comm_pitch_bend((uint16_t)raw);
                        break;
                    }
                    case M1_MOD:   param_id = PARAM_FX_TYPE;  goto send_param;
                    case M1_FILTER: param_id = PARAM_FILTER_CUTOFF; goto send_param;
                    case M1_RES:  param_id = PARAM_FILTER_RES; goto send_param;
                    default: break;
                    send_param:
                        sound_comm_set_param(param_id, (uint8_t)s_m1_value);
                        break;
                }

                if (lvgl_port_lock(0)) {
                    int32_t magnitude = s_m1_value < 0
                        ? -(int32_t)s_m1_value : (int32_t)s_m1_value;
                    if (s_fp_val_fill) {
                        /* 88 = track content width (90 − 2×1px border).
                         * Width is fully proportional: LVGL clamps the
                         * corner radius to the width, so even a 1px fill
                         * degrades to a plain rect — only 0px is illegal. */
                        int32_t track_width = s_m1_role == M1_BEND ? 44 : 88;
                        int32_t w = (magnitude * track_width) / 127;
                        if (w <= 0) {
                            /* hide instead of 0-width (degenerate area) */
                            lv_obj_add_flag(s_fp_val_fill, LV_OBJ_FLAG_HIDDEN);
                        } else {
                            if (w > track_width) w = track_width;
                            lv_obj_remove_flag(s_fp_val_fill, LV_OBJ_FLAG_HIDDEN);
                            lv_obj_set_x(s_fp_val_fill,
                                s_m1_role == M1_BEND
                                    ? (s_m1_value < 0 ? 44 - w : 44)
                                    : 0);
                            lv_obj_set_size(s_fp_val_fill, (lv_coord_t)w, 18);
                        }
                    }
                    if (s_fp_val_txt) {
                        if (s_m1_role == M1_BEND) {
                            lv_label_set_text_fmt(s_fp_val_txt, "%+d",
                                                  (int)s_m1_value);
                        } else {
                            lv_label_set_text_fmt(s_fp_val_txt, "%d",
                                                  (int)s_m1_value);
                        }
                        /* Contrast flip: once the fill reaches the centred text,
                         * switch to the dark bar-bg colour so it stays readable */
                        uint32_t txt_col = (magnitude >= 64)
                                               ? 0x141B2A
                                               : s_fp_role_colors[s_m1_role];
                        lv_obj_set_style_text_color(s_fp_val_txt,
                                                    lv_color_hex((int)txt_col), 0);
                    }
                    lvgl_port_unlock();
                }
            }
        }
    }

    /* ── Octave display + meter ── */
    if (octave != s_fp_last_octave) {
        s_fp_last_octave = octave;
        if (lvgl_port_lock(0)) {
            if (s_fp_octave_label) {
                char obuf[24];
                int oct_num = 4 + (int)octave;
                if (s_held_note_count >= 2)
                    snprintf(obuf, sizeof(obuf), "Cycle: C%d", oct_num);
                else
                    snprintf(obuf, sizeof(obuf), "C%d", oct_num);
                lv_label_set_text(s_fp_octave_label, obuf);
            }
            /* Recolour meter with WS2812 octave colours */
            fp_ui_oct_segments_locked();
            lvgl_port_unlock();
        }
    }
}
