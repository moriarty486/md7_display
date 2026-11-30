/*
 * synth_state.h — Global Synthesis State Manager
 *
 * Owns the note_mapper, effects, and preset state.
 * Connects keyboard → mapper → motor_comm / sound_comm.
 */
#pragma once
#include "state/note_mapper.h"
#include "comm/motor_comm.h"
#include "comm/sound_comm.h"
#include "core/synthesizer_app.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Effect parameter set (stored per preset). */
typedef struct {
    uint8_t reverb;      /* 0–127 */
    uint8_t chorus;      /* 0–127 */
    uint8_t delay;       /* 0–127 */
    uint8_t filter_cutoff;   /* 0–127 */
    uint8_t filter_resonance;/* 0–127 */
} effects_params_t;

/** Preset definition. */
typedef struct {
    char             name[32];
    effects_params_t effects;
} synth_preset_t;

/** Top-level synthesis state. */
typedef struct {
    note_mapper_t    mapper;
    effects_params_t effects;
    synth_preset_t   presets[8];  /* 8 presets, stored in NVS later */
    uint8_t          current_preset;
    bool             muted;
    bool             motor_estop;
    bool             usb_audio_enabled; /* Board C USB host audio boot mode */
    bool             dual_out_enabled;  /* speaker + headphones together, NVS */
    uint8_t          master_volume; /* 0–127 */
    int8_t           current_octave; /* -2 … +2, from Board B haptic knob */
    uint8_t          led_brightness; /* 0–100, persisted to NVS */
    uint8_t          speaker_vol;    /* 0–100, persisted to NVS (active-mode mirror) */
    uint8_t          hp_vol;         /* 0–100, persisted to NVS (active-mode mirror) */
    uint8_t          usb_vol;        /* 0–100, persisted to NVS (active-mode mirror) */
    uint8_t          mic_vol;        /* 0–100, USB mic input gain (persisted to NVS) */
    uint8_t          mode_spk_vol[SYNTH_MODE_COUNT]; /* per-mode speaker volume */
    uint8_t          mode_hp_vol[SYNTH_MODE_COUNT];  /* per-mode headphone volume */
    uint8_t          mode_usb_vol[SYNTH_MODE_COUNT]; /* per-mode USB speaker volume */
} synth_state_t;

/* ── Lifecycle ─────────────────────────────────── */
void synth_state_init(synth_state_t *st);
void synth_state_load_presets(synth_state_t *st);
void synth_state_save_presets(const synth_state_t *st);
void synth_state_save_hw_settings(const synth_state_t *st);

/* ── Keyboard input ────────────────────────────── */
void synth_state_note_on(synth_state_t *st, uint8_t note, uint8_t velocity);
void synth_state_note_off(synth_state_t *st, uint8_t note);

/* ── Effects control ───────────────────────────── */
void synth_state_set_effects(synth_state_t *st, const effects_params_t *fx);
void synth_state_recall_preset(synth_state_t *st, uint8_t preset_idx);

/** Global control ────────────────────────────── */
void synth_state_set_master_volume(synth_state_t *st, uint8_t vol);
void synth_state_set_mute(synth_state_t *st, bool mute);
void synth_state_emergency_stop(synth_state_t *st);

/** Octave shift ──────────────────────────────────
 *  Polls motor_comm for a new octave from Board B's haptic knob.
 *  When the octave changes, forwards CMD_SET_OCTAVE to Board C
 *  and updates the internal state.  Call this from the app loop.
 *
 *  @param forward_to_board_c  If true, sends CMD_SET_OCTAVE to Board C.
 *         Set false for freeplay (per-note absolute MIDI notes).
 *  @return true if the octave changed this cycle
 */
bool synth_state_poll_octave(synth_state_t *st, bool forward_to_board_c);

/** Get the current octave shift value (-2 … +2). */
int8_t synth_state_get_octave(const synth_state_t *st);

#ifdef __cplusplus
}
#endif