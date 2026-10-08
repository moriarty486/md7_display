/*
 * mode_diag.h — Factory diagnostics page (Settings → Diagnostics)
 *
 * A factory self-test page covering Board A hardware (piano keys + Fn/AUX
 * buttons on one combined input page, LCD colours, WS2812 strip), the USB
 * links, and Board B/C
 * peripherals through the diagnostic UART commands:
 *   ES8388 register readback  (Board C, CMD_DIAG_CODEC)
 *   speaker test tone         (Board C, CMD_DIAG_TONE)
 *   encoder health / spin     (Board B, CMD_DIAG_MOTOR)
 *   per-phase drive response  (Board B, CMD_DIAG_MOTOR_DRIVE)
 *   SD read/write speed       (Board C, CMD_DIAG_SD)
 *
 * Navigation while the page is open: **Fn cycles the checks**, **C-High
 * runs/re-runs the current one** (next colour/pattern, spin test, re-run),
 * hold AUX2 to leave.  The M0/M1 knobs are test targets only.
 *
 * Entered from the Settings menu; Fn cycles the checks, C-High runs the
 * current one.
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

struct _lv_obj_t;

/** Test steps in page order — M0 detent index = step. */
typedef enum {
    DIAG_STEP_KEYS = 0,   /* 12 piano keys + Fn/C-High/AUX1..3 */
    DIAG_STEP_SCREEN,     /* LCD solid-colour patterns */
    DIAG_STEP_RGB,        /* WS2812 strip patterns    */
    DIAG_STEP_USB,        /* USB CDC + Board C USB audio */
    DIAG_STEP_CODEC,      /* ES8388 readback (Board C) */
    DIAG_STEP_TONE,       /* speaker tone (Board C)   */
    DIAG_STEP_MOTOR,      /* encoders + spin (Board B) */
    DIAG_STEP_MOTOR_DRIVE,/* per-phase drive response (Board B) */
    DIAG_STEP_SD,         /* SD card read/write speed (Board C) */
    DIAG_STEP_COUNT
} diag_step_t;

/** Create the diag page UI under the given parent. */
void diag_page_create(struct _lv_obj_t *parent);

/** Enter diagnostics from Settings — owns page, motors and LEDs. */
void diag_mode_enter(void);

/** Leave diagnostics, restoring the Settings page/motors/LEDs. */
void diag_mode_exit(void);

/** Abort diagnostics without touching the page — used when the app leaves
 *  the Settings mode for another mode. */
void diag_mode_abort(void);

/** True while the diagnostics page is open. */
bool diag_mode_is_active(void);

/** Motor notch routing while diag is active (from mode_settings).
 *  Ignored: the knobs are test targets only, Fn/C-High drive the page. */
void diag_update_notches(uint8_t m0_notch, uint8_t m1_notch);

/** Key event routing while diag is active.
 *  @return true if the event was consumed (always, while active). */
bool diag_handle_key(uint8_t note, bool on);

/** Button level routing (Fn/AUX1..3) while diag is active. */
void diag_update_buttons(bool fn, bool aux1, bool aux2, bool aux3);

/** 10 ms periodic service — call from the app poll task. */
void diag_tick(void);

/* ── Host harness (USB console: "diag" / "dfake" / "dres") ──
 * The factory page can be driven remotely because the physical keys and
 * buttons may not be reachable on a bare board.  The fake self-test
 * injects synthetic key events through synthesizer_app_simulate_key()
 * (the real input path) and records the result in RAM + the log. */

/** Switch to Settings (if needed) and open the diagnostics page. */
void diag_harness_open(void);

/** Run the simulated input self-test (12 piano keys + 5 buttons) and
 *  record the result.  Opens the page automatically when not already
 *  active. */
void diag_harness_fake_keys(void);

/** Auto-run every step of the self-test (~15 s): injected keys/buttons,
 *  screen + WS2812 pattern sequences, USB/link check, ES8388 readback,
 *  speaker tone, encoder health + motor spin, phase R/L measurement and
 *  the SD card speed test.  Records one DIAG_RESULT line per step plus a
 *  DIAG_SUMMARY line. */
void diag_harness_auto_all(void);

/** Park the diagnostics page on one step (0..DIAG_STEP_COUNT-1) and run it —
 *  used by the host harness ("dgoN" console command) to inspect or capture a
 *  single panel. */
void diag_harness_goto(uint8_t step);

/** Simulate one C-High press (the "dch" console command) — runs/re-runs
 *  the current check exactly as pressing C-High would. */
void diag_harness_chigh(void);

/** Simulate one piano-key press (the "dkeyN" console command, N = 0..9 →
 *  notes C..A) exactly as pressing that key would. */
void diag_harness_key(uint8_t note);

/** Simulate one Fn press (the "dfn" console command) — marks the button
 *  and cycles to the next check, exactly as a real press would. */
void diag_harness_fn(void);

/** Re-print the last recorded harness results ("DIAG_RESULT ..." lines,
 *  plus "DIAG_SUMMARY ..." when the last run was an auto-run). */
void diag_harness_report(void);

#ifdef __cplusplus
}
#endif
