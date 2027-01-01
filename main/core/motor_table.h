/*
 * motor_table.h — Motor Role Table for Multi-ESP32 Synthesizer
 *
 * Defines what each motor (M0=left knob, M1=right disc) does in
 * every operating mode.  Board A reads this table to configure
 * motor modes on Board B via UART, and to route angle/notch
 * updates to the correct handler.
 *
 * To change motor behaviour: edit the table below — no code
 * changes needed in the mode-switching logic.
 */
#pragma once

#include "core/synthesizer_app.h"
#include "modes/mode_settings.h"
#include "md7_protocol.h"
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── Motor role types ──────────────────────────── */
typedef enum {
    MOTOR_ROLE_NONE = 0,          /* motor not used in this mode */
    MOTOR_ROLE_DETENT_SELECTOR,   /* click-stop knob: selects from N options */
    MOTOR_ROLE_SPRING_MOD,        /* spring-return wheel: mod / pitch bend */
    MOTOR_ROLE_SPLIT_FX_MOD,      /* 0-180° detent FX sel, 180-360° spring mod */
    MOTOR_ROLE_FREE_SPIN,         /* calibration: zero torque, free movement */
} motor_role_t;

/* ── Per-motor slot ────────────────────────────── */
typedef struct {
    const char   *label;          /* display name (for UI hints) */
    motor_role_t  role;           /* behaviour type */
    uint8_t       detents;        /* for DETENT_SELECTOR: click-stop count */
    bool          snap_on_enter;  /* snap motor to zero when entering mode */
} motor_slot_t;

/* ── Per-mode table entry ──────────────────────── */
/* Forward-declare callback types */
typedef void (*mode_angles_cb)(float m0_deg, float m1_deg, int8_t octave);
typedef void (*mode_notches_cb)(uint8_t m0_notch, uint8_t m1_notch);

typedef struct {
    const char     *mode_name;
    motor_slot_t    m[2];
    bool            track_octave;    /* M0 controls octave in this mode? */
    mode_angles_cb  on_angles;       /* called on motor angle update */
    mode_notches_cb on_notches;      /* called on motor notch update */
} mode_motor_table_t;

