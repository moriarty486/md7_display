/*
 * motor_comm.c — Board A → Board B Motor Command Interface (UART)
 *
 * Replaces the I²C master stub with real UART1 framing.
 *
 * Frame format (identical to Board B's parser):
 *   SYNC (0xAA) | LENGTH (1B) | CMD (1B) | DATA… | CHECKSUM (1B)
 *   LENGTH  = 1 + len(DATA)      (CMD byte counted)
 *   CHECKSUM = XOR of LENGTH, CMD, and all DATA bytes
 *
 * Uses UART1 (console is on USB-CDC / UART0, so UART1 is free).
 */

#include "comm/motor_comm.h"
#include "md7_protocol.h"
#include "md7_uart_frame.h"
#include "modes/mode_drum_looper.h"
#include "core/pin_config_a.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include "freertos/task.h"
#include <stdatomic.h>
#include <string.h>

static const char *TAG = "MOTOR_COMM";

/* Frame constants (UART_FRAME_*) come from md7_uart_frame.h. */

/* ── Track driver state ──────────────────────────── */
static bool s_initialised = false;
static portMUX_TYPE s_state_mux = portMUX_INITIALIZER_UNLOCKED;
static int64_t s_last_pong_us = 0;
#define PONG_TIMEOUT_US (2 * 1000 * 1000)  /* 2 seconds */

/* ── Octave shift state (Board B → Board A) ──────── */
static int8_t s_current_octave = 0;
static bool   s_octave_valid = false;
static bool   s_octave_updated = false;

/* ── Motor angle cache (Phase 1.2) ────────────────── */
static float  s_m0_angle_deg = 0.0f;
static float  s_m1_angle_deg = 0.0f;
static float  s_m0_velocity_deg_s = 0.0f;
static float  s_m1_velocity_deg_s = 0.0f;
static bool   s_angles_updated = false;

/* ── Fast shaft telemetry (CMD_SHAFT_TELEMETRY) ──
 * Absolute angle + FOC rate from Board B every 2 ms.  Kept separate from the
 * status cache above so the Turntable can read a fresh sample regardless of
 * where the 5 ms status / 10 ms mode-poll cadence happens to be. */
static float    s_shaft_angle_deg[2] = { 0.0f, 0.0f };
static float    s_shaft_rate_deg_s[2] = { 0.0f, 0.0f };
static uint32_t s_shaft_generation = 0;
static motor_shaft_cb_t s_shaft_cb = NULL;

static uint8_t s_m0_notch = 0;
static uint8_t s_m1_notch = 0;
static bool    s_notches_updated = false;
static uint32_t s_status_generation = 0;

/* ── Factory diagnostic reply (CMD_DIAG_MOTOR) ────── */
static bool    s_diag_updated = false;
static uint8_t s_diag_motor = 0;
static uint8_t s_diag_field_status = 0;
static bool    s_diag_healthy = false;
static float   s_diag_angle_deg = 0.0f;
static float   s_diag_velocity_deg_s = 0.0f;

/* ── Factory drive-response reply (CMD_DIAG_MOTOR_DRIVE) ── */
static uint8_t  s_elec_motor = 0;
static uint8_t  s_elec_ok = 0;
static uint16_t s_elec_resp[3] = { 0, 0, 0 };
static bool     s_elec_updated = false;

/* ── Forward ─────────────────────────────────────── */
void motor_comm_test_ack(uint16_t seq);

/* ── Internal: assemble and send a frame ─────────── */
/* Firmware version reported by Board B (CMD_FW_VERSION). */
static uint8_t s_fw_ver[3];
static volatile bool s_fw_ver_ok = false;

