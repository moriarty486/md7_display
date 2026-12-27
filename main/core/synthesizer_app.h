/*
 * synthesizer_app.h — Multi-ESP32 Synthesizer Application (Board A)
 *
 * Serves as the main application entry point, initializing
 * all hardware subsystems and launching the UI.
 */
#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── Page Enum (LVGL screen containers) ────────── */
typedef enum {
    PAGE_BOOT = 0,
    PAGE_MAIN,
    PAGE_EFFECTS,
    PAGE_MOTOR_ASSIGN,
    PAGE_SETTINGS,
    PAGE_SFX,          /* Sound FX browser overlay */
    PAGE_LOOPER,       /* Drum sequencer */
    PAGE_SEQUENCER,    /* Sequencer placeholder */
    PAGE_DJ_MIXER,     /* Turntable (single WAV scratch deck) */
    PAGE_DJ_BROWSER,   /* Turntable SD file browser */
    PAGE_MIDI,         /* MIDI / USB Out (transports + M0/M1 roles) */
    PAGE_BEAT_SAMPLER, /* 13-key kit map (Beat & Sampler) */
    PAGE_SD_BROWSER,   /* single-list SD file browser (Beat & Sampler) */
    PAGE_TRIM,         /* waveform trim editor (Beat & Sampler) */
    PAGE_MIC,          /* USB mic recorder (Beat & Sampler) */
    PAGE_DIAGNOSE,     /* factory self-test (Settings → Diagnostics) */
    PAGE_FIRMWARE,     /* board build ids (Settings → Firmware) */
    PAGE_MODE_NAV,     /* Fn mode-navigation overlay */
    PAGE_COUNT
} synthesizer_page_t;

/* ── Synth Operating Mode (performance modes) ──── */
typedef enum {
    SYNTH_MODE_FREE_PLAY = 0,
    SYNTH_MODE_CHORD,
    SYNTH_MODE_LOOPER,
    SYNTH_MODE_BEAT_SAMPLER,  /* merged Beat & Sampler */
    SYNTH_MODE_SEQUENCER,     /* placeholder page */
    SYNTH_MODE_DJ_MIXER,      /* Turntable (M1 platter / M0 pitch) */
    SYNTH_MODE_MIDI,          /* MIDI / USB Out, no Board B */
    SYNTH_MODE_SETTINGS,  /* always last for Fn-cycle wrap */
    SYNTH_MODE_COUNT
} synth_mode_t;

/* ── API ───────────────────────────────────────── */
esp_err_t synthesizer_app_init(void);
void synthesizer_app_run(void);
void synthesizer_app_show_page(synthesizer_page_t page);
/** Page currently on screen (lets shared comms code pick per-page timing). */
synthesizer_page_t synthesizer_app_current_page(void);

/** Re-apply the current mode's motor table (+ mode-specific motor
 *  restore) — used after an overlay took M0 over (SFX browser / Beat &
 *  Sampler slot views). */
void synthesizer_app_restore_mode_motors(void);

/** True while the mode-nav overlay owns the motors or their restore (M0
 *  snap-back / mode table re-apply) is still in flight.  A mode whose
 *  feedback loop reads a motor as a physical control (the Turntable platter)
 *  must ignore motor frames until this clears. */
bool synthesizer_app_nav_busy(void);

/** Inject a synthetic key event through the normal keyboard handler path
 *  (host harness / remote testing — see "diag"/"dfake" console commands). */
void synthesizer_app_simulate_key(uint8_t note, uint8_t velocity, bool on);

/** Switch to a new operating mode (triggers UI + LED + motor changes). */
void synthesizer_app_set_mode(synth_mode_t mode);

/** Get the current operating mode. */
synth_mode_t synthesizer_app_get_mode(void);

/** Get a human-readable name for a mode. */
const char *synthesizer_app_mode_name(synth_mode_t mode);

/** Persist an inline USB headset volume change for the active mode. */
void synthesizer_app_set_usb_headset_volume(uint8_t volume);

/** Volume (0-100) of the current mode for the active output (USB → HP →
 *  SPK) — the same value the mode-nav menu's M1 volume knob edits. */
uint8_t synthesizer_app_current_nav_volume(void);

/** Active output: 0 = speaker, 1 = headphone, 2 = USB. */
uint8_t synthesizer_app_current_nav_output(void);

/** Volume of the mode showing for an output (0 speaker, 1 headphone, 2 USB),
 *  as the SysEx editor reads and writes it.  A set is ignored in a mode with
 *  no volume and while the mode menu is open. */
uint8_t synthesizer_app_get_output_vol(uint8_t output);
void synthesizer_app_set_output_vol(uint8_t output, uint8_t vol);

/** USB mic input gain (0-100, persisted; 50 = 2x board default) — the
 *  value the mic page's M1 knob edits. */
uint8_t synthesizer_app_get_mic_vol(void);
void synthesizer_app_set_mic_vol(uint8_t vol);

/** Mark the hardware settings dirty and let the poll task commit them once the
 *  knob has been still for 600 ms.  Use this instead of calling
 *  synth_state_save_hw_settings() directly from a per-notch path. */
void synthesizer_app_save_hw_deferred(void);

/** Commit immediately if a deferred save is still pending. */
void synthesizer_app_save_hw_flush(void);

#ifdef __cplusplus
}
#endif
