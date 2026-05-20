/*
 * sound_comm.h — UART Communication to Sound Engine (Board C)
 */
#pragma once
#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Initialize UART link to Board C for synth commands.
 *  Uses UART2 (private bus).  TX=GPIO42, RX=GPIO41. */
esp_err_t sound_comm_init(void);

/**
 * Send a framed command to Board C (fire‑and‑forget).
 *
 * @param cmd    Command byte (from i2c_protocol.h)
 * @param data   Payload bytes (may be NULL if len == 0)
 * @param len    Number of payload bytes
 * @return ESP_OK on success
 */
esp_err_t sound_comm_send(uint8_t cmd, const uint8_t *data, size_t len);

/** Send a MIDI Note-On to the sound engine.
 *  note: 0–127, velocity: 0–127. */
esp_err_t sound_comm_note_on(uint8_t note, uint8_t velocity);

/** Send a MIDI Note-Off to the sound engine. */
esp_err_t sound_comm_note_off(uint8_t note, uint8_t velocity);

/**
 * Fire‑and‑forget 12-key bitmask to Board C (maximises response time).
 * Bit 0 = key 1 (C4), bit 11 = key 12 (B4).  1 = pressed, 0 = released.
 * Board C XORs with previous mask and fires note on/off for each changed bit.
 *
 * @param mask  16-bit bitmask of currently pressed piano keys
 * @return ESP_OK on successful transmission
 */
esp_err_t sound_comm_send_keypress_bits(uint16_t mask);

/** Set a synthesis parameter (register-based). */
esp_err_t sound_comm_set_param(uint8_t param_id, uint8_t value);

/** Select a sound effect preset on Board C (see sound_fx_t enum). */
esp_err_t sound_comm_set_sound_fx(uint8_t fx_id);

/** Request the current CPU load / underrun flag from Board C. */
esp_err_t sound_comm_get_status(uint8_t *cpu_load_pct, uint8_t *underrun);

/** Mute / unmute audio output. */
esp_err_t sound_comm_set_mute(bool mute);

/**
 * Send a heartbeat ping to Board C (CMD_PING, 0xFF).
 * Returns ESP_OK if UART link is up.
 */
esp_err_t sound_comm_ping(void);

/**
 * Check if Board C is alive (PONG received within last 2 seconds).
 *
 * @return true if a CMD_PONG response was received recently
 */
bool sound_comm_is_alive(void);

/**
 * Get cached Board C status (CPU load % and underrun flag).
 * Values are updated on every PONG response from the 250ms ping cycle
 * and on explicit REQ_STATUS responses.
 *
 * @param cpu_load_pct  [out] CPU load 0–100, NULL to ignore
 * @param underrun      [out] 1 if underrun occurred, 0 if clean, NULL to ignore
 */
void sound_comm_get_cached_status(uint8_t *cpu_load_pct, uint8_t *underrun);

#ifdef __cplusplus
}
#endif