static esp_err_t motor_comm_send_frame(uint8_t cmd, const uint8_t *data,
                                       size_t data_len)
{
    if (!s_initialised) {
        ESP_LOGE(TAG, "Not initialised — call motor_comm_init() first");
        return ESP_ERR_INVALID_STATE;
    }

    if (data_len > UART_FRAME_MAX_DATA) {
        ESP_LOGE(TAG, "Data too long: %u > %u", (unsigned)data_len,
                 UART_FRAME_MAX_DATA);
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t frame[UART_FRAME_MAX_TOTAL];
    size_t  pos = 0;

    /* SYNC */
    frame[pos++] = UART_FRAME_SYNC;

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

    /* NOTE: Do NOT flush RX — Board B sends status packets continuously.
     * Flushing would discard angle data needed by the poll loop. */

    /* Transmit */
    int sent = uart_write_bytes(UART_B_PORT, (const char *)frame, pos);
    if (sent != (int)pos) {
        ESP_LOGE(TAG, "uart_write_bytes short: %d/%u", sent, (unsigned)pos);
        return ESP_FAIL;
    }

    /* Wait for TX — PING is infrequent, 10ms is fine */
    esp_err_t err = uart_wait_tx_done(UART_B_PORT, pdMS_TO_TICKS(2));
    if (err != ESP_OK) {
        //ESP_LOGW(TAG, "uart_wait_tx_done timeout");
    }

    return ESP_OK;
}

/* ── Fast send: no wait_tx_done — for fire-and-forget angle commands */
static esp_err_t motor_comm_send_frame_fast(uint8_t cmd, const uint8_t *data,
                                            size_t data_len)
{
    if (!s_initialised) return ESP_ERR_INVALID_STATE;
    if (data_len > UART_FRAME_MAX_DATA) return ESP_ERR_INVALID_ARG;

    uint8_t frame[UART_FRAME_MAX_TOTAL];
    size_t pos = 0;
    frame[pos++] = UART_FRAME_SYNC;
    uint8_t pkt_len = (uint8_t)(1 + data_len);
    frame[pos++] = pkt_len;
    frame[pos++] = cmd;
    uint8_t checksum = pkt_len ^ cmd;
    for (size_t i = 0; i < data_len; i++) {
        frame[pos++] = data[i];
        checksum ^= data[i];
    }
    frame[pos++] = checksum;

    int sent = uart_write_bytes(UART_B_PORT, (const char *)frame, pos);
    if (sent != (int)pos) return ESP_FAIL;
    return ESP_OK;
}

/* ── RX task: listen for Board B responses ────────── */

static void motor_comm_rx_task(void *pvParameters)
{
    (void)pvParameters;
    ESP_LOGI(TAG, "RX task started — listening for Board B responses");

    typedef enum { RXS_SYNC, RXS_LEN, RXS_DATA, RXS_CS } rx_state_t;
    static rx_state_t state = RXS_SYNC;
    static uint8_t buf[UART_FRAME_MAX_TOTAL];
    static uint8_t data_idx = 0;
    static uint8_t exp_len = 0;
    static uint8_t cmd = 0;

    /* Reset state machine on task start */
    state = RXS_SYNC;
    data_idx = 0;
    exp_len = 0;
    cmd = 0;

    for (;;) {
        uint8_t b;
        int n = uart_read_bytes(UART_B_PORT, &b, 1, pdMS_TO_TICKS(100));
        if (n != 1) continue;

        switch (state) {
        case RXS_SYNC:
            if (b == UART_FRAME_SYNC) state = RXS_LEN;
            break;
        case RXS_LEN:
            if (b >= 1 && b <= (UART_FRAME_MAX_DATA + 1)) {
                exp_len = b;
                data_idx = 0;
                state = RXS_DATA;
            } else {
                state = RXS_SYNC;
            }
            break;
        case RXS_DATA:
            buf[data_idx++] = b;
            if (data_idx >= exp_len) state = RXS_CS;
            break;
        case RXS_CS: {
            uint8_t calc = exp_len;
            for (uint8_t i = 0; i < data_idx; i++) calc ^= buf[i];
            if (b == calc) {
                cmd = buf[0];
                if (cmd == CMD_FW_VERSION && data_idx >= 4) {
                    s_fw_ver[0] = buf[1];
                    s_fw_ver[1] = buf[2];
                    s_fw_ver[2] = buf[3];
                    s_fw_ver_ok = true;
                } else if (cmd == CMD_PONG) {
                    taskENTER_CRITICAL(&s_state_mux);
                    s_last_pong_us = esp_timer_get_time();
                    taskEXIT_CRITICAL(&s_state_mux);
                } else if (cmd == CMD_MANUAL_OVERRIDE && data_idx >= 2) {
                    uint8_t motor = buf[1];
                    /* Optional second byte: 1 = held, 0 = released. */
                    bool held = (data_idx >= 3) ? (buf[2] != 0) : true;
                    ESP_LOGI(TAG, "MANUAL_OVERRIDE motor=%u held=%d", motor,
                             (int)held);
                    extern atomic_bool s_m0_manual_override;
                    if (motor == 0) {
                        /* Free Play only ever clears this on mode entry, so
                         * keep it sticky; the loop listens to both edges. */
                        if (held) s_m0_manual_override = true;
                        looper_on_m0_hold(held);
                    }
                } else if (cmd == CMD_MOTOR_STATUS && data_idx >= 8) {
                    uint16_t a0 = ((uint16_t)buf[1] << 8) | buf[2];
                    uint16_t a1 = ((uint16_t)buf[3] << 8) | buf[4];
                    int8_t   oct = (int8_t)buf[5];
                    taskENTER_CRITICAL(&s_state_mux);
                    s_m0_angle_deg = (float)a0 / 100.0f;
                    s_m1_angle_deg = (float)a1 / 100.0f;
                    s_m0_notch      = buf[6];
                    s_m1_notch      = buf[7];
                    if (data_idx >= 12) {
                        int16_t v0 = (int16_t)(((uint16_t)buf[8] << 8) | buf[9]);
                        int16_t v1 = (int16_t)(((uint16_t)buf[10] << 8) | buf[11]);
                        s_m0_velocity_deg_s = (float)v0 / 100.0f;
                        s_m1_velocity_deg_s = (float)v1 / 100.0f;
                    }
                    s_angles_updated = true;
                    s_notches_updated = true;
                    if (!s_octave_valid || oct != s_current_octave) {
                        s_current_octave = oct;
                        s_octave_valid = true;
                        s_octave_updated = true;
                    }
                    s_status_generation++;
                    taskEXIT_CRITICAL(&s_state_mux);
                } else if (cmd == CMD_SHAFT_TELEMETRY && data_idx >= 10) {
                    /* mask(1) + per-motor angle_cdeg(2 BE) + rate_ddeg_s(2 BE).
                     * Absolute values: a lost frame costs one sample, never
                     * an offset.  Callbacks fire outside the critical section
                     * because the consumer may take a mutex of its own. */
                    uint8_t mask = buf[1];
                    float ang[2] = { 0.0f, 0.0f };
                    float rat[2] = { 0.0f, 0.0f };
                    taskENTER_CRITICAL(&s_state_mux);
                    for (uint8_t m = 0; m < 2; m++) {
                        if (!(mask & (1u << m))) continue;
                        const uint8_t *p = &buf[2 + m * 4];
                        uint16_t a_cd = (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
                        int16_t  v_dd = (int16_t)(((uint16_t)p[2] << 8) | p[3]);
                        s_shaft_angle_deg[m] = (float)a_cd / 100.0f;
                        s_shaft_rate_deg_s[m] = (float)v_dd / 10.0f;
                        ang[m] = s_shaft_angle_deg[m];
                        rat[m] = s_shaft_rate_deg_s[m];
                    }
                    s_shaft_generation++;
                    taskEXIT_CRITICAL(&s_state_mux);

                    motor_shaft_cb_t cb = s_shaft_cb;
                    if (cb) {
                        for (uint8_t m = 0; m < 2; m++) {
                            if (mask & (1u << m)) cb(m, ang[m], rat[m]);
                        }
                    }
                } else if (cmd == CMD_UART_TEST_ACK && data_idx >= 3) {
                    uint16_t seq = ((uint16_t)buf[1] << 8) | buf[2];
                    motor_comm_test_ack(seq);
                } else if (cmd == CMD_DIAG_MOTOR && data_idx >= 8) {
                    uint8_t motor = buf[1];
                    uint8_t field_status = buf[2];
                    bool healthy = (buf[3] != 0);
                    uint16_t angle = ((uint16_t)buf[4] << 8) | buf[5];
                    int16_t velocity = (int16_t)(((uint16_t)buf[6] << 8) | buf[7]);
                    taskENTER_CRITICAL(&s_state_mux);
                    s_diag_motor = motor;
                    s_diag_field_status = field_status;
                    s_diag_healthy = healthy;
                    s_diag_angle_deg = (float)angle / 100.0f;
                    s_diag_velocity_deg_s = (float)velocity / 100.0f;
                    s_diag_updated = true;
                    taskEXIT_CRITICAL(&s_state_mux);
                } else if (cmd == CMD_DIAG_MOTOR_DRIVE && data_idx >= 8) {
                    uint8_t motor = buf[1];
                    uint8_t ok = buf[2];
                    uint16_t r1 = ((uint16_t)buf[3] << 8) | buf[4];
                    uint16_t r2 = ((uint16_t)buf[5] << 8) | buf[6];
                    uint16_t r3 = ((uint16_t)buf[7] << 8) | buf[8];
                    taskENTER_CRITICAL(&s_state_mux);
                    s_elec_motor = motor;
                    s_elec_ok = ok;
                    s_elec_resp[0] = r1;
                    s_elec_resp[1] = r2;
                    s_elec_resp[2] = r3;
                    s_elec_updated = true;
                    taskEXIT_CRITICAL(&s_state_mux);
                }
            }
            state = RXS_SYNC;
            break;
        }
        }
    }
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

    /* TX floating (driven by UART), RX pulled UP to hold idle HIGH */
    gpio_set_pull_mode(PIN_UART_B_TX, GPIO_FLOATING);
    gpio_set_pull_mode(PIN_UART_B_RX, GPIO_PULLUP_ONLY);

    /* Launch UART receive task to listen for PONG responses */
    BaseType_t ret = xTaskCreate(motor_comm_rx_task, "motor_rx",
                                  4096, NULL, 2, NULL);
    if (ret != pdPASS) {
        ESP_LOGE(TAG, "RX task creation failed");
        uart_driver_delete(UART_B_PORT);
        return ESP_ERR_NO_MEM;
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

/* Diagnostics: every command aimed at the M1 disc.  A popup leaves the disc
 * in free-detent mode, so anything counted here is the firmware talking. */
static volatile uint32_t s_m1_cmds;
static volatile uint32_t s_m1_mode_cmds;

uint32_t motor_comm_m1_cmds(void)      { return s_m1_cmds; }
uint32_t motor_comm_m1_mode_cmds(void) { return s_m1_mode_cmds; }

esp_err_t motor_comm_set_angle(uint8_t motor_idx, uint16_t centideg)
{
    uint8_t data[3] = {
        motor_idx,
        (uint8_t)(centideg >> 8),
        (uint8_t)(centideg & 0xFF)
    };
    if (motor_idx == 1) s_m1_cmds++;
    return motor_comm_send_frame(CMD_SET_MOTOR_ANGLE, data, sizeof(data));
}

/* Fire-and-forget angle send — no TX wait, for M0 cycling */
esp_err_t motor_comm_set_angle_fast(uint8_t motor_idx, uint16_t centideg)
{
    uint8_t data[3] = {
        motor_idx,
        (uint8_t)(centideg >> 8),
        (uint8_t)(centideg & 0xFF)
    };
    return motor_comm_send_frame_fast(CMD_SET_MOTOR_ANGLE, data, sizeof(data));
}

esp_err_t motor_comm_set_velocity(uint8_t motor_idx, int16_t centideg_per_sec)
{
    uint16_t raw = (uint16_t)centideg_per_sec;
    uint8_t data[3] = {
        motor_idx,
        (uint8_t)(raw >> 8),
        (uint8_t)(raw & 0xFF),
    };
    return motor_comm_send_frame(CMD_SET_MOTOR_VELOCITY, data, sizeof(data));
}

/* Board B owns the 33 1/3 RPM platter speed and the velocity loop; this only
 * signals transport state.  Non-nominal speeds still use set_velocity(). */
esp_err_t motor_comm_set_dj_spin(uint8_t deck, bool on)
{
    uint8_t data[2] = { deck, on ? 1 : 0 };
    return motor_comm_send_frame(CMD_DJ_SPIN, data, sizeof(data));
}

esp_err_t motor_comm_set_mode(uint8_t motor_idx, motor_mode_t mode)
{
    uint8_t data[2] = { motor_idx, (uint8_t)mode };
    if (motor_idx == 1) s_m1_mode_cmds++;
    return motor_comm_send_frame(CMD_SET_MOTOR_MODE, data, sizeof(data));
}

esp_err_t motor_comm_set_detents(uint8_t motor_idx, uint16_t count)
{
    uint8_t data[3] = { motor_idx, (uint8_t)(count >> 8), (uint8_t)(count & 0xFF) };
    return motor_comm_send_frame(CMD_SET_MOTOR_DETENTS, data, sizeof(data));
}

esp_err_t motor_comm_set_limits(uint8_t motor_idx, uint16_t lo_cd, uint16_t hi_cd)
{
    uint8_t data[5] = {
        motor_idx,
        (uint8_t)(lo_cd >> 8), (uint8_t)(lo_cd & 0xFF),
        (uint8_t)(hi_cd >> 8), (uint8_t)(hi_cd & 0xFF),
    };
    return motor_comm_send_frame(CMD_SET_MOTOR_LIMITS, data, sizeof(data));
}

esp_err_t motor_comm_get_angle(uint8_t motor_idx, uint16_t *angle_deg)
{
    /* Return the cached angle from the most recent motor status
     * update (arrives every ~20ms from Board B).  No request needed. */
    if (!angle_deg) return ESP_ERR_INVALID_ARG;
    taskENTER_CRITICAL(&s_state_mux);
    if (motor_idx == 0)      *angle_deg = (uint16_t)s_m0_angle_deg;
    else if (motor_idx == 1) *angle_deg = (uint16_t)s_m1_angle_deg;
    else {
        taskEXIT_CRITICAL(&s_state_mux);
        return ESP_ERR_INVALID_ARG;
    }
    taskEXIT_CRITICAL(&s_state_mux);
    return ESP_OK;
}

esp_err_t motor_comm_get_angle_f(uint8_t motor_idx, float *angle_deg)
{
    /* Same cached angles, but with full centidegree resolution — needed
     * wherever sub-degree deltas matter (SFX 1°-per-detent scrolling). */
    if (!angle_deg) return ESP_ERR_INVALID_ARG;
    taskENTER_CRITICAL(&s_state_mux);
    if (motor_idx == 0)      *angle_deg = s_m0_angle_deg;
    else if (motor_idx == 1) *angle_deg = s_m1_angle_deg;
    else {
        taskEXIT_CRITICAL(&s_state_mux);
        return ESP_ERR_INVALID_ARG;
    }
    taskEXIT_CRITICAL(&s_state_mux);
    return ESP_OK;
}

esp_err_t motor_comm_get_velocity_f(uint8_t motor_idx, float *velocity_deg_s)
{
    if (!velocity_deg_s) return ESP_ERR_INVALID_ARG;
    taskENTER_CRITICAL(&s_state_mux);
    if (motor_idx == 0) *velocity_deg_s = s_m0_velocity_deg_s;
    else if (motor_idx == 1) *velocity_deg_s = s_m1_velocity_deg_s;
    else {
        taskEXIT_CRITICAL(&s_state_mux);
        return ESP_ERR_INVALID_ARG;
    }
    taskEXIT_CRITICAL(&s_state_mux);
    return ESP_OK;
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
    ESP_LOGW(TAG, "E-STOP: latching Board B motor fault");
    return motor_comm_send_frame(CMD_MOTOR_ESTOP, NULL, 0);
}

esp_err_t motor_comm_ping(void)
{
    /* PING is command byte 0xFF with no payload */
    return motor_comm_send_frame(CMD_PING, NULL, 0);
}

esp_err_t motor_comm_fw_version_req(void)
{
    s_fw_ver_ok = false;
    return motor_comm_send_frame(CMD_FW_VERSION, NULL, 0);
}

bool motor_comm_get_fw_version(uint8_t out[3])
{
    if (!s_fw_ver_ok) return false;
    out[0] = s_fw_ver[0];
    out[1] = s_fw_ver[1];
    out[2] = s_fw_ver[2];
    return true;
}

bool motor_comm_is_alive(void)
{
    if (!s_initialised) {
        return false;
    }
    taskENTER_CRITICAL(&s_state_mux);
    int64_t last_pong_us = s_last_pong_us;
    taskEXIT_CRITICAL(&s_state_mux);
    if (last_pong_us == 0) return false;
    int64_t now_us = esp_timer_get_time();
    return (now_us - last_pong_us) < PONG_TIMEOUT_US;
}

uint32_t motor_comm_get_status_generation(void)
{
    taskENTER_CRITICAL(&s_state_mux);
    uint32_t generation = s_status_generation;
    taskEXIT_CRITICAL(&s_state_mux);
    return generation;
}

void motor_comm_discard_updates(void)
{
    taskENTER_CRITICAL(&s_state_mux);
    s_octave_valid = false;
    s_octave_updated = false;
    s_angles_updated = false;
    s_notches_updated = false;
    taskEXIT_CRITICAL(&s_state_mux);
}

void motor_comm_clear_octave_update(void)
{
    taskENTER_CRITICAL(&s_state_mux);
    s_octave_updated = false;
    taskEXIT_CRITICAL(&s_state_mux);
}

/* ── Octave shift getters ────────────────────────── */

int8_t motor_comm_get_octave(void)
{
    taskENTER_CRITICAL(&s_state_mux);
    int8_t octave = s_current_octave;
    taskEXIT_CRITICAL(&s_state_mux);
    return octave;
}

bool motor_comm_poll_octave(int8_t *out_octave)
{
    bool updated = false;
    taskENTER_CRITICAL(&s_state_mux);
    if (s_octave_updated) {
        s_octave_updated = false;
        if (out_octave) *out_octave = s_current_octave;
        updated = true;
    }
    taskEXIT_CRITICAL(&s_state_mux);
    return updated;
}

/* ── Motor angle getters (Phase 1.2) ─────────────── */

esp_err_t motor_comm_request_angles(void)
{
    return motor_comm_send_frame(CMD_READ_BOTH_ANGLES, NULL, 0);
}

esp_err_t motor_comm_calibrate_zero(void)
{
    return motor_comm_send_frame(CMD_CALIBRATE_ZERO, NULL, 0);
}

esp_err_t motor_comm_snap_to_zero(uint8_t motor_mask)
{
    uint8_t data[1] = { motor_mask };
    return motor_comm_send_frame(CMD_SNAP_TO_ZERO, data, sizeof(data));
}

esp_err_t motor_comm_send_beat_pulse(uint8_t step, uint8_t velocity)
{
    uint8_t data[2] = { step, velocity };
    return motor_comm_send_frame_fast(CMD_BEAT_PULSE, data, sizeof(data));
}

esp_err_t motor_comm_set_looper_cascade(bool enable)
{
    ESP_LOGI(TAG, "CMD_LOOPER_CASCADE %d → Board B", enable ? 1 : 0);
    uint8_t data[1] = { enable ? 1 : 0 };
    return motor_comm_send_frame(CMD_LOOPER_CASCADE, data, sizeof(data));
}

void motor_comm_set_shaft_cb(motor_shaft_cb_t cb)
{
    s_shaft_cb = cb;
}

esp_err_t motor_comm_get_shaft(uint8_t motor_idx, float *angle_deg,
                               float *rate_deg_s)
{
    if (motor_idx > 1) return ESP_ERR_INVALID_ARG;
    taskENTER_CRITICAL(&s_state_mux);
    if (angle_deg) *angle_deg = s_shaft_angle_deg[motor_idx];
    if (rate_deg_s) *rate_deg_s = s_shaft_rate_deg_s[motor_idx];
    taskEXIT_CRITICAL(&s_state_mux);
    return ESP_OK;
}

uint32_t motor_comm_shaft_generation(void)
{
    taskENTER_CRITICAL(&s_state_mux);
    uint32_t gen = s_shaft_generation;
    taskEXIT_CRITICAL(&s_state_mux);
    return gen;
}

bool motor_comm_poll_angles(float *m0_deg, float *m1_deg)
{
    bool updated = false;
    taskENTER_CRITICAL(&s_state_mux);
    if (s_angles_updated) {
        s_angles_updated = false;
        if (m0_deg) *m0_deg = s_m0_angle_deg;
        if (m1_deg) *m1_deg = s_m1_angle_deg;
        updated = true;
    }
    taskEXIT_CRITICAL(&s_state_mux);
    return updated;
}

bool motor_comm_poll_notches(uint8_t *m0_notch, uint8_t *m1_notch)
{
    bool updated = false;
    taskENTER_CRITICAL(&s_state_mux);
    if (s_notches_updated) {
        s_notches_updated = false;
        if (m0_notch) *m0_notch = s_m0_notch;
        if (m1_notch) *m1_notch = s_m1_notch;
        updated = true;
    }
    taskEXIT_CRITICAL(&s_state_mux);
    return updated;
}

/* ═══════════════════════════════════════════════
 *  Factory diagnostic readback (Board B)
 * ═══════════════════════════════════════════════ */

esp_err_t motor_comm_diag_motor(uint8_t motor_idx)
{
    uint8_t data[1] = { motor_idx };
    return motor_comm_send_frame(CMD_DIAG_MOTOR, data, sizeof(data));
}

bool motor_comm_poll_diag_motor(uint8_t *motor_idx, uint8_t *field_status,
                                bool *healthy, float *angle_deg,
                                float *velocity_deg_s)
{
    bool updated = false;
    taskENTER_CRITICAL(&s_state_mux);
    if (s_diag_updated) {
        s_diag_updated = false;
        if (motor_idx) *motor_idx = s_diag_motor;
        if (field_status) *field_status = s_diag_field_status;
        if (healthy) *healthy = s_diag_healthy;
        if (angle_deg) *angle_deg = s_diag_angle_deg;
        if (velocity_deg_s) *velocity_deg_s = s_diag_velocity_deg_s;
        updated = true;
    }
    taskEXIT_CRITICAL(&s_state_mux);
    return updated;
}

esp_err_t motor_comm_diag_motor_drive(uint8_t motor_idx)
{
    uint8_t data[1] = { motor_idx };
    return motor_comm_send_frame(CMD_DIAG_MOTOR_DRIVE, data, sizeof(data));
}

bool motor_comm_poll_diag_motor_drive(uint8_t *motor_idx, uint8_t *ok_bits,
                                      uint16_t *resp_mrad)
{
    bool updated = false;
    taskENTER_CRITICAL(&s_state_mux);
    if (s_elec_updated) {
        s_elec_updated = false;
        if (motor_idx) *motor_idx = s_elec_motor;
        if (ok_bits) *ok_bits = s_elec_ok;
        if (resp_mrad) {
            resp_mrad[0] = s_elec_resp[0];
            resp_mrad[1] = s_elec_resp[1];
            resp_mrad[2] = s_elec_resp[2];
        }
        updated = true;
    }
    taskEXIT_CRITICAL(&s_state_mux);
    return updated;
}

/* ═══════════════════════════════════════════════
 *  UART Packet Loss Test (Board B)
 * ═══════════════════════════════════════════════ */

static uint32_t s_test_sent_b = 0;
static uint32_t s_test_recv_b = 0;

void motor_comm_test_ack(uint16_t seq)
{
    taskENTER_CRITICAL(&s_state_mux);
    s_test_recv_b++;
    taskEXIT_CRITICAL(&s_state_mux);
    (void)seq;
}

esp_err_t motor_comm_test_send_b(uint16_t seq, uint8_t payload_len)
{
    uint8_t data[32];
    data[0] = (uint8_t)(seq & 0xFF);
    data[1] = (uint8_t)((seq >> 8) & 0xFF);
    for (uint8_t i = 2; i < 2 + payload_len && i < 32; i++) data[i] = (uint8_t)i;
    esp_err_t err = motor_comm_send_frame_fast(CMD_UART_TEST, data, 2 + payload_len);
    if (err == ESP_OK) {
        taskENTER_CRITICAL(&s_state_mux);
        s_test_sent_b++;
        taskEXIT_CRITICAL(&s_state_mux);
    }
    return err;
}

void motor_comm_test_stats_b(uint32_t *sent, uint32_t *recv)
{
    taskENTER_CRITICAL(&s_state_mux);
    *sent = s_test_sent_b;
    *recv = s_test_recv_b;
    taskEXIT_CRITICAL(&s_state_mux);
}
