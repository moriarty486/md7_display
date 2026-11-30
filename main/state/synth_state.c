/*
 * synth_state.c — Global Synthesis State Manager
 */
#include "state/synth_state.h"
#include "md7_protocol.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs_flash.h"
#include "nvs.h"
#include <string.h>

static const char *TAG = "SYNTH_STATE";

/* ── NVS namespace ─────────────────────────────── */
#define NVS_NAMESPACE       "synth"
#define NVS_KEY_PRESET      "cur_preset"
#define NVS_KEY_VOLUME      "volume"
#define NVS_KEY_OCTAVE      "octave"
#define NVS_KEY_MUTED       "muted"
#define NVS_KEY_LED_BRIGHT  "led_bright"
#define NVS_KEY_SPEAKER_VOL "spk_vol"
#define NVS_KEY_HP_VOL      "hp_vol"
#define NVS_KEY_USB_VOL     "usb_vol"
#define NVS_KEY_USB_AUDIO   "usb_audio"
#define NVS_KEY_DUAL_OUT    "dual_out"
#define NVS_KEY_MIC_VOL     "mic_vol"
#define NVS_KEY_MODE_SPK    "mode_spk_vol"
#define NVS_KEY_MODE_HP     "mode_hp_vol"
#define NVS_KEY_MODE_USB    "mode_usb_vol"

/* Per-preset effect keys: "p0_rev", "p0_cho", "p0_dly", "p0_cut", "p0_res" */
#define NVS_KEY_FMT_REV     "p%u_rev"
#define NVS_KEY_FMT_CHO     "p%u_cho"
#define NVS_KEY_FMT_DLY     "p%u_dly"
#define NVS_KEY_FMT_CUT     "p%u_cut"
#define NVS_KEY_FMT_RES     "p%u_res"

/* ── Default presets ───────────────────────────── */
static const synth_preset_t default_presets[8] = {
    { .name = "Smooth Pad",  .effects = { .reverb = 60, .chorus = 30,
                                          .delay = 0, .filter_cutoff = 80,
                                          .filter_resonance = 0 }},
    { .name = "Lead Synth",  .effects = { .reverb = 20, .chorus = 10,
                                          .delay = 40, .filter_cutoff = 100,
                                          .filter_resonance = 20 }},
    { .name = "Bass Drop",   .effects = { .reverb = 0, .chorus = 0,
                                          .delay = 0, .filter_cutoff = 40,
                                          .filter_resonance = 40 }},
    { .name = "Arp Seq",     .effects = { .reverb = 40, .chorus = 50,
                                          .delay = 60, .filter_cutoff = 90,
                                          .filter_resonance = 10 }},
    { .name = "Organ",       .effects = { .reverb = 30, .chorus = 20,
                                          .delay = 10, .filter_cutoff = 70,
                                          .filter_resonance = 0 }},
    { .name = "Brass",       .effects = { .reverb = 50, .chorus = 40,
                                          .delay = 20, .filter_cutoff = 100,
                                          .filter_resonance = 15 }},
    { .name = "Strings",     .effects = { .reverb = 70, .chorus = 60,
                                          .delay = 30, .filter_cutoff = 90,
                                          .filter_resonance = 5 }},
    { .name = "FX Special",  .effects = { .reverb = 100, .chorus = 80,
                                          .delay = 80, .filter_cutoff = 60,
                                          .filter_resonance = 100 }},
};

/* ── Lifecycle ─────────────────────────────────── */
void synth_state_init(synth_state_t *st) {
    memset(st, 0, sizeof(*st));
    note_mapper_init(&st->mapper);
    memcpy(st->presets, default_presets, sizeof(default_presets));
    st->current_preset = 0;
    st->master_volume  = 100;
    st->muted          = false;
    st->motor_estop    = false;
    st->usb_audio_enabled = false;
    st->dual_out_enabled  = false;
    st->current_octave = 0;
    st->led_brightness = 80;
    st->speaker_vol    = 80;
    st->hp_vol         = 60;
    st->usb_vol        = 100;
    st->mic_vol        = 50;   /* 2x capture gain */
    for (int m = 0; m < SYNTH_MODE_COUNT; m++) {
        st->mode_spk_vol[m] = 80;
        st->mode_hp_vol[m]  = 60;
        st->mode_usb_vol[m] = 100;
    }
    ESP_LOGI(TAG, "Synth state initialised (8 presets, octave=0)");

    /* Load persisted presets from NVS (overwrites defaults if found) */
    synth_state_load_presets(st);

    /* Always start at octave 0 — the physical knob position after
     * snap-to-zero determines the real octave, not a stale NVS value. */
    st->current_octave = 0;
}

