/*
 * i2c_connection_monitor.c — Inter‑Board Connection Status Monitor
 * Board A (Master) — lvgl_test project
 *
 * Monitors connectivity with Board B (Motor — via UART ping) and
 * Board C (Audio — via I²C probe).  Board B pings replaced I²C master
 * writes with UART‑framed CMD_PING packets on UART0.
 */
#include "i2c_connection_monitor.h"
#include "i2c_master.h"
#include "i2c_protocol.h"
#include "motor_comm.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"

static const char *TAG = "MONITOR";

#define PING_INTERVAL_MS        250
#define TIMEOUT_THRESHOLD_MS    2000

static i2c_connection_status_t s_status = {
    .motor_board = BOARD_STATUS_UNKNOWN,
    .audio_board = BOARD_STATUS_UNKNOWN,
    .motor_last_seen_ms = 0,
    .audio_last_seen_ms = 0,
    .motor_fail_count = 0,
    .audio_fail_count = 0,
};

static TaskHandle_t s_monitor_task_handle = NULL;

/* ── Board B ping — checks for recent PONG response ─ */
static bool motor_board_ping(void)
{
    /* Send PING first, then check if Board B is alive (PONG received) */
    motor_comm_ping();
    return motor_comm_is_alive();
}

/* ── Board C ping — I²C probe (unchanged) ────────── */
static bool audio_board_ping(void)
{
    uint8_t ping_cmd = 0xFF;
    esp_err_t ret = i2c_master_send(I2C_ADDR_AUDIO, &ping_cmd, 1);
    return (ret == ESP_OK);
}

/* ── Public API: generic ping (kept for Board C) ── */
bool i2c_connection_monitor_ping(uint8_t i2c_addr)
{
    if (i2c_addr == I2C_ADDR_MOTOR) {
        return motor_board_ping();
    } else if (i2c_addr == I2C_ADDR_AUDIO) {
        return audio_board_ping();
    }
    return false;
}

static void update_board_status(uint8_t addr, bool ping_success)
{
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

static void monitor_task(void *pvParameters)
{
    (void)pvParameters;
    ESP_LOGI(TAG, "Connection monitor task started (UART→B, I²C→C)");

    uint32_t now_ms = esp_timer_get_time() / 1000;
    s_status.motor_last_seen_ms = now_ms;
    s_status.audio_last_seen_ms = now_ms;

    for (;;) {
        bool motor_ok = motor_board_ping();
        update_board_status(I2C_ADDR_MOTOR, motor_ok);

        vTaskDelay(pdMS_TO_TICKS(10));

        bool audio_ok = audio_board_ping();
        update_board_status(I2C_ADDR_AUDIO, audio_ok);

        static uint32_t last_log_ms = 0;
        now_ms = esp_timer_get_time() / 1000;
        if ((now_ms - last_log_ms) > 700) {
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

esp_err_t i2c_connection_monitor_init(void)
{
    if (s_monitor_task_handle != NULL) {
        ESP_LOGW(TAG, "Monitor task already running");
        return ESP_OK;
    }

    BaseType_t ret = xTaskCreate(monitor_task, "conn_monitor",
                                   4096, NULL, 3, &s_monitor_task_handle);
    if (ret != pdPASS) {
        ESP_LOGE(TAG, "Failed to create monitor task");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Connection monitor initialized");
    return ESP_OK;
}

void i2c_connection_monitor_get_status(i2c_connection_status_t *status)
{
    if (status) {
        *status = s_status;
    }
}

board_status_t i2c_connection_monitor_get_board_status(uint8_t i2c_addr)
{
    if (i2c_addr == I2C_ADDR_MOTOR) {
        return s_status.motor_board;
    } else if (i2c_addr == I2C_ADDR_AUDIO) {
        return s_status.audio_board;
    }
    return BOARD_STATUS_UNKNOWN;
}