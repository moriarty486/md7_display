/*
 * motor_comm.c — Board A → Board B Motor Command Interface (UART)
 *
 * Replaces the I²C master stub with real UART0 framing.
 *
 * Frame format (identical to Board B's parser):
 *   SYNC (0xAA) | LENGTH (1B) | CMD (1B) | DATA… | CHECKSUM (1B)
 *   LENGTH  = 1 + len(DATA)      (CMD byte counted)
 *   CHECKSUM = XOR of LENGTH, CMD, and all DATA bytes
 *
 * Uses UART0 (shared with serial console — UART_NUM_0 is referenced here,
 * but Board A may use USB-CDC for console; verify sdkconfig).
 */

#include "motor_comm.h"
#include "i2c_protocol.h"
#include "pin_config_a.h"
#include "driver/uart.h"
#include "esp_log.h"
#include <string.h>

static const char *TAG = "MOTOR_COMM";

/* ── Frame constants ─────────────────────────────── */
#define FRAME_SYNC      0xAA
#define FRAME_MAX_DATA  128
#define FRAME_MAX_TOTAL (3 + 1 + FRAME_MAX_DATA)  /* SYNC + LEN + CMD + DATA + CS */

/* ── Track driver state ──────────────────────────── */
static bool s_initialised = false;

/* ── Internal: assemble and send a frame ─────────── */
static esp_err_t motor_comm_send_frame(uint8_t cmd, const uint8_t *data,
                                       size_t data_len)
{
    if (!s_initialised) {
        ESP_LOGE(TAG, "Not initialised — call motor_comm_init() first");
        return ESP_ERR_INVALID_STATE;
    }

    if (data_len > FRAME_MAX_DATA) {
        ESP_LOGE(TAG, "Data too long: %u > %u", (unsigned)data_len,
                 FRAME_MAX_DATA);
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t frame[FRAME_MAX_TOTAL];
    size_t  pos = 0;

    /* SYNC */
    frame[pos++] = FRAME_SYNC;

    /* LENGTH = 1 (CMD) + data_len */
    uint8_t pkt_len = (uint8_t)(1 + data_len);
    frame[pos++] = pkt_len;

    /* CMD */
    frame[pos++] = cmd;

    /* DATA */
    if (data_len > 0 && data != NULL) {
        memcpy(&frame[pos], data, data_len);
        pos += data_len;
    }

    /* CHECKSUM = XOR of LENGTH, CMD, DATA */
    uint8_t checksum = pkt_len ^ cmd;
    for (size_t i = 0; i < data_len; i++) {
        checksum ^= data[i];
    }
    frame[pos++] = checksum;

    /* Flush RX buffer to discard any stale bytes before sending */
    uart_flush_input(UART_B_PORT);

    /* Transmit */
    int sent = uart_write_bytes(UART_B_PORT, (const char *)frame, pos);
    if (sent != (int)pos) {
        ESP_LOGE(TAG, "uart_write_bytes short: %d/%u", sent, (unsigned)pos);
        return ESP_FAIL;
    }

    /* Wait for TX to complete */
    esp_err_t err = uart_wait_tx_done(UART_B_PORT, pdMS_TO_TICKS(10));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "uart_wait_tx_done timeout");
    }

    return ESP_OK;
}

/* ── Public API ──────────────────────────────────── */

esp_err_t motor_comm_init(void)
{
    if (s_initialised) {
        ESP_LOGW(TAG, "Already initialised");
        return ESP_OK;
    }

    uart_config_t uart_config = {
        .baud_rate           = UART_B_BAUD_DEFAULT,
        .data_bits           = UART_DATA_8_BITS,
        .parity              = UART_PARITY_DISABLE,
        .stop_bits           = UART_STOP_BITS_1,
        .flow_ctrl           = UART_HW_FLOWCTRL_DISABLE,
        .rx_flow_ctrl_thresh = 0,
        .source_clk          = UART_SCLK_DEFAULT,
    };

    esp_err_t err = uart_param_config(UART_B_PORT, &uart_config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "uart_param_config: %s", esp_err_to_name(err));
        return err;
    }

    err = uart_set_pin(UART_B_PORT, PIN_UART_B_TX, PIN_UART_B_RX,
                       UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "uart_set_pin: %s", esp_err_to_name(err));
        return err;
    }

    err = uart_driver_install(UART_B_PORT, 512, 512,
                               0, NULL, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "uart_driver_install: %s", esp_err_to_name(err));
        return err;
    }

    s_initialised = true;
    ESP_LOGI(TAG, "Motor comm UART ready: TX=IO%d RX=IO%d baud=%d",
             PIN_UART_B_TX, PIN_UART_B_RX, UART_B_BAUD_DEFAULT);
    return ESP_OK;
}

esp_err_t motor_comm_send(uint8_t cmd, const uint8_t *data, size_t len)
{
    return motor_comm_send_frame(cmd, data, len);
}

/* ── High‑level command wrappers ─────────────────── */

esp_err_t motor_comm_set_torque(uint8_t motor_idx, int8_t torque_signed)
{
    /* Torque range is -100 … +100; single byte payload          */
    uint8_t data[2] = { motor_idx, (uint8_t)torque_signed };
    return motor_comm_send_frame(CMD_SET_MOTOR_TORQUE, data, sizeof(data));
}

esp_err_t motor_comm_set_angle(uint8_t motor_idx, uint16_t angle_deg)
{
    /* Payload: motor(1) + angle_hi(1) + angle_lo(1)             */
    uint8_t data[3] = {
        motor_idx,
        (uint8_t)(angle_deg >> 8),
        (uint8_t)(angle_deg & 0xFF)
    };
    return motor_comm_send_frame(CMD_SET_MOTOR_ANGLE, data, sizeof(data));
}

esp_err_t motor_comm_get_angle(uint8_t motor_idx, uint16_t *angle_deg)
{
    /* Send READ_MOTOR_ANGLE command; response handled
     * asynchronously by Board B — stub returns 0 for now.       */
    uint8_t data[1] = { motor_idx };
    esp_err_t err = motor_comm_send_frame(CMD_READ_MOTOR_ANGLE, data, 1);
    if (angle_deg) *angle_deg = 0;   /* stub */
    return err;
}

esp_err_t motor_comm_get_torque(uint8_t motor_idx, uint8_t *torque_pct)
{
    /* Stub — actual torque readback not yet implemented.         */
    (void)motor_idx;
    if (torque_pct) *torque_pct = 0;
    return ESP_OK;
}

esp_err_t motor_comm_estop(void)
{
    /* Stop both motors */
    uint8_t stop0[2] = { 0, 0 };  /* motor 0, torque 0 */
    uint8_t stop1[2] = { 1, 0 };  /* motor 1, torque 0 */
    esp_err_t err0 = motor_comm_send_frame(CMD_SET_MOTOR_TORQUE, stop0, 2);
    esp_err_t err1 = motor_comm_send_frame(CMD_SET_MOTOR_TORQUE, stop1, 2);
    ESP_LOGW(TAG, "E-STOP: both motors set to zero torque");
    return (err0 == ESP_OK && err1 == ESP_OK) ? ESP_OK : ESP_FAIL;
}

esp_err_t motor_comm_ping(void)
{
    /* PING is command byte 0xFF with no payload */
    return motor_comm_send_frame(CMD_PING, NULL, 0);
}