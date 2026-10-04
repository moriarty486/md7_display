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

/** Log the last colours pushed to each LED (bench check; the strip itself
 *  cannot be read back). */
void board_led_debug_dump(void);

#ifdef __cplusplus
}
#endif
