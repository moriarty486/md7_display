/*
 * mode_sfx.c — Sound FX browser (global AUX2 overlay)
 *
 * M0 free-spin scrolls through all 258 patches.
 * AUX2 toggles in/out.  Selection persisted to NVS.
 */
#include "mode_sfx.h"
#include "core/synthesizer_app.h"
#include "core/patch_names.h"
#include "core/cmd_protocol.h"
#include "comm/motor_comm.h"
#include "comm/sound_comm.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "nvs.h"
#include <math.h>
#include <string.h>

static const char *TAG = "SFX";

#define SFX_NVS_NAMESPACE  "synth"
#define SFX_NVS_KEY        "sound_fx"

static bool    s_active = false;
static bool    s_apply = true;   /* false = passive: no patch sends, no persist */
static uint16_t s_fx_id = 0;
/* Browsable slot range.  The B&S FX loader restricts M0 to the user
 * slots (258..359 — factory patches can't be changed from there).
 * Reset to the full range by every sfx_mode_enter(). */
static uint16_t s_range_min = 0;
static uint16_t s_range_max = SFX_NUM_SLOTS - 1;
static float    s_entry_angle = -1.0f;  /* M0 angle at entry — moved from = FX changes */
static uint16_t s_last_fx = 0xFFFF;    /* last displayed FX */
static int16_t  s_angle_slot = -1;
static int8_t   s_angle_direction = 0;
static uint32_t s_rebaseline_generation = 0;
static bool     s_rebaseline_pending = false;
/* Disc jump in progress (sfx_mode_set_fx): browsing is paused and the
 * tracker is re-baselined on the REST position once the dial stops —
 * tracking the glide let an overshoot leave the slot one too high. */
static bool     s_jump_pending = false;
static float    s_jump_last_angle = 0.0f;
static uint8_t  s_jump_stable_cnt = 0;

#define SFX_SLOT_HYSTERESIS_DEG 0.20f
#define SFX_SLOT_REVERSE_HYSTERESIS_DEG 0.70f

static uint16_t sfx_stable_angle_slot(float angle_deg)
{
    if (s_angle_slot < 0) {
        s_angle_slot = (int16_t)lroundf(angle_deg) % SFX_NUM_SLOTS;
        if (s_angle_slot < 0) s_angle_slot += SFX_NUM_SLOTS;
        s_angle_direction = 0;
        return (uint16_t)s_angle_slot;
    }

    float forward_threshold = 0.5f +
        (s_angle_direction < 0 ? SFX_SLOT_REVERSE_HYSTERESIS_DEG
                               : SFX_SLOT_HYSTERESIS_DEG);
    float backward_threshold = 0.5f +
        (s_angle_direction > 0 ? SFX_SLOT_REVERSE_HYSTERESIS_DEG
                               : SFX_SLOT_HYSTERESIS_DEG);
    for (;;) {
        float diff = angle_deg - (float)s_angle_slot;
        if (diff > 180.0f) diff -= 360.0f;
        if (diff < -180.0f) diff += 360.0f;
        if (diff > forward_threshold) {
            s_angle_slot = (s_angle_slot + 1) % SFX_NUM_SLOTS;
            s_angle_direction = 1;
            forward_threshold = 0.5f + SFX_SLOT_HYSTERESIS_DEG;
        } else if (diff < -backward_threshold) {
            s_angle_slot = (s_angle_slot - 1 + SFX_NUM_SLOTS) %
                           SFX_NUM_SLOTS;
            s_angle_direction = -1;
            backward_threshold = 0.5f + SFX_SLOT_HYSTERESIS_DEG;
        } else {
            return (uint16_t)s_angle_slot;
        }
    }
}

/* ═══════════════════════════════════════════════════
 *  Public API
 * ═══════════════════════════════════════════════════ */

bool sfx_mode_is_active(void)
{
    return s_active;
}

void sfx_mode_restore_motor_state(void)
{
    motor_comm_set_mode(0, MOTOR_MODE_DETENT);
    motor_comm_set_detents(0, SFX_NUM_SLOTS);
    s_rebaseline_generation = motor_comm_get_status_generation();
    s_rebaseline_pending = true;
}

uint16_t sfx_get_current_fx(void)
{
    return s_fx_id;
}

const char *sfx_get_patch_name(uint16_t fx_id)
{
    if (fx_id < SFX_NUM_FX) return s_patch_names[fx_id];
    return "- reserved -";
}

void sfx_mode_enter(void)
{
    s_apply = true;
    s_active = true;
    s_range_min = 0;                    /* default: browse everything */
    s_range_max = SFX_NUM_SLOTS - 1;

    /* Capture entry angle so we don't auto-switch FX on first poll */
    float raw = 0.0f;
    motor_comm_get_angle_f(0, &raw);
    s_entry_angle = raw;
    s_angle_slot = -1;
    sfx_stable_angle_slot(raw);
    s_last_fx = s_fx_id;  /* prevent spurious update on re-entry */

    /* M0: 360 detents — one per degree, one slot each.  Slots 258..359
     * are reserved for future user-defined FX. */
    motor_comm_set_mode(0, MOTOR_MODE_DETENT);
    motor_comm_set_detents(0, SFX_NUM_SLOTS);

    ESP_LOGI(TAG, "SFX browser entered (fx=%d: %s, M0=%.1f\u00b0)", s_fx_id,
             sfx_get_patch_name(s_fx_id), (double)s_entry_angle);
}

void sfx_mode_enter_passive(void)
{
    sfx_mode_enter();
    s_apply = false;   /* set after: enter() resets it to true */
    ESP_LOGI(TAG, "SFX browser entered (passive — selection only)");
}

