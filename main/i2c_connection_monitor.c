/*
 * i2c_connection_monitor.c — I²C Connection Status Monitor Implementation
 * Board A (Master) — lvgl_test project
 *
 * Periodically pings Board B (0x09) and Board C (0x0A) to verify connectivity.
 * Uses non-blocking I²C probes to avoid interfering with normal communication.
 */
#include "i2c_connection_monitor.h"
#include "i2c_master.h"
#include "i2c_protocol.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"

static const char *TAG = "I2C_MONITOR";

#define PING_INTERVAL_MS        500    /* Check every 500ms */
#define TIMEOUT_THRESHOLD_MS    2000   /* Mark disconnected after 2s */
#define PING_CMD                0xFF   /* Heartbeat/ping command */

static i2c_connection_status_t s_status = {
    .motor_board = BOARD_STATUS_UNKNOWN,
    .audio_board = BOARD_STATUS_UNKNOWN,
    .motor_last_seen_ms = 0,
    .audio_last_seen_ms = 0,
    .motor_fail_count = 0,
    .audio_fail_count = 0,
};

static TaskHandle_t s_monitor_task_handle = NULL;

/**
 * Ping a board by sending a single byte (0xFF heartbeat command).
 * Returns true if ACK received, false otherwise.
 */
bool i2c_connection_monitor_ping(uint8_t i2c_addr) {
    uint8_t ping_cmd = PING_CMD;
    esp_err_t ret = i2c_master_send(i2c_addr, &ping_cmd, 1);
    return (ret == ESP_OK);
}

/**
 * Update status for a specific board based on ping result.
 */
static void update_board_status(uint8_t addr, bool ping_success) {
    uint32_t now_ms = esp_timer_get_time() / 1000;

    if (addr == I2C_ADDR_MOTOR) {
        if (ping_success) {
            s_status.motor_board = BOARD_STATUS_CONNECTED;
            s_status.motor_last_seen_ms = now_ms;
            s_status.motor_fail_count = 0;
        } else {
            s_status.motor_fail_count++;
            if ((now_ms - s_status.motor_last_seen_ms) > TIMEOUT_THRESHOLD_MS) {
                s_status.motor_board = BOARD_STATUS_DISCONNECTED;
            } else {
                s_status.motor_board = BOARD_STATUS_TIMEOUT;
            }
        }
    } else if (addr == I2C_ADDR_AUDIO) {
        if (ping_success) {
            s_status.audio_board = BOARD_STATUS_CONNECTED;
            s_status.audio_last_seen_ms = now_ms;
            s_status.audio_fail_count = 0;
        } else {
            s_status.audio_fail_count++;
            if ((now_ms - s_status.audio_last_seen_ms) > TIMEOUT_THRESHOLD_MS) {
                s_status.audio_board = BOARD_STATUS_DISCONNECTED;
            } else {
                s_status.audio_board = BOARD_STATUS_TIMEOUT;
            }
        }
    }
}

/**
 * Monitor task — periodically pings both boards.
 */
static void i2c_monitor_task(void *pvParameters) {
    (void)pvParameters;
    ESP_LOGI(TAG, "I2C connection monitor task started");

    uint32_t now_ms = esp_timer_get_time() / 1000;
    s_status.motor_last_seen_ms = now_ms;
    s_status.audio_last_seen_ms = now_ms;

    for (;;) {
        bool motor_ok = i2c_connection_monitor_ping(I2C_ADDR_MOTOR);
        update_board_status(I2C_ADDR_MOTOR, motor_ok);

        vTaskDelay(pdMS_TO_TICKS(10));

        bool audio_ok = i2c_connection_monitor_ping(I2C_ADDR_AUDIO);
        update_board_status(I2C_ADDR_AUDIO, audio_ok);

        static uint32_t last_log_ms = 0;
        now_ms = esp_timer_get_time() / 1000;
        if ((now_ms - last_log_ms) > 5000) {
            ESP_LOGI(TAG, "Status: Motor=%s Audio=%s",
                     s_status.motor_board == BOARD_STATUS_CONNECTED ? "OK" :
                     s_status.motor_board == BOARD_STATUS_TIMEOUT ? "TIMEOUT" : "DISC",
                     s_status.audio_board == BOARD_STATUS_CONNECTED ? "OK" :
                     s_status.audio_board == BOARD_STATUS_TIMEOUT ? "TIMEOUT" : "DISC");
            last_log_ms = now_ms;
        }

        vTaskDelay(pdMS_TO_TICKS(PING_INTERVAL_MS - 10));
    }
}

esp_err_t i2c_connection_monitor_init(void) {
    if (s_monitor_task_handle != NULL) {
        ESP_LOGW(TAG, "Monitor task already running");
        return ESP_OK;
    }

    BaseType_t ret = xTaskCreate(i2c_monitor_task, "i2c_monitor",
                                   4096, NULL, 3, &s_monitor_task_handle);
    if (ret != pdPASS) {
        ESP_LOGE(TAG, "Failed to create monitor task");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "I2C connection monitor initialized");
    return ESP_OK;
}

void i2c_connection_monitor_get_status(i2c_connection_status_t *status) {
    if (status) {
        *status = s_status;
    }
}

board_status_t i2c_connection_monitor_get_board_status(uint8_t i2c_addr) {
    if (i2c_addr == I2C_ADDR_MOTOR) {
        return s_status.motor_board;
    } else if (i2c_addr == I2C_ADDR_AUDIO) {
        return s_status.audio_board;
    }
    return BOARD_STATUS_UNKNOWN;
}
