/*
 * i2c_connection_monitor.h — I²C Connection Status Monitor
 * Board A (Master) — lvgl_test project
 *
 * Monitors connection status of Board B (Motor/FOC) and Board C (Audio)
 * via periodic heartbeat/ping mechanism.
 */
#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BOARD_STATUS_UNKNOWN = 0,
    BOARD_STATUS_CONNECTED,
    BOARD_STATUS_DISCONNECTED,
    BOARD_STATUS_TIMEOUT
} board_status_t;

typedef struct {
    board_status_t motor_board;    /* Board B - FOC controller */
    board_status_t audio_board;    /* Board C - Sound engine */
    uint32_t motor_last_seen_ms;
    uint32_t audio_last_seen_ms;
    uint16_t motor_fail_count;
    uint16_t audio_fail_count;
} i2c_connection_status_t;

/**
 * Initialize connection monitor task.
 * Starts periodic ping task that checks Board B and Board C.
 */
esp_err_t i2c_connection_monitor_init(void);

/**
 * Get current connection status snapshot.
 */
void i2c_connection_monitor_get_status(i2c_connection_status_t *status);

/**
 * Get status of specific board.
 */
board_status_t i2c_connection_monitor_get_board_status(uint8_t i2c_addr);

/**
 * Manual ping to specific board (returns true if ACK received).
 */
bool i2c_connection_monitor_ping(uint8_t i2c_addr);

#ifdef __cplusplus
}
#endif