void sfx_mode_set_slot_range(uint16_t min_slot, uint16_t max_slot)
{
    if (min_slot > max_slot || max_slot >= SFX_NUM_SLOTS) return;
    s_range_min = min_slot;
    s_range_max = max_slot;
    if (s_fx_id < s_range_min)      s_fx_id = s_range_min;
    else if (s_fx_id > s_range_max) s_fx_id = s_range_max;
}

void sfx_mode_get_slot_range(uint16_t *min_slot, uint16_t *max_slot)
{
    if (min_slot) *min_slot = s_range_min;
    if (max_slot) *max_slot = s_range_max;
}

void sfx_mode_set_fx(uint16_t slot)
{
    if (slot >= SFX_NUM_SLOTS) return;
    /* Keep jumps inside the active browse range */
    if (slot < s_range_min)      slot = s_range_min;
    else if (slot > s_range_max) slot = s_range_max;
    s_fx_id = slot;
    /* Jump the disc onto the slot (1 slot = 1°) and pause tracking until
     * the dial rests; the poll then re-baselines on the rest position. */
    s_angle_slot = -1;
    s_angle_direction = 0;
    motor_comm_set_angle(0, (uint16_t)(slot * 100));
    float raw = 0.0f;
    motor_comm_get_angle_f(0, &raw);
    s_entry_angle = raw;
    s_jump_pending = true;
    s_jump_last_angle = raw;
    s_jump_stable_cnt = 0;
    if (s_apply && slot < SFX_NUM_FX) {
        sound_comm_set_sound_fx(slot);
    }
}

void sfx_mode_exit(void)
{
    s_active = false;

    /* Restore motor — caller handles mode-specific motor setup */
    ESP_LOGI(TAG, "SFX browser exit (fx=%d: %s)", s_fx_id,
             sfx_get_patch_name(s_fx_id));

    if (s_apply) {
        /* Apply selected FX to Board C */
        sound_comm_set_sound_fx(s_fx_id);
        /* Persist */
        sfx_save_to_nvs();
    } else {
        ESP_LOGI(TAG, "SFX browser exit (passive — no apply/persist)");
    }
    s_apply = true;
}

void sfx_mode_poll(void)
{
    if (!s_active) return;

    /* Disc jump in flight: wait for it to rest, then re-baseline on the
     * rest position (no browsing while the dial is moving). */
    if (s_jump_pending) {
        float a = 0.0f;
        motor_comm_get_angle_f(0, &a);
        if (fabsf(a - s_jump_last_angle) < 0.25f) {
            if (++s_jump_stable_cnt >= 4) {
                s_angle_slot = -1;
                s_entry_angle = a;
                sfx_stable_angle_slot(a);
                s_jump_pending = false;
            }
        } else {
            s_jump_stable_cnt = 0;
            s_jump_last_angle = a;
        }
        return;
    }

    if (s_rebaseline_pending) {
        if (motor_comm_get_status_generation() == s_rebaseline_generation) return;
        motor_comm_get_angle_f(0, &s_entry_angle);
        s_angle_slot = -1;
        sfx_stable_angle_slot(s_entry_angle);
        s_rebaseline_pending = false;
        return;
    }

    float m0_deg = 0.0f;
    motor_comm_get_angle_f(0, &m0_deg);  /* degrees [0, 360), 0.01° res */

    /* Follow Board B's 360-detent active region. The extra 0.2° beyond
     * each midpoint prevents a resting boundary from alternating slots. */
    uint16_t previous_slot = (uint16_t)s_angle_slot;
    uint16_t slot = sfx_stable_angle_slot(m0_deg);
    if (slot == previous_slot) return;
    s_entry_angle = m0_deg;

    /* Clamp into the active browse range (loader: 258..359) — the dial
     * region below the range all reads as the first slot. */
    if (slot < s_range_min)      slot = s_range_min;
    else if (slot > s_range_max) slot = s_range_max;

    if (slot != s_fx_id) {
        s_fx_id = slot;
        if (s_apply) {
            if (slot < SFX_NUM_FX) {
                sound_comm_set_sound_fx(slot);
            }
            else {
                ESP_LOGI(TAG, "Slot %u reserved — no sound", (unsigned)slot);
            }
        }
    }

    /* Diagnostic: log every ~2s */
    static int poll_cnt = 0;
    if (++poll_cnt >= 200) {
        poll_cnt = 0;
        ESP_LOGI(TAG, "SFX poll: M0=%.1f°  slot=%u/%u  %s",
                 (double)m0_deg, (unsigned)s_fx_id, (unsigned)SFX_NUM_SLOTS - 1,
                 sfx_get_patch_name(s_fx_id));
    }
}

/* ═══════════════════════════════════════════════════
 *  NVS persistence
 * ═══════════════════════════════════════════════════ */

void sfx_load_from_nvs(void)
{
    nvs_handle_t h;
    if (nvs_open(SFX_NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        uint16_t val = 0;
        if (nvs_get_u16(h, SFX_NVS_KEY, &val) == ESP_OK && val < SFX_NUM_SLOTS) {
            s_fx_id = val;
            ESP_LOGI(TAG, "NVS: restored sound_fx=%d", s_fx_id);
        }
        nvs_close(h);
    }
}

void sfx_save_to_nvs(void)
{
    nvs_handle_t h;
    if (nvs_open(SFX_NVS_NAMESPACE, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u16(h, SFX_NVS_KEY, s_fx_id);
        nvs_commit(h);
        nvs_close(h);
        ESP_LOGI(TAG, "NVS: saved sound_fx=%d", s_fx_id);
    }
}