void synth_state_load_presets(synth_state_t *st) {
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err != ESP_OK) {
        ESP_LOGI(TAG, "NVS not found — using defaults (first boot)");
        return;
    }

    /* ── Global settings ────────────────────────── */
    uint8_t val_u8;
    err = nvs_get_u8(handle, NVS_KEY_PRESET, &val_u8);
    if (err == ESP_OK && val_u8 < 8) {
        st->current_preset = val_u8;
    }

    err = nvs_get_u8(handle, NVS_KEY_VOLUME, &val_u8);
    if (err == ESP_OK) {
        st->master_volume = val_u8;
    }

    int8_t val_s8;
    err = nvs_get_i8(handle, NVS_KEY_OCTAVE, &val_s8);
    if (err == ESP_OK) {
        st->current_octave = val_s8;
    }

    uint8_t muted_u8;
    err = nvs_get_u8(handle, NVS_KEY_MUTED, &muted_u8);
    if (err == ESP_OK) {
        st->muted = (muted_u8 != 0);
    }

    /* ── Hardware settings (LED + audio volumes) ── */
    err = nvs_get_u8(handle, NVS_KEY_LED_BRIGHT, &val_u8);
    if (err == ESP_OK) st->led_brightness = val_u8;

    err = nvs_get_u8(handle, NVS_KEY_SPEAKER_VOL, &val_u8);
    if (err == ESP_OK) st->speaker_vol = val_u8;

    err = nvs_get_u8(handle, NVS_KEY_HP_VOL, &val_u8);
    if (err == ESP_OK) st->hp_vol = val_u8;

    err = nvs_get_u8(handle, NVS_KEY_USB_VOL, &val_u8);
    if (err == ESP_OK) st->usb_vol = val_u8;

    err = nvs_get_u8(handle, NVS_KEY_MIC_VOL, &val_u8);
    if (err == ESP_OK) st->mic_vol = val_u8;

    err = nvs_get_u8(handle, NVS_KEY_USB_AUDIO, &val_u8);
    if (err == ESP_OK) st->usb_audio_enabled = (val_u8 != 0);

    err = nvs_get_u8(handle, NVS_KEY_DUAL_OUT, &val_u8);
    if (err == ESP_OK) st->dual_out_enabled = (val_u8 != 0);

    /* ── Per-mode volumes (blobs) ────────────────── */
    {
        size_t len = sizeof(st->mode_spk_vol);
        err = nvs_get_blob(handle, NVS_KEY_MODE_SPK, st->mode_spk_vol, &len);
        if (err != ESP_OK || len != sizeof(st->mode_spk_vol)) {
            for (int m = 0; m < SYNTH_MODE_COUNT; m++) st->mode_spk_vol[m] = 80;
        }
        len = sizeof(st->mode_hp_vol);
        err = nvs_get_blob(handle, NVS_KEY_MODE_HP, st->mode_hp_vol, &len);
        if (err != ESP_OK || len != sizeof(st->mode_hp_vol)) {
            for (int m = 0; m < SYNTH_MODE_COUNT; m++) st->mode_hp_vol[m] = 60;
        }
        len = sizeof(st->mode_usb_vol);
        err = nvs_get_blob(handle, NVS_KEY_MODE_USB, st->mode_usb_vol, &len);
        if (err != ESP_OK || len != sizeof(st->mode_usb_vol)) {
            for (int m = 0; m < SYNTH_MODE_COUNT; m++) st->mode_usb_vol[m] = 100;
        }
    }

    /* ── Per-preset effects ──────────────────────── */
    for (int p = 0; p < 8; p++) {
        char key[16];
        uint8_t v;

        snprintf(key, sizeof(key), NVS_KEY_FMT_REV, p);
        if (nvs_get_u8(handle, key, &v) == ESP_OK) st->presets[p].effects.reverb = v;

        snprintf(key, sizeof(key), NVS_KEY_FMT_CHO, p);
        if (nvs_get_u8(handle, key, &v) == ESP_OK) st->presets[p].effects.chorus = v;

        snprintf(key, sizeof(key), NVS_KEY_FMT_DLY, p);
        if (nvs_get_u8(handle, key, &v) == ESP_OK) st->presets[p].effects.delay = v;

        snprintf(key, sizeof(key), NVS_KEY_FMT_CUT, p);
        if (nvs_get_u8(handle, key, &v) == ESP_OK) st->presets[p].effects.filter_cutoff = v;

        snprintf(key, sizeof(key), NVS_KEY_FMT_RES, p);
        if (nvs_get_u8(handle, key, &v) == ESP_OK) st->presets[p].effects.filter_resonance = v;
    }

    nvs_close(handle);

    /* Apply loaded preset effects to sound engine */
    synth_state_recall_preset(st, st->current_preset);

    ESP_LOGI(TAG, "Presets loaded from NVS (preset=%d, vol=%d, oct=%d, muted=%d, led=%d%%, spk=%d%%, hp=%d%%)",
             st->current_preset, st->master_volume, st->current_octave, st->muted,
             st->led_brightness, st->speaker_vol, st->hp_vol);
}

