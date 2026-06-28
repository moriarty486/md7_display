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

#define NUM_FX  258
#define SFX_NVS_NAMESPACE  "synth"
#define SFX_NVS_KEY        "sound_fx"

static bool    s_active = false;
static uint16_t s_fx_id = 0;
static float    s_entry_angle = -1.0f;  /* M0 angle at entry — moved from = FX changes */
static uint16_t s_last_fx = 0xFFFF;    /* last displayed FX */

/* ═══════════════════════════════════════════════════
 *  Public API
 * ═══════════════════════════════════════════════════ */

bool sfx_mode_is_active(void)
{
    return s_active;
}

uint16_t sfx_get_current_fx(void)
{
    return s_fx_id;
}

const char *sfx_get_patch_name(uint16_t fx_id)
{
    if (fx_id < NUM_FX) return s_patch_names[fx_id];
    return "?";
}

void sfx_mode_enter(void)
{
    s_active = true;

    /* Capture entry angle so we don't auto-switch FX on first poll */
    uint16_t raw = 0;
    motor_comm_get_angle(0, &raw);
    s_entry_angle = (float)raw;
    s_last_fx = s_fx_id;  /* prevent spurious update on re-entry */

    /* Switch M0 to free spin for smooth browsing */
    motor_comm_set_mode(0, MOTOR_MODE_FREE_SPIN);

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

    uint16_t m0_raw = 0;
    motor_comm_get_angle(0, &m0_raw);  /* degrees [0, 359] */

    /* Only update FX when user actively turns the knob —
     * require > 3° movement from entry angle to avoid auto-switching. */
    float diff = (float)m0_raw - s_entry_angle;
    if (diff > 180.0f) diff -= 360.0f;
    if (diff < -180.0f) diff += 360.0f;
    if (fabsf(diff) < 3.0f) return;  /* deadband */

    /* Update entry baseline so continued turning scrolls smoothly */
    s_entry_angle = (float)m0_raw;

    uint16_t fx = (uint16_t)(((uint32_t)m0_raw * (uint32_t)NUM_FX) / 360U);
    if (fx >= NUM_FX) fx = NUM_FX - 1;

    if (fx != s_fx_id) {
        s_fx_id = fx;
        sound_comm_set_sound_fx(s_fx_id);
    }

    /* Diagnostic: log angle every ~2s */
    static int poll_cnt = 0;
    if (++poll_cnt >= 200) {
        poll_cnt = 0;
        ESP_LOGI(TAG, "SFX poll: M0=%.1f°  fx=%d/%d  %s",
                 (double)m0_raw, s_fx_id, NUM_FX - 1,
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
        if (nvs_get_u16(h, SFX_NVS_KEY, &val) == ESP_OK && val < NUM_FX) {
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