/* ── The master table (indexed by synth_mode_t) ── */
static const mode_motor_table_t s_motor_table[SYNTH_MODE_COUNT] = {
    /* ── Free Play ─────────────────────────────── */
    [SYNTH_MODE_FREE_PLAY] = {
        .mode_name = "Free Play",
        .track_octave = true,
        .on_angles = mode_freeplay_angles,
        .on_notches = mode_freeplay_notches,
        .m = {
            /* M0: octave knob (5 positions = 5 octaves) */
            { .label="Octave",   .role=MOTOR_ROLE_DETENT_SELECTOR,
              .detents=5,        .snap_on_enter=false },
            /* M1: spring-return mod wheel (pitch bend / modulation)
             *     Detents removed — 258 patches is too many for one revolution. */
            { .label="Mod",      .role=MOTOR_ROLE_SPRING_MOD,
              .detents=0,        .snap_on_enter=false },
        }
    },
    /* ── Chord (2026-09 redesign) ──────────────── */
    [SYNTH_MODE_CHORD] = {
        .mode_name = "Chord",
        .track_octave = false,
        .on_angles = mode_chord_angles,
        .on_notches = mode_chord_notches,
        .m = {
            /* M0: 12-detent chord-quality selector (clicks, NO spring
             * return).  Detent index = quality (MAJOR..ADD9); entering
             * the mode snaps the wheel onto detent 0 (MAJOR).
             * Keep the 12 in sync with CH_TYPE_COUNT in mode_chord.c! */
            { .label="Quality",  .role=MOTOR_ROLE_DETENT_SELECTOR,
              .detents=12,       .snap_on_enter=true  },
            /* M1: spring wheel — slide left = arp, slide right = strum */
            { .label="Play",     .role=MOTOR_ROLE_SPRING_MOD,
              .detents=0,        .snap_on_enter=false },
        }
    },
    /* ── Looper ────────────────────────────────── */
    [SYNTH_MODE_LOOPER] = {
        .mode_name = "Looper",
        .track_octave = false,
        .on_angles = NULL,
        .on_notches = looper_update_notches,
        .m = {
            { .label="Block",     .role=MOTOR_ROLE_DETENT_SELECTOR,
              .detents=4,         .snap_on_enter=false },
            { .label="Step",      .role=MOTOR_ROLE_DETENT_SELECTOR,
              .detents=16,        .snap_on_enter=false },
        }
    },
    /* ── Beat & Sampler (merged) ──────────────── */
    [SYNTH_MODE_BEAT_SAMPLER] = {
        .mode_name = "Beat & Sampler",
        .track_octave = false,
        .on_angles = NULL,
        .on_notches = mode_beat_sampler_notches,
        .m = {
            /* M0: kit cursor — one detent per key (12 keys + C-HIGH).
             * Keep 13 in sync with BS_KEY_COUNT (ui_beat_sampler.h) and
             * the modulo in beat_sampler_update_notches(). */
            { .label="Key",      .role=MOTOR_ROLE_DETENT_SELECTOR,
              .detents=13,       .snap_on_enter=true  },
            /* M1: octave shift */
            { .label="Octave",   .role=MOTOR_ROLE_DETENT_SELECTOR,
              .detents=5,        .snap_on_enter=false },
        }
    },
    /* ── Sequencer (4-track redesign) ───────────── */
    [SYNTH_MODE_SEQUENCER] = {
        .mode_name = "Sequencer",
        .track_octave = false,
        .on_angles = NULL,
        .on_notches = seq_update_notches,
        .m = {
            /* M0: track / FX selector.  The sequencer runs it at two
             * resolutions, split at 180°: the left half has 8 detents/rev
             * so each click is one of the four tracks, the right half keeps
             * 24 detents/rev (two clicks per FX parameter).  The count here
             * is only the placeholder the sequencer replaces at runtime. */
            { .label="Track/FX",  .role=MOTOR_ROLE_DETENT_SELECTOR,
              .detents=24,        .snap_on_enter=false },
            /* M1: track head — one detent per step of the selected track, so
             * the detent number is the step number and one revolution walks
             * the loop.  The sequencer re-programs this count at runtime
             * (long loops cap at 255; popups use a 60-detent value knob), so
             * the value here is only what the table hands over. */
            { .label="Track Head", .role=MOTOR_ROLE_DETENT_SELECTOR,
              .detents=60,        .snap_on_enter=false },
        }
    },
    /* ── Turntable ─────────────────────────────── */
    [SYNTH_MODE_DJ_MIXER] = {
        .mode_name = "Turntable",
        .track_octave = false,
        .on_angles = dj_mode_update_angles,
        .on_notches = dj_mode_handle_notches,
        .m = {
            /* M0: ±50% pitch knob — 101 absolute detents, centre = 0% */
            { .label="Pitch", .role=MOTOR_ROLE_DETENT_SELECTOR,
              .detents=101, .snap_on_enter=false },
            /* M1: motorised platter — velocity-driven while playing,
             * free-spinning at rest and detented while browsing files. */
            { .label="Platter", .role=MOTOR_ROLE_FREE_SPIN,
              .detents=0, .snap_on_enter=false },
        }
    },
    /* ── MIDI / USB Out ────────────────────────── */
    [SYNTH_MODE_MIDI] = {
        .mode_name = "MIDI / USB",
        .track_octave = false,
        /* The page is keyboard/AUX driven; the knobs are the thing being
         * configured, so they get the laws the page saved (applied on enter)
         * and no notch callback. */
        .on_angles = NULL,
        .on_notches = NULL,
        .m = {
            { .label="M0 knob", .role=MOTOR_ROLE_FREE_SPIN,
                            .detents=0,        .snap_on_enter=false },
            { .label="M1 knob", .role=MOTOR_ROLE_FREE_SPIN,
                            .detents=0,        .snap_on_enter=false },
        }
    },
    [SYNTH_MODE_SETTINGS] = {
        .mode_name = "Settings",
        .track_octave = false,
        .on_angles = mode_settings_angles,
        .on_notches = mode_settings_notches,
        .m = {
            /* M0: menu cursor — one detent per row.  Driven by
             * SETTINGS_ITEM_COUNT so adding a row can never leave it
             * unreachable from the knob (a literal 5 did exactly that when
             * the Firmware row was added). */
            { .label="Menu",     .role=MOTOR_ROLE_DETENT_SELECTOR,
              .detents=SETTINGS_ITEM_COUNT, .snap_on_enter=true  },
            /* M1: value adjust (0-100 in 1% steps) */
            { .label="Value",    .role=MOTOR_ROLE_DETENT_SELECTOR,
              .detents=101,      .snap_on_enter=true  },
        }
    },
};

#ifdef __cplusplus
}
#endif
