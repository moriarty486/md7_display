/*
 * motor_comm.h — I²C Master Communication to Motor Controllers (Boards B)
 */
#pragma once
#include "esp_err.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Initialize I²C master to the two motor-controller slaves.
 *  Uses I2C_NUM_0 (shared bus). Slaves at I2C_ADDR_MOTOR_0 and I2C_ADDR_MOTOR_1. */
esp_err_t motor_comm_init(void);

/** Send a torque command to the specified motor (0 or 1).
 *  torque_signed: -127 (full CCW) to +127 (full CW). */
esp_err_t motor_comm_set_torque(uint8_t motor_idx, int8_t torque_signed);

/** Send a target angle to the specified motor (0 or 1).
 *  angle_deg: 0–360 degrees. */
esp_err_t motor_comm_set_angle(uint8_t motor_idx, uint16_t angle_deg);

/** Read back the current angle from a motor (blocking).
 *  angle_deg: output in degrees 0–360. */
esp_err_t motor_comm_get_angle(uint8_t motor_idx, uint16_t *angle_deg);

/** Read back the current torque percentage from a motor.
 *  torque_pct: 0–100. */
esp_err_t motor_comm_get_torque(uint8_t motor_idx, uint8_t *torque_pct);

/** Emergency stop both motors (torque = 0). */
esp_err_t motor_comm_estop(void);

#ifdef __cplusplus
}
#endif