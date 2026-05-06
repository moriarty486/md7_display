/*
 * sound_comm.h — I²C Master Communication to Sound Engine (Board C)
 */
#pragma once
#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Initialize I²C to Board C (ES8388 codec control + synth params).
 *  Uses I2C_NUM_1 (private bus) to slave at I2C_ADDR_SOUND_ENGINE. */
esp_err_t sound_comm_init(void);

/** Send a MIDI Note-On to the sound engine.
 *  note: 0–127, velocity: 0–127. */
esp_err_t sound_comm_note_on(uint8_t note, uint8_t velocity);

/** Send a MIDI Note-Off to the sound engine. */
esp_err_t sound_comm_note_off(uint8_t note, uint8_t velocity);

/** Set a synthesis parameter (register-based). */
esp_err_t sound_comm_set_param(uint8_t param_id, uint8_t value);

/** Request the current CPU load / underrun flag from Board C. */
esp_err_t sound_comm_get_status(uint8_t *cpu_load_pct, uint8_t *underrun);

/** Mute / unmute audio output. */
esp_err_t sound_comm_set_mute(bool mute);

#ifdef __cplusplus
}
#endif