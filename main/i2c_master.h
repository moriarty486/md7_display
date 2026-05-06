/*
 * i2c_master.h — Board A I²C master driver header
 * Multi-ESP32 Synthesizer
 */
#pragma once

#include "esp_err.h"
#include "driver/i2c_types.h"
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t i2c_master_init(i2c_port_t port, int sda_pin, int scl_pin,
                          uint32_t freq_hz);

esp_err_t i2c_master_send(uint8_t addr, const uint8_t *data, size_t len);

esp_err_t i2c_master_send_receive(uint8_t addr, const uint8_t *tx_data,
                                  size_t tx_len, uint8_t *rx_data,
                                  size_t rx_len);

esp_err_t i2c_master_write_byte(uint8_t addr, uint8_t reg, uint8_t value);

esp_err_t i2c_master_read_bytes(uint8_t addr, uint8_t reg, uint8_t *rx,
                                size_t rx_len);

esp_err_t i2c_master_deinit(void);

#ifdef __cplusplus
}
#endif