void synth_state_save_presets(const synth_state_t *st) {
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to open NVS for writing: %s", esp_err_to_name(err));
        return;
    }

    /* ── Global settings ────────────────────────── */
    nvs_set_u8(handle, NVS_KEY_PRESET, st->current_preset);
    nvs_set_u8(handle, NVS_KEY_VOLUME, st->master_volume);
    nvs_set_i8(handle, NVS_KEY_OCTAVE, st->current_octave);
    nvs_set_u8(handle, NVS_KEY_MUTED, st->muted ? 1 : 0);

    /* ── Hardware settings ──────────────────────── */
    nvs_set_u8(handle, NVS_KEY_LED_BRIGHT, st->led_brightness);
    nvs_set_u8(handle, NVS_KEY_SPEAKER_VOL, st->speaker_vol);
    nvs_set_u8(handle, NVS_KEY_HP_VOL, st->hp_vol);
    nvs_set_u8(handle, NVS_KEY_USB_VOL, st->usb_vol);
    nvs_set_u8(handle, NVS_KEY_MIC_VOL, st->mic_vol);
    nvs_set_u8(handle, NVS_KEY_USB_AUDIO, st->usb_audio_enabled ? 1 : 0);
    nvs_set_u8(handle, NVS_KEY_DUAL_OUT, st->dual_out_enabled ? 1 : 0);
    nvs_set_blob(handle, NVS_KEY_MODE_SPK, st->mode_spk_vol, sizeof(st->mode_spk_vol));
    nvs_set_blob(handle, NVS_KEY_MODE_HP, st->mode_hp_vol, sizeof(st->mode_hp_vol));
    nvs_set_blob(handle, NVS_KEY_MODE_USB, st->mode_usb_vol, sizeof(st->mode_usb_vol));

    /* ── Per-preset effects ──────────────────────── */
    for (int p = 0; p < 8; p++) {
        char key[16];

        snprintf(key, sizeof(key), NVS_KEY_FMT_REV, p);
        nvs_set_u8(handle, key, st->presets[p].effects.reverb);

        snprintf(key, sizeof(key), NVS_KEY_FMT_CHO, p);
        nvs_set_u8(handle, key, st->presets[p].effects.chorus);

        snprintf(key, sizeof(key), NVS_KEY_FMT_DLY, p);
        nvs_set_u8(handle, key, st->presets[p].effects.delay);

        snprintf(key, sizeof(key), NVS_KEY_FMT_CUT, p);
        nvs_set_u8(handle, key, st->presets[p].effects.filter_cutoff);

        snprintf(key, sizeof(key), NVS_KEY_FMT_RES, p);
        nvs_set_u8(handle, key, st->presets[p].effects.filter_resonance);
    }

    err = nvs_commit(handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS commit failed: %s", esp_err_to_name(err));
    }
    nvs_close(handle);

    ESP_LOGI(TAG, "Presets saved to NVS (preset=%d, vol=%d)",
             st->current_preset, st->master_volume);
}

/* ── Lightweight save: only hardware settings (LED + audio volumes) ── */
void synth_state_save_hw_settings(const synth_state_t *st) {
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to open NVS for hw save: %s", esp_err_to_name(err));
        return;
    }

    nvs_set_u8(handle, NVS_KEY_LED_BRIGHT, st->led_brightness);
    nvs_set_u8(handle, NVS_KEY_SPEAKER_VOL, st->speaker_vol);
    nvs_set_u8(handle, NVS_KEY_HP_VOL, st->hp_vol);
    nvs_set_u8(handle, NVS_KEY_USB_VOL, st->usb_vol);
    nvs_set_u8(handle, NVS_KEY_MIC_VOL, st->mic_vol);
    nvs_set_u8(handle, NVS_KEY_USB_AUDIO, st->usb_audio_enabled ? 1 : 0);
    nvs_set_u8(handle, NVS_KEY_DUAL_OUT, st->dual_out_enabled ? 1 : 0);
    nvs_set_blob(handle, NVS_KEY_MODE_SPK, st->mode_spk_vol, sizeof(st->mode_spk_vol));
    nvs_set_blob(handle, NVS_KEY_MODE_HP, st->mode_hp_vol, sizeof(st->mode_hp_vol));
    nvs_set_blob(handle, NVS_KEY_MODE_USB, st->mode_usb_vol, sizeof(st->mode_usb_vol));

    err = nvs_commit(handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS hw commit failed: %s", esp_err_to_name(err));
    }
    nvs_close(handle);

    ESP_LOGI(TAG, "HW settings saved: LED=%d%%, SPK=%d%%, HP=%d%%",
             st->led_brightness, st->speaker_vol, st->hp_vol);
}

