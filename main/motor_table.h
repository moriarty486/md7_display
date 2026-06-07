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

#include "synthesizer_app.h"
#include "i2c_protocol.h"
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
typedef struct {
    const char   *mode_name;
    motor_slot_t  m[2];           /* index 0 = M0 (left knob), 1 = M1 (right disc) */
} mode_motor_table_t;

/* ── The master table (indexed by synth_mode_t) ── */
static const mode_motor_table_t s_motor_table[SYNTH_MODE_COUNT] = {
    /* ── Free Play ─────────────────────────────── */
    [SYNTH_MODE_FREE_PLAY] = {
        .mode_name = "Free Play",
        .m = {
            /* M0: octave knob */
            { .label="Octave",   .role=MOTOR_ROLE_DETENT_SELECTOR,
              .detents=5,        .snap_on_enter=false },
            /* M1: split -- 0-180deg FX selector (25 engines), 180-360deg mod wheel */
            { .label="FX / Mod", .role=MOTOR_ROLE_SPLIT_FX_MOD,
              .detents=25,       .snap_on_enter=true  },
        }
    },
    /* ── Chord ─────────────────────────────────── */
    [SYNTH_MODE_CHORD] = {
        .mode_name = "Chord",
        .m = {
            /* M0: 12 root notes */
            { .label="Root",     .role=MOTOR_ROLE_DETENT_SELECTOR,
              .detents=12,       .snap_on_enter=true  },
            /* M1: 4 chord qualities */
            { .label="Quality",  .role=MOTOR_ROLE_DETENT_SELECTOR,
              .detents=4,        .snap_on_enter=true  },
        }
    },
    /* ── Looper ────────────────────────────────── */
    [SYNTH_MODE_LOOPER] = {
        .mode_name = "Looper",
        .m = {
            { .label="Track",    .role=MOTOR_ROLE_DETENT_SELECTOR,
              .detents=4,        .snap_on_enter=false },
            { .label="Volume",   .role=MOTOR_ROLE_DETENT_SELECTOR,
              .detents=8,        .snap_on_enter=false },
        }
    },
    /* ── Beat ──────────────────────────────────── */
    [SYNTH_MODE_BEAT] = {
        .mode_name = "Beat",
        .m = {
            { .label="Pattern",  .role=MOTOR_ROLE_DETENT_SELECTOR,
              .detents=8,        .snap_on_enter=false },
            { .label="Tempo",    .role=MOTOR_ROLE_DETENT_SELECTOR,
              .detents=16,       .snap_on_enter=false },
        }
    },
    /* ── Settings ──────────────────────────────── */
    [SYNTH_MODE_SETTINGS] = {
        .mode_name = "Settings",
        .m = {
            /* M0: menu cursor */
            { .label="Menu",     .role=MOTOR_ROLE_DETENT_SELECTOR,
              .detents=5,        .snap_on_enter=true  },
            /* M1: value adjust (0-100 in 1% steps) */
            { .label="Value",    .role=MOTOR_ROLE_DETENT_SELECTOR,
              .detents=101,      .snap_on_enter=true  },
        }
    },
};

#ifdef __cplusplus
}
#endif
