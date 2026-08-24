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
static uint16_t s_fx_id = 0;
static float    s_entry_angle = -1.0f;  /* M0 angle at entry — moved from = FX changes */
static uint16_t s_last_fx = 0xFFFF;    /* last displayed FX */
static uint32_t s_rebaseline_generation = 0;
static bool     s_rebaseline_pending = false;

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
    return "— reserved —";
}

void sfx_mode_enter(void)
{
    s_active = true;

    /* Capture entry angle so we don't auto-switch FX on first poll */
    float raw = 0.0f;
    motor_comm_get_angle_f(0, &raw);
    s_entry_angle = raw;
    s_last_fx = s_fx_id;  /* prevent spurious update on re-entry */

    /* M0: 360 detents — one per degree, one slot each.  Slots 258..359
     * are reserved for future user-defined FX. */
    motor_comm_set_mode(0, MOTOR_MODE_DETENT);
    motor_comm_set_detents(0, SFX_NUM_SLOTS);

    ESP_LOGI(TAG, "SFX browser entered (fx=%d: %s, M0=%.1f°)", s_fx_id,
             sfx_get_patch_name(s_fx_id), (double)s_entry_angle);
}

void sfx_mode_exit(void)
{
    s_active = false;

    /* Restore motor — caller handles mode-specific motor setup */
    ESP_LOGI(TAG, "SFX browser exit (fx=%d: %s)", s_fx_id,
             sfx_get_patch_name(s_fx_id));

    /* Apply selected FX to Board C */
    sound_comm_set_sound_fx(s_fx_id);

    /* Persist */
    sfx_save_to_nvs();
}

void sfx_mode_poll(void)
{
    if (!s_active) return;

    if (s_rebaseline_pending) {
        if (motor_comm_get_status_generation() == s_rebaseline_generation) return;
        motor_comm_get_angle_f(0, &s_entry_angle);
        s_rebaseline_pending = false;
        return;
    }

    float m0_deg = 0.0f;
    motor_comm_get_angle_f(0, &m0_deg);  /* degrees [0, 360), 0.01° res */

    /* 360 detents = 1° per slot.  Compare the FULL sub-degree angle:
     * the old code used truncated whole degrees against a 1.5° deadband,
     * which only fired on every OTHER detent click and locked selection
     * to one parity (only even slots selectable).  A 0.8° guard still
     * rejects encoder jitter around the resting detent while catching
     * every single 1° click. */
    float diff = m0_deg - s_entry_angle;
    if (diff > 180.0f) diff -= 360.0f;
    if (diff < -180.0f) diff += 360.0f;
    if (fabsf(diff) < 0.8f) return;   /* still inside the current detent */

    /* Update entry baseline so continued turning scrolls smoothly */
    s_entry_angle = m0_deg;

    uint16_t slot = (uint16_t)lroundf(m0_deg);
    if (slot >= SFX_NUM_SLOTS) slot = SFX_NUM_SLOTS - 1;

    if (slot != s_fx_id) {
        s_fx_id = slot;
        if (slot < SFX_NUM_FX) {
            sound_comm_set_sound_fx(slot);
        }
        else {
            ESP_LOGI(TAG, "Slot %u reserved — no sound", (unsigned)slot);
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
