/*
 * battery_monitor.h — Battery monitor header
 * Multi-ESP32 Synthesizer - Board A
 */
#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Callback invoked when battery level changes significantly.
 * @param mv        battery voltage in millivolts
 * @param percent   0-100 charge estimate
 * @param user_data opaque pointer passed at init
 */
typedef void (*battery_callback_t)(int mv, int percent, void *user_data);

esp_err_t battery_monitor_init(battery_callback_t callback, void *user_data);
esp_err_t battery_monitor_deinit(void);

#ifdef __cplusplus
}
#endif