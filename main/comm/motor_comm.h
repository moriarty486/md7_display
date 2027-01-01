/*
 * motor_comm.h — Board A → Board B Motor Command Interface (UART)
 *
 * Replaces I²C master communication with UART1 framing:
 *   TX=GPIO3 → Board B GPIO16 (RX)
 *   RX=GPIO46 ← Board B GPIO4 (TX)
 *
 * Frame format:
 *   SYNC (0xAA) | LENGTH (1B) | CMD (1B) | DATA… | CHECKSUM (1B)
 *   LENGTH  = 1 + len(DATA)      (CMD byte counted)
 *   CHECKSUM = XOR of LENGTH, CMD, and all DATA bytes
 */

#pragma once

#include "esp_err.h"
#include "md7_protocol.h"
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Initialise the UART link to Board B.
 * Must be called once during startup.
 *
 * @return ESP_OK on success
 */
esp_err_t motor_comm_init(void);

/**
 * Send a framed command to Board B (fire‑and‑forget, no response expected).
 *
 * @param cmd    Command byte (from md7_protocol.h)
 * @param data   Payload bytes (may be NULL if len == 0)
 * @param len    Number of payload bytes
 * @return ESP_OK on success
 */
esp_err_t motor_comm_send(uint8_t cmd, const uint8_t *data, size_t len);

/* ── High‑level command wrappers ─────────────────── */

/**
 * Set motor torque (signed percentage: -100 to +100).
 *
 * @param motor_idx     0 or 1
 * @param torque_signed Torque in percent
 */
esp_err_t motor_comm_set_torque(uint8_t motor_idx, int8_t torque_signed);

/**
 * Set motor target angle in centi-degrees (0.01° resolution, 0–36000).
 * Board B interprets this as 0.00°–360.00°.
 *
 * @param motor_idx  0 or 1
 * @param centideg   angle in 0.01° units (e.g. 18000 = 180.00°)
 */
esp_err_t motor_comm_set_angle(uint8_t motor_idx, uint16_t centideg);

/**
 * Give a knob soft ends.  Board B springs the disc back onto the limit when it
 * is pushed past, so the knob physically cannot leave [lo, hi].  Board A only
 * supplies the boundaries; the spring itself runs on Board B at 1 kHz.
 *
 * @param motor_idx 0 = M0, 1 = M1
 * @param lo_cd     lower limit in centidegrees
 * @param hi_cd     upper limit in centidegrees
 * @return ESP_OK on success.  lo_cd >= hi_cd disables the limits.
 */
esp_err_t motor_comm_set_limits(uint8_t motor_idx, uint16_t lo_cd, uint16_t hi_cd);

/* Diagnostics counters (M1 only). */
uint32_t motor_comm_m1_cmds(void);
uint32_t motor_comm_m1_mode_cmds(void);

/** Fire-and-forget angle — no TX wait, for M0 cycling timing accuracy. */
esp_err_t motor_comm_set_angle_fast(uint8_t motor_idx, uint16_t centideg);

/** Set smooth signed platter velocity in centidegrees/second. */
esp_err_t motor_comm_set_velocity(uint8_t motor_idx, int16_t centideg_per_sec);

/**
 * Start/stop the Deck platter spin (33 1/3 RPM).  The nominal speed and the
 * velocity loop live on Board B; Board A only signals transport state.
 * Use motor_comm_set_velocity() only for non-nominal speeds (e.g. the
 * hold probe).
 *
 * @param deck  0 or 1
 * @param on    true = spin at 33 1/3 RPM, false = stop and release
 */
esp_err_t motor_comm_set_dj_spin(uint8_t deck, bool on);

/**
 * Set motor operating mode (DETENT, FREE_SPIN, SPRING_RETURN, END_STOP).
 */
esp_err_t motor_comm_set_mode(uint8_t motor_idx, motor_mode_t mode);

/**
 * Set number of haptic detents for a motor knob.
 * @param motor_idx  0 = M0, 1 = M1
 * @param count      detent count 1..360 (16-bit payload; Board B caps at 360)
 */
