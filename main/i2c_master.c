/*
 * i2c_master.c — Board A I²C master driver
 * Multi-ESP32 Synthesizer
 *
 * Wraps ESP-IDF v5.5 i2c_master bus API.
 * Sends commands to Board B (motor) and Board C (audio) over a shared bus.
 *
 * v5.5 API: per-address device handles (i2c_master_bus_add_device),
 *           no address arg on transmit/receive.
 */
#include "i2c_master.h"
#include "esp_log.h"
#include "driver/i2c_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "I2C_MASTER";

static i2c_master_bus_handle_t s_bus_handle = NULL;
static SemaphoreHandle_t s_i2c_mutex = NULL;
static uint32_t s_i2c_freq_hz = 100000;

/* ── cached device handles (created on first use) ── */
#define MAX_DEVICES 128
static i2c_master_dev_handle_t s_dev_handles[MAX_DEVICES];
static bool s_dev_valid[MAX_DEVICES];

static esp_err_t i2c_master_get_device(uint8_t addr,
                                       i2c_master_dev_handle_t *dev) {
    if (addr >= MAX_DEVICES) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_dev_valid[addr]) {
        *dev = s_dev_handles[addr];
        return ESP_OK;
    }

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = s_i2c_freq_hz,
    };
    esp_err_t ret = i2c_master_bus_add_device(s_bus_handle, &dev_cfg,
                                              &s_dev_handles[addr]);
    if (ret == ESP_OK) {
        s_dev_valid[addr] = true;
        *dev = s_dev_handles[addr];
    }
    return ret;
}

esp_err_t i2c_master_init(i2c_port_t port, int sda_pin, int scl_pin,
                          uint32_t freq_hz) {
    if (s_bus_handle != NULL) {
        ESP_LOGW(TAG, "I²C master already initialised");
        return ESP_OK;
    }

    s_i2c_mutex = xSemaphoreCreateMutex();
    if (s_i2c_mutex == NULL) {
        ESP_LOGE(TAG, "Failed to create I²C mutex");
        return ESP_ERR_NO_MEM;
    }

    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = port,
        .sda_io_num = sda_pin,
        .scl_io_num = scl_pin,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags = {.enable_internal_pullup = true},
    };

    s_i2c_freq_hz = freq_hz;
    esp_err_t ret = i2c_new_master_bus(&bus_cfg, &s_bus_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "i2c_new_master_bus failed: %s", esp_err_to_name(ret));
        vSemaphoreDelete(s_i2c_mutex);
        s_i2c_mutex = NULL;
        return ret;
    }

    /* clear device handle cache */
    for (int i = 0; i < MAX_DEVICES; i++) {
        s_dev_valid[i] = false;
        s_dev_handles[i] = NULL;
    }

    ESP_LOGI(TAG, "I²C master initialised on port %d (SDA=%d, SCL=%d, %lu Hz)",
             port, sda_pin, scl_pin, freq_hz);
    return ESP_OK;
}

esp_err_t i2c_master_send(uint8_t addr, const uint8_t *data, size_t len) {
    if (s_bus_handle == NULL || s_i2c_mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    i2c_master_dev_handle_t dev = NULL;
    esp_err_t ret = i2c_master_get_device(addr, &dev);
    if (ret != ESP_OK) {
        return ret;
    }

    if (xSemaphoreTake(s_i2c_mutex, pdMS_TO_TICKS(50)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    ret = i2c_master_transmit(dev, data, len, 300);
    xSemaphoreGive(s_i2c_mutex);
    return ret;
}

esp_err_t i2c_master_send_receive(uint8_t addr, const uint8_t *tx_data,
                                  size_t tx_len, uint8_t *rx_data,
                                  size_t rx_len) {
    if (s_bus_handle == NULL || s_i2c_mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    i2c_master_dev_handle_t dev = NULL;
    esp_err_t ret = i2c_master_get_device(addr, &dev);
    if (ret != ESP_OK) {
        return ret;
    }

    if (xSemaphoreTake(s_i2c_mutex, pdMS_TO_TICKS(50)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    ret = i2c_master_transmit_receive(dev, tx_data, tx_len,
                                      rx_data, rx_len, 300);
    xSemaphoreGive(s_i2c_mutex);
    return ret;
}

/* Convenience: write a single register-like byte to a device */
esp_err_t i2c_master_write_byte(uint8_t addr, uint8_t reg, uint8_t value) {
    uint8_t buf[2] = {reg, value};
    return i2c_master_send(addr, buf, sizeof(buf));
}

/* Convenience: write a register then read back bytes */
esp_err_t i2c_master_read_bytes(uint8_t addr, uint8_t reg, uint8_t *rx,
                                size_t rx_len) {
    if (s_bus_handle == NULL || s_i2c_mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    i2c_master_dev_handle_t dev = NULL;
    esp_err_t ret = i2c_master_get_device(addr, &dev);
    if (ret != ESP_OK) {
        return ret;
    }

    if (xSemaphoreTake(s_i2c_mutex, pdMS_TO_TICKS(50)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    /* Send register address, then read */
    ret = i2c_master_transmit_receive(dev, &reg, 1, rx,
                                      rx_len, 300);
    xSemaphoreGive(s_i2c_mutex);
    return ret;
}

esp_err_t i2c_master_deinit(void) {
    if (s_bus_handle != NULL) {
        /* remove all devices first */
        for (int i = 0; i < MAX_DEVICES; i++) {
            if (s_dev_valid[i]) {
                i2c_master_bus_rm_device(s_dev_handles[i]);
                s_dev_handles[i] = NULL;
                s_dev_valid[i] = false;
            }
        }
        esp_err_t ret = i2c_del_master_bus(s_bus_handle);
        s_bus_handle = NULL;
        if (s_i2c_mutex != NULL) {
            vSemaphoreDelete(s_i2c_mutex);
            s_i2c_mutex = NULL;
        }
        return ret;
    }
    return ESP_OK;
}