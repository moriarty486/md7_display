/*
 * led_strip.h — WS2812 LED strip driver for Board A
 *
 * Manages 18 LEDs: 12 piano keys + 2 function buttons (FN, C_HIGH)
 * + 4 extra LEDs (indices 14-17, currently held white for wiring test).
 * Called from synthesizer main loop and sound_comm RX task.
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LED_STRIP_NUM_LEDS  18
#define NUM_KEYS            12

/* ── Public API ────────────────────────────────── */

/** Initialise the WS2812 strip (all LEDs off). */
void led_strip_init(void);

/** Refresh all LEDs based on current synth state.
 *  Thread-safe — guards RMT access with a mutex. */
void led_refresh(void);

/** Set master brightness (0–100%). */
void led_strip_set_brightness(uint8_t pct);

/** Mark boot complete — LEDs stay dim until this is called. */
void led_strip_set_boot_done(void);

/** Get current brightness (0–100%). */
uint8_t led_strip_get_brightness(void);

/** Turn all LEDs off immediately (thread-safe). */
void led_strip_all_off(void);

/* ── Factory test patterns (Settings → Diagnostics) ──
 * While a pattern is active, led_refresh() keeps re-rendering it at its
 * normal scan rate, so the mode UI cannot overwrite the test.  Patterns
 * run at full brightness (independent of the persisted brightness). */
typedef enum {
    LED_TEST_RED = 0,
    LED_TEST_GREEN,
    LED_TEST_BLUE,
    LED_TEST_WHITE,
    LED_TEST_CHASE,        /* one lit LED walks the strip */
    LED_TEST_OFF,
    LED_TEST_PATTERN_COUNT
} led_test_pattern_t;

/** Select and immediately render a factory test pattern. */
void led_strip_test_pattern(uint8_t pattern);

/** End the test — normal led_refresh() output resumes on the next scan. */
void led_strip_test_pattern_off(void);

/** Key guidance overlay for the MIDI / USB Out page: lights only the keys that
 *  do something there (C/C# = value, D/D# = row) so the mapping is visible on
 *  the instrument instead of only on the screen. Cleared on mode exit. */
void led_midi_hint(bool on);

/* ── AUX button guidance (extra LEDs 14-17) ──
 * Physical order: [14] AUX1 [15] AUX2 [16] AUX3 [17] — a button's hint
 * lights the LEDs flanking it (a shared LED merges both neighbours).
 * Calculated per page (aux_hints_poll in synthesizer_app.c) and rendered
 * inside led_refresh() at hint brightness. */
typedef enum {
    LED_AUX_OFF = 0,   /* no action on this page                  */
    LED_AUX_TAP,       /* dim white — tap action available (idle) */
    LED_AUX_GO,        /* green MAX — starts the transport        */
    LED_AUX_STOP,      /* red MAX — stops the transport / playing */
    LED_AUX_REC,       /* red MAX blink — recording               */
    LED_AUX_ATTN,      /* amber MAX blink — attention (error/...) */
    LED_AUX_BACK,      /* soft alternating white — back/exit      */
} led_aux_hint_t;

/** Set the three AUX hint states; hold_mask bit0/1/2 = that button also
 *  has a hold action (its colour breathes slowly). */
void led_aux_hints(uint8_t h1, uint8_t h2, uint8_t h3, uint8_t hold_mask);

/** Log the last colours pushed to each LED (bench check; the strip itself
 *  cannot be read back). */
void board_led_debug_dump(void);

#ifdef __cplusplus
}
#endif