esp_err_t motor_comm_set_detents(uint8_t motor_idx, uint16_t count);

/**
 * Request a single motor's current angle.
 * Response arrives asynchronously (handled by the UART RX task, if needed).
 *
 * @param motor_idx 0 or 1
 */
esp_err_t motor_comm_get_angle(uint8_t motor_idx, uint16_t *angle_deg);

/** Float variant — full sub-degree precision (Board B sends centidegrees). */
esp_err_t motor_comm_get_angle_f(uint8_t motor_idx, float *angle_deg);

/** Latest signed encoder velocity in degrees/second. */
esp_err_t motor_comm_get_velocity_f(uint8_t motor_idx, float *velocity_deg_s);

/* ── Fast shaft telemetry (CMD_SHAFT_TELEMETRY) ──────────────────────────
 * Board B sends the absolute shaft angle and the FOC observer's rate every
 * 2 ms, in the user frame.  It exists for the Turntable, whose scratch path
 * cannot wait for the 5 ms status frame or for the 10 ms mode-poll grid.
 *
 * The callback runs in the UART RX task, not in the UI/mode task: keep it
 * short, allocation-free and never touch LVGL from it.  Pass NULL to stop. */
typedef void (*motor_shaft_cb_t)(uint8_t motor_idx, float angle_deg,
                                 float rate_deg_s);

void motor_comm_set_shaft_cb(motor_shaft_cb_t cb);

/** Latest fast-frame values (absolute angle + rate, user frame).  These are
 *  the newest samples regardless of who consumes them, so they are also the
 *  freshest angle the UI can show. */
esp_err_t motor_comm_get_shaft(uint8_t motor_idx, float *angle_deg,
                               float *rate_deg_s);

/** Increments on every fast shaft frame — lets a consumer tell "fresh" from
 *  "Board B stopped sending" without comparing timestamps across tasks. */
uint32_t motor_comm_shaft_generation(void);

/**
 * Read motor torque percentage (stub — returns 0).
 */
esp_err_t motor_comm_get_torque(uint8_t motor_idx, uint8_t *torque_pct);

/**
 * Emergency stop — sets both motors to zero torque.
 */
esp_err_t motor_comm_estop(void);

/**
 * Forward a beat pulse to Board B for motor haptic feedback.
 * @param step     Current sequencer step (0-15)
 * @param velocity Haptic strength 0-127 (100=kick, 40=off-beat)
 */
esp_err_t motor_comm_send_beat_pulse(uint8_t step, uint8_t velocity);

/**
 * Enable/disable M0→M1 cascade on Board B (looper mode).
 * @param enable  true = cascade on, false = off
 * @return ESP_OK on send success
 */
/** Enable the looper's M1→M0 cascade on Board B. */
esp_err_t motor_comm_set_looper_cascade(bool enable);

/* UART packet loss test */
esp_err_t motor_comm_test_send_b(uint16_t seq, uint8_t payload_len);
void motor_comm_test_stats_b(uint32_t *sent, uint32_t *recv);

/**
 * Send a heartbeat ping to Board B (same frame as CMD_PING).
 * Returns ESP_OK if UART link is up (stub — just checks driver state).
 */
esp_err_t motor_comm_ping(void);

/**
 * Check if Board B is alive (PONG received within last 2 seconds).
 *
 * @return true if a CMD_PONG response was received recently
 */
/** Ask Board B for its firmware version (CMD_FW_VERSION).  The reply is
 *  decoded by the RX task; poll it with motor_comm_get_fw_version(). */
esp_err_t motor_comm_fw_version_req(void);

/** Copy Board B's firmware version as {major, minor, patch}.
 *  @return false if no reply has arrived since the last request. */
bool motor_comm_get_fw_version(uint8_t out[3]);

bool motor_comm_is_alive(void);

/** Monotonic count of valid CMD_MOTOR_STATUS frames received. */
uint32_t motor_comm_get_status_generation(void);