/* ── Keyboard input ────────────────────────────── */
void synth_state_note_on(synth_state_t *st, uint8_t note, uint8_t velocity) {
    if (st->motor_estop) return;

    /* Apply octave shift from Board B's haptic knob */
    int shifted = (int)note + (int)st->current_octave * 12;
    if (shifted < 0)   shifted = 0;
    if (shifted > 127) shifted = 127;
    uint8_t note_out = (uint8_t)shifted;

    if (st->muted) {
        /* Still send note to sound engine for visual feedback */
        sound_comm_note_on(note_out, velocity);
        return;
    }

    /* Forward to sound engine */
    sound_comm_note_on(note_out, velocity);

    /* Map to motor output */
    int8_t   torque[4][2];
    uint16_t angle[4][2];
    note_mapper_note_on(&st->mapper, note_out, velocity, torque, angle);

    /* Send to motor controllers */
    for (int m = 0; m < 2; m++) {
        int combined_torque = 0;
        uint16_t combined_angle = 0;
        bool has_output = false;

        for (int l = 0; l < 4; l++) {
            if (torque[l][m] != 0) {
                combined_torque += torque[l][m];
                combined_angle = angle[l][m]; /* last-wins angle */
                has_output = true;
            }
        }

        if (has_output) {
            /* Clamp combined torque to -127..127 */
            if (combined_torque > 127)  combined_torque = 127;
            if (combined_torque < -127) combined_torque = -127;
            motor_comm_set_torque(m, (int8_t)combined_torque);
            motor_comm_set_angle(m, combined_angle);
        }
    }
}

void synth_state_note_off(synth_state_t *st, uint8_t note) {
    sound_comm_note_off(note, 0);
    note_mapper_note_off(&st->mapper, note);

    /* If no more notes, idle motors */
    if (st->mapper.mono_mode && st->mapper.note_count == 0) {
        motor_comm_set_torque(0, 0);
        motor_comm_set_torque(1, 0);
    }
}

/* ── Effects control ───────────────────────────── */
void synth_state_set_effects(synth_state_t *st, const effects_params_t *fx) {
    st->effects = *fx;
    sound_comm_set_param(I2C_PARAM_REVERB, fx->reverb);
    sound_comm_set_param(I2C_PARAM_CHORUS, fx->chorus);
    sound_comm_set_param(I2C_PARAM_DELAY,  fx->delay);
    sound_comm_set_param(I2C_PARAM_FILTER_CUTOFF,    fx->filter_cutoff);
    sound_comm_set_param(I2C_PARAM_FILTER_RESONANCE, fx->filter_resonance);
    ESP_LOGI(TAG, "Effects updated (rev=%d cho=%d dly=%d)",
             fx->reverb, fx->chorus, fx->delay);
}

void synth_state_recall_preset(synth_state_t *st, uint8_t preset_idx) {
    if (preset_idx >= 8) return;
    st->current_preset = preset_idx;
    synth_state_set_effects(st, &st->presets[preset_idx].effects);
    ESP_LOGI(TAG, "Preset %d recalled: '%s'", preset_idx,
             st->presets[preset_idx].name);
}

/* ── Global control ────────────────────────────── */
void synth_state_set_master_volume(synth_state_t *st, uint8_t vol) {
    st->master_volume = vol;
    sound_comm_set_param(I2C_PARAM_MASTER_VOLUME, vol);
}

void synth_state_set_mute(synth_state_t *st, bool mute) {
    st->muted = mute;
    sound_comm_set_mute(mute);
    ESP_LOGI(TAG, "Mute: %s", mute ? "ON" : "OFF");
}

void synth_state_emergency_stop(synth_state_t *st) {
    st->motor_estop = true;
    motor_comm_estop();
    sound_comm_set_mute(true);
    ESP_LOGW(TAG, "EMERGENCY STOP activated");
}

/* ── Octave shift ───────────────────────────────── */

bool synth_state_poll_octave(synth_state_t *st, bool forward_to_board_c)
{
    int8_t new_octave = 0;
    if (!motor_comm_poll_octave(&new_octave)) {
        return false;  /* no update from Board B this cycle */
    }

    if (forward_to_board_c) {
        /* Forward CMD_SET_OCTAVE for modes that use global pitch_bend
         * (sampler, chord, etc.).  Free Play uses per-note absolute
         * MIDI notes and must NOT forward octave shifts. */
        uint8_t payload = (uint8_t)(new_octave);
        sound_comm_send(CMD_SET_OCTAVE, &payload, 1);
    }

    if (new_octave == st->current_octave) {
        return false;  /* same value — no state change to report */
    }

    st->current_octave = new_octave;
    ESP_LOGI(TAG, "Octave shift → %d (from Board B knob)", new_octave);
    return true;
}

int8_t synth_state_get_octave(const synth_state_t *st)
{
    return st->current_octave;
}