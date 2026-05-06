/*
 * sound_comm.c — I²C Master Communication to Sound Engine (Stub)
 *
 * Phase 2 skeleton. Real I²C register writes to Board C in Phase 3.
 */
#include "sound_comm.h"
#include "i2c_master.h"
#include "i2c_protocol.h"
#include "esp_log.h"
#include <string.h>

static const char *TAG = "SOUND_COMM";

esp_err_t sound_comm_init(void) {
    ESP_LOGI(TAG, "Sound-engine comm initialised (stub)");
    return ESP_OK;
}

esp_err_t sound_comm_note_on(uint8_t note, uint8_t velocity) {
    /* TODO Phase 3: i2c_master_register_write_cb(I2C_ADDR_SOUND_ENGINE, ...) */
    (void)note;
    (void)velocity;
    return ESP_OK;
}

esp_err_t sound_comm_note_off(uint8_t note, uint8_t velocity) {
    (void)note;
    (void)velocity;
    return ESP_OK;
}

esp_err_t sound_comm_set_param(uint8_t param_id, uint8_t value) {
    (void)param_id;
    (void)value;
    return ESP_OK;
}

esp_err_t sound_comm_get_status(uint8_t *cpu_load_pct, uint8_t *underrun) {
    if (cpu_load_pct) *cpu_load_pct = 0;
    if (underrun)     *underrun = 0;
    return ESP_OK;
}

esp_err_t sound_comm_set_mute(bool mute) {
    ESP_LOGI(TAG, "Mute: %s", mute ? "ON" : "OFF");
    return ESP_OK;
}