/** Drop pending angle/notch/octave update flags before a state replay. */
void motor_comm_discard_updates(void);

/** Consume only the pending octave notification without touching the
 *  cached value (used while an exit snap temporarily holds M0). */
void motor_comm_clear_octave_update(void);

/**
 * Get the most recent octave value received from Board B's haptic knob.
 * The value is latched — call motor_comm_poll_octave() to check for
 * new updates.
 *
 * @return current octave (-2 … +2)
 */
int8_t motor_comm_get_octave(void);

/**
 * Poll for a new octave value from Board B.
 * Clears the "new data" flag on return.
 *
 * @param out_octave  [out] receives the new octave value, NULL to ignore
 * @return true if a new octave was received since last poll
 */
bool motor_comm_poll_octave(int8_t *out_octave);

/* ── Motor angle polling (Phase 1.2) ─────────────── */

/**
 * Request both motor angles from Board B (CMD_READ_BOTH_ANGLES).
 * Response arrives asynchronously — poll with motor_comm_poll_angles().
 */
esp_err_t motor_comm_request_angles(void);

/**
 * Send calibration command to Board B — resets zero-point offset
 * and moves motor 0 to the zero position.
 */
esp_err_t motor_comm_calibrate_zero(void);

/**
 * Snap motor(s) to zero without changing calibration.
 * @param motor_mask  0x01=M0, 0x02=M1, 0x03=both
 */
esp_err_t motor_comm_snap_to_zero(uint8_t motor_mask);

/**
 * Poll for new motor angle data from Board B.
 * Clears the "new data" flag on return.
 *
 * @param m0_deg  [out] Motor 0 angle in degrees (0-360), NULL to ignore
 * @param m1_deg  [out] Motor 1 angle in degrees (0-360), NULL to ignore
 * @return true if new angle data was received since last poll
 */
bool motor_comm_poll_angles(float *m0_deg, float *m1_deg);

/**
 * Poll for notch positions from Board B (authoritative detent mapping).
 * @param m0_notch  [out] Motor 0 notch index (0..detent_count-1)
 * @param m1_notch  [out] Motor 1 notch index
 * @return true if new notch data was received
 */
bool motor_comm_poll_notches(uint8_t *m0_notch, uint8_t *m1_notch);

/* ── Factory diagnostic readback (Settings → Diagnostics) ── */

/** Request Board B's encoder health + motion snapshot for one motor
 *  (CMD_DIAG_MOTOR).  Reply arrives asynchronously — poll below. */
esp_err_t motor_comm_diag_motor(uint8_t motor_idx);

/** Poll a CMD_DIAG_MOTOR reply.
 *  @param motor_idx      [out] 0/1
 *  @param field_status   [out] MT6701 4-bit status (bit3=field high, bit2=low)
 *  @param healthy        [out] false after sustained invalid SSI frames
 *  @param angle_deg      [out] 0..360°, user frame
 *  @param velocity_deg_s [out] signed velocity, degrees/second
 *  @return true if a new reply was received */
bool motor_comm_poll_diag_motor(uint8_t *motor_idx, uint8_t *field_status,
                                bool *healthy, float *angle_deg,
                                float *velocity_deg_s);

/** Request Board B's per-phase winding/drive response for one motor
 *  (CMD_DIAG_MOTOR_DRIVE).  Board B parks both FOC loops and drives each
 *  phase in turn (~1.2 s), so the reply can take a couple of seconds. */
esp_err_t motor_comm_diag_motor_drive(uint8_t motor_idx);

/** Poll a CMD_DIAG_MOTOR_DRIVE reply.
 *  @param motor_idx [out] 0/1
 *  @param ok_bits   [out] bit k = response k above the liveness floor
 *  @param resp_mrad [out] 3 × angular displacement in mrad, one per alignment
 *  @return true if a new reply was received */
bool motor_comm_poll_diag_motor_drive(uint8_t *motor_idx, uint8_t *ok_bits,
                                      uint16_t *resp_mrad);

#ifdef __cplusplus
}
#endif