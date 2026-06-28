/*
 * note_mapper.c — MIDI Note → Motor Torque/Angle Mapping
 */
#include "state/note_mapper.h"
#include "esp_log.h"
#include <string.h>

static const char *TAG = "NOTE_MAPPER";

/* ── Helpers ────────────────────────────────────── */
static inline int8_t midi_to_torque(uint8_t note, uint8_t velocity,
                                    const layer_params_t *p) {
    if (!p->enabled) return 0;
    int sv = (int)note + p->transpose;
    if (sv < 0 || sv > 127) return 0;

    float vel_norm = (float)velocity / 127.0f;
    if (p->velocity_curve == 1)      vel_norm *= vel_norm;       /* soft */
    else if (p->velocity_curve == 2) vel_norm = 1.0f - (1.0f - vel_norm) * (1.0f - vel_norm); /* hard */

    float torque = ((float)sv / 127.0f * 2.0f - 1.0f) * vel_norm * (float)p->torque_scale / 127.0f;
    return (int8_t)(torque * 127.0f);
}

static inline uint16_t midi_to_angle(uint8_t note, uint8_t velocity,
                                     const layer_params_t *p) {
    if (!p->enabled) return 0;
    (void)velocity;
    int sv = (int)note + p->transpose;
    if (sv < 0 || sv > 127) return 0;
    uint32_t angle = (uint32_t)sv * 360U / 128U + p->angle_offset_deg;
    return (uint16_t)(angle % 360U);
}

/* ── Init ───────────────────────────────────────── */
void note_mapper_init(note_mapper_t *nm) {
    memset(nm, 0, sizeof(*nm));
    for (int i = 0; i < 4; i++) {
        nm->layer[i].enabled = (i == 0);
        nm->layer[i].midi_channel = 0;
        nm->layer[i].torque_scale = 64;  /* 50% */
        nm->motor_assign[i] = (i < 2) ? i : 0;
    }
    ESP_LOGI(TAG, "Note mapper initialised");
}

/* ── Note On ───────────────────────────────────── */
void note_mapper_note_on(note_mapper_t *nm, uint8_t note, uint8_t velocity,
                         int8_t out_torque[4][2], uint16_t out_angle[4][2]) {
    memset(out_torque, 0, 4 * 2 * sizeof(int8_t));
    memset(out_angle, 0, 4 * 2 * sizeof(uint16_t));

    if (nm->mono_mode) {
        if (nm->note_count < 16) {
            nm->active_notes[nm->note_count++] = note;
        }
        /* Last note wins */
        uint8_t last_note = nm->active_notes[nm->note_count - 1];
        for (int l = 0; l < 4; l++) {
            int8_t  t = midi_to_torque(last_note, velocity, &nm->layer[l]);
            uint16_t a = midi_to_angle(last_note, velocity, &nm->layer[l]);
            out_torque[l][nm->motor_assign[l]] = t;
            out_angle[l][nm->motor_assign[l]]  = a;
        }
    } else {
        /* Poly mode: simultaneous notes */
        for (int l = 0; l < 4; l++) {
            int8_t  t = midi_to_torque(note, velocity, &nm->layer[l]);
            uint16_t a = midi_to_angle(note, velocity, &nm->layer[l]);
            out_torque[l][nm->motor_assign[l]] = t;
            out_angle[l][nm->motor_assign[l]]  = a;
        }
    }
}

/* ── Note Off ──────────────────────────────────── */
void note_mapper_note_off(note_mapper_t *nm, uint8_t note) {
    if (nm->mono_mode) {
        for (int i = 0; i < nm->note_count; i++) {
            if (nm->active_notes[i] == note) {
                memmove(&nm->active_notes[i], &nm->active_notes[i + 1],
                        nm->note_count - i - 1);
                nm->note_count--;
                break;
            }
        }
    }
    (void)note;
}

/* ── Setters ───────────────────────────────────── */
void note_mapper_set_layer(note_mapper_t *nm, uint8_t layer_idx,
                           const layer_params_t *params) {
    if (layer_idx >= 4) return;
    nm->layer[layer_idx] = *params;
}

void note_mapper_assign_motor(note_mapper_t *nm, uint8_t layer_idx,
                              uint8_t motor_idx) {
    if (layer_idx >= 4 || motor_idx > 1) return;
    nm->motor_assign[layer_idx] = motor_idx;
}