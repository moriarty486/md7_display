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
bool    s_m0_manual_override = false;
int     s_held_note_count = 0;
static uint8_t s_held_midi_notes[12] = {0};
int64_t s_m0_cycle_dwell_us = 300000;
int     s_m0_cycle_idx = 0;
int64_t s_last_cycle_us = -1;

/* ── M1 expression role state ──────────────────── */
typedef enum { M1_BEND=0, M1_MOD, M1_FILTER, M1_RES, M1_ROLE_COUNT } m1_role_t;
static m1_role_t s_m1_role = M1_BEND;
static const char *s_m1_role_names[M1_ROLE_COUNT] = {"BEND","MOD","FILTER","RES"};
static uint8_t s_m1_value = 0;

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
    s_m1_role = (m1_role_t)(((int)s_m1_role + 1) % M1_ROLE_COUNT);
    motor_mode_t foc = (s_m1_role <= M1_MOD) ? MOTOR_MODE_SPRING_RETURN
                                              : MOTOR_MODE_FREE_SPIN;
    motor_comm_set_mode(1, foc);
    s_m1_value = 0;
    ESP_LOGI(TAG, "M1 role → %s (FOC=%s)", s_m1_role_names[s_m1_role],
             (foc == MOTOR_MODE_SPRING_RETURN) ? "spring" : "free");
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
            lvgl_port_unlock();
        }
    }

    /* ── M1: map angle to active role parameter ── */
    {
        float norm = m1_deg / 360.0f;
        if (norm < 0.0f) norm = 0.0f;
        if (norm > 1.0f) norm = 1.0f;
        if (s_m1_role <= M1_MOD) {
            norm = m1_deg / 180.0f;
            if (norm < 0.0f) norm = 0.0f;
            if (norm > 1.0f) norm = 1.0f;
        }
        s_m1_value = (uint8_t)(norm * 127.0f);

        static uint8_t s_last_m1_val = 255;
        if (s_m1_value != s_last_m1_val) {
            s_last_m1_val = s_m1_value;
            uint8_t param_id;
            switch (s_m1_role) {
                case M1_BEND: {
                    int16_t bend = (int16_t)((norm - 0.5f) * 2.0f * 8192.0f);
                    if (bend < -8192) bend = -8192;
                    if (bend > 8191) bend = 8191;
                    uint8_t pb[2] = { (uint8_t)(bend & 0x7F), (uint8_t)((bend >> 7) & 0x7F) };
                    sound_comm_send(CMD_SET_PARAM, pb, 2);
                    break;
                }
                case M1_MOD:   param_id = PARAM_FX_TYPE;  goto send_param;
                case M1_FILTER: param_id = PARAM_FILTER_CUTOFF; goto send_param;
                case M1_RES:  param_id = PARAM_FILTER_RES; goto send_param;
                default: break;
                send_param:
                    sound_comm_set_param(param_id, s_m1_value);
                    break;
            }
        }

        if (lvgl_port_lock(0)) {
            if (s_fp_pitch_label) {
                char pbuf[24];
                int bar = (s_m1_value * 10) / 128;
                snprintf(pbuf, sizeof(pbuf), "%s ", s_m1_role_names[s_m1_role]);
                for (int i = 0; i < 10; i++) pbuf[5+i] = (i < bar) ? '#' : '-';
                pbuf[15] = '\0';
                lv_label_set_text(s_fp_pitch_label, pbuf);
            }
            lvgl_port_unlock();
        }
    }

    /* ── Octave display ── */
    static int8_t s_last_disp_octave = -99;
    if (octave != s_last_disp_octave) {
        s_last_disp_octave = octave;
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
            lvgl_port_unlock();
        }
    }
}
