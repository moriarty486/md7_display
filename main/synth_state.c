/*
 * synth_state.c — Global Synthesis State Manager
 */
#include "synth_state.h"
#include "i2c_protocol.h"
#include "esp_log.h"
#include <string.h>

static const char *TAG = "SYNTH_STATE";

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
    st->current_octave = 0;
    ESP_LOGI(TAG, "Synth state initialised (8 presets, octave=0)");
}

void synth_state_load_presets(synth_state_t *st) {
    /* TODO Phase 3: load from NVS */
    (void)st;
    ESP_LOGI(TAG, "Presets loaded (defaults, NVS stubbed)");
}

void synth_state_save_presets(const synth_state_t *st) {
    /* TODO Phase 3: save to NVS */
    (void)st;
    ESP_LOGI(TAG, "Presets saved (stubbed)");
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

bool synth_state_poll_octave(synth_state_t *st)
{
    int8_t new_octave = 0;
    if (!motor_comm_poll_octave(&new_octave)) {
        return false;  /* no update from Board B this cycle */
    }

    /* Always forward CMD_SET_OCTAVE to Board C — even if the value
     * hasn't changed — because Board B re-sends periodically and
     * we must ensure Board C never misses the shift. */
    uint8_t payload = (uint8_t)(new_octave);
    sound_comm_send(CMD_SET_OCTAVE, &payload, 1);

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