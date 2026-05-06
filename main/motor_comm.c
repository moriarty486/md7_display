/*
 * motor_comm.c — I²C Master Communication to Motor Controllers (Stub)
 *
 * Phase 2 skeleton. Real I²C register reads/writes filled in Phase 3.
 */
#include "motor_comm.h"
#include "i2c_master.h"
#include "i2c_protocol.h"
#include "esp_log.h"

static const char *TAG = "MOTOR_COMM";

esp_err_t motor_comm_init(void) {
    ESP_LOGI(TAG, "Motor comm initialised (stub)");
    return ESP_OK;
}

esp_err_t motor_comm_set_torque(uint8_t motor_idx, int8_t torque_signed) {
    /* TODO Phase 3: i2c_master_register_write_cb(...) */
    (void)motor_idx;
    (void)torque_signed;
    return ESP_OK;
}

esp_err_t motor_comm_set_angle(uint8_t motor_idx, uint16_t angle_deg) {
    (void)motor_idx;
    (void)angle_deg;
    return ESP_OK;
}

esp_err_t motor_comm_get_angle(uint8_t motor_idx, uint16_t *angle_deg) {
    (void)motor_idx;
    if (angle_deg) *angle_deg = 0;
    return ESP_OK;
}

esp_err_t motor_comm_get_torque(uint8_t motor_idx, uint8_t *torque_pct) {
    (void)motor_idx;
    if (torque_pct) *torque_pct = 0;
    return ESP_OK;
}

esp_err_t motor_comm_estop(void) {
    motor_comm_set_torque(0, 0);
    motor_comm_set_torque(1, 0);
    ESP_LOGW(TAG, "E-STOP: both motors set to zero torque");
    return ESP_OK;
}