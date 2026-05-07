/*
 * piano_keyboard.h — Piano keyboard scanner header
 * Multi-ESP32 Synthesizer - Board A
 */
#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Callback invoked on note events.
 * @param note     MIDI note number (0-127)
 * @param velocity 0 = note off, >0 = velocity
 * @param on       true if note on, false if note off
 * @param user_data opaque pointer passed at init
 */
typedef void (*piano_key_callback_t)(uint8_t note, uint8_t velocity, bool on,
                                     void *user_data);

esp_err_t piano_keyboard_init(piano_key_callback_t callback, void *user_data);
esp_err_t piano_keyboard_deinit(void);

/** Return true if key index [0..NUM_PIANO_KEYS-1] is currently pressed. */
bool piano_keyboard_is_pressed(int index);

/** Return the MIDI note number for key index [0..NUM_PIANO_KEYS-1]. */
uint8_t piano_keyboard_note_for_index(int index);

#ifdef __cplusplus
}
#endif