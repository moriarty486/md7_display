/*
 * sound_comm.c — Board A → Board C Sound Command Interface (UART)
 *
 * Replaces the I²C master stub with real UART2 framing.
 * Frame format: see md7_uart_frame.h.
 *
 * Uses UART2 (UART0=console, UART1=Board B, so UART2 is for Board C).
 * TX=GPIO42, RX=GPIO41 — same GPIOs as former I²C bus.
 */

#include "esp_attr.h"
#include "comm/sound_comm.h"
#include "md7_protocol.h"
#include "core/synthesizer_app.h"
#include "md7_uart_frame.h"
#include "state/synth_state.h"
#include "core/pin_config_a.h"
#include "modes/mode_dj_mixer.h"
#include "modes/midi_in.h"
#include "modes/midi_clock.h"
#include "modes/host_link.h"
#include "modes/host_params.h"
#include "hw/power_in_midi.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <math.h>
#include <string.h>
#include <stdlib.h>

static const char *TAG = "SOUND_COMM";

/* Frame constants (UART_FRAME_*) come from md7_uart_frame.h. */

/* ── Track driver state ──────────────────────────── */
static bool s_initialised = false;

/* When anything but the screen mirror last wrote to Board C: the mirror waits
 * for a quiet line (screen_mirror.c). */
static volatile int64_t s_last_tx_us;
static int64_t s_last_pong_us = 0;
#define PONG_TIMEOUT_US (2 * 1000 * 1000)  /* 2 seconds */

/* Waveform envelope: buckets per chunk on the wire (Board C sends 48). */
#define WF_CHUNK 48

/* Beat & Sampler · slot info / waveform / trim state
 * (declared up here — the RX task above the API section uses them) */
static sound_comm_slot_info_t s_si;
static bool     s_si_pending = false;

static int8_t   s_wf_min[SOUND_COMM_WF_MAX_BUCKETS];
static int8_t   s_wf_max[SOUND_COMM_WF_MAX_BUCKETS];
static uint8_t  s_wf_buckets_req = 0;
static uint8_t  s_wf_expected = 0;
static uint8_t  s_wf_received = 0;
static bool     s_wf_ready = false;
static bool     s_wf_failed = false;
static int64_t  s_wf_req_us = 0;

static uint16_t s_trim_ack_slot = 0;
static bool     s_trim_ack_ok = false;
static bool     s_trim_ack_pending = false;
static uint16_t s_sp_ack_slot = 0;          /* slot pitch-save ack */
static bool     s_sp_ack_ok = false;
static bool     s_sp_ack_pending = false;

static uint16_t s_ss_slot = 0;
static bool     s_ss_ok = false;
static bool     s_ss_pending = false;

/* Slot-name list (CMD_SLOT_LIST_RESP) assembly — Board C's load_info.json
 * is the single source of truth for slot file names; Board A keeps this
 * RAM cache. */
#define SOUND_COMM_SL_MAX 102
static uint16_t s_sl_slots[SOUND_COMM_SL_MAX];
EXT_RAM_BSS_ATTR static char s_sl_names[SOUND_COMM_SL_MAX][21];
static uint8_t  s_sl_total = 0;
static uint8_t  s_sl_count = 0;
static bool     s_sl_pending = false;
static bool     s_sl_done   = false;
static bool     s_sl_timed_out = false;
static int64_t  s_sl_req_us = 0;

/* Kit bank load acks (CMD_SLOT_BANK_LOAD_RESP) — small queue: a burst of
 * loads completes back-to-back and a single stored ack would be lost. */
#define SOUND_COMM_SB_QUEUE 4
static struct {
    uint16_t slot;
    uint8_t  bank;
    bool     ok;
} s_sb_q[SOUND_COMM_SB_QUEUE];
static uint8_t s_sb_count = 0;

/* Slot patch-arm acks (CMD_SLOT_PATCH_ARM_RESP) — same small-queue
 * treatment (freeplay re-arms as the browser previews user slots). */
#define SOUND_COMM_SPA_QUEUE 4
static struct {
    uint16_t slot;
    bool     ok;
} s_spa_q[SOUND_COMM_SPA_QUEUE];
static uint8_t s_spa_count = 0;

/* Key→slot kit (CMD_KIT_GET/SET) — the SD manifest is the source of truth. */
static uint16_t s_kit_get[13];
static bool     s_kit_get_ok = false;
static bool     s_kit_get_pending = false;
static bool     s_kit_set_ok = false;
static bool     s_kit_set_pending = false;

/* USB mic recorder status (CMD_MIC_RESP). */
static uint8_t  s_mic_state = 0;
static uint8_t  s_mic_level = 0;
static uint8_t  s_mic_peak  = 0;
static uint16_t s_mic_secs  = 0;
static char     s_mic_name[MIC_NAME_MAX];
static bool     s_mic_pending = false;

/* Board C status — updated on every PONG response */
static uint8_t s_board_c_cpu_load  = 0;
static uint8_t s_board_c_underrun  = 0;
static volatile uint8_t s_board_c_usb_status = 0;
static volatile uint16_t s_board_c_usb_error = 0;
static volatile uint8_t s_board_c_dj_playing_mask = 0;
static volatile uint32_t s_board_c_dj_status_generation = 0;
static volatile uint32_t s_board_c_dj_current[2] = {0, 0};
static volatile uint32_t s_board_c_dj_total[2] = {0, 0};
/* MIDI / USB Out: last transport snapshot from Board C. */
static volatile uint8_t  s_midi_flags;      /* bit0 ble, bit1 usb, bit2 adv,
                                               bit3 conn, bit4 mounted */
static volatile uint8_t  s_midi_channel = 1;
static volatile uint16_t s_midi_notes;
static volatile uint8_t  s_midi_stage;
static volatile uint8_t  s_midi_err;
static volatile uint32_t s_midi_generation;

/* Source sample rate per deck (Hz); 0 until the first status frame. */
static volatile uint32_t s_board_c_dj_rate[2] = {0, 0};
static volatile uint8_t s_vu_level = 0;   /* real VU level from Board C, 0-100 */
/* Factory diagnostics (CMD_DIAG_CODEC / CMD_DIAG_TONE) */
static volatile bool     s_diag_codec_ready = false;
static volatile bool     s_diag_codec_ok    = false;
static volatile uint8_t  s_diag_codec_count = 0;
static uint8_t           s_diag_codec_vals[SOUND_DIAG_CODEC_REGS * 2];
static volatile bool     s_diag_tone_ready  = false;
static volatile bool     s_diag_tone_ok     = false;
static volatile uint16_t s_diag_tone_peak   = 0;
static volatile uint16_t s_diag_tone_peak_l = 0;
static volatile uint16_t s_diag_tone_peak_r = 0;
static volatile bool     s_diag_tone_usb    = false;
static volatile uint8_t  s_diag_tone_attempts = 0;
static volatile bool     s_diag_sd_ready    = false;
static volatile bool     s_diag_sd_mounted  = false;
static volatile uint8_t  s_diag_sd_ok       = 0;
static volatile uint8_t  s_diag_sd_verified = 0;
static volatile uint16_t s_diag_sd_wr_kbps  = 0;
static volatile uint16_t s_diag_sd_rd_kbps  = 0;
static volatile uint16_t s_diag_sd_size_kb  = 0;
static volatile uint16_t s_diag_sd_free_mb  = 0;
/* Waveform scope frame from Board C (128 signed samples, 50 Hz while on) */
static uint8_t s_wave_buf[128];
static volatile uint8_t  s_wave_len = 0;
static volatile uint32_t s_wave_gen = 0;
static volatile uint32_t s_rx_csum_err = 0;  /* RX checksum failures (link health) */

/* The Power In relay can keep the line busy without a break, and its USB
 * interrupts share core 0 with the UART's. The driver's default leaves 8 bytes
 * (0.2 ms) to empty the UART in time: take it at 32 bytes, 2 ms to spare, and
 * hold 44 ms for a receive task that is kept waiting. */
#define RX_BUFFER        2048
#define RX_THRESHOLD     32

static void log_usb_headset_report(const uint8_t *report, uint8_t length,
                                   uint8_t volume)
{
    char bytes[3 * 64 + 1];
    size_t offset = 0;
    for (uint8_t i = 0; i < length && i < 64; i++) {
        offset += snprintf(bytes + offset, sizeof(bytes) - offset,
                           "%02X%s", report[i], i + 1 < length ? " " : "");
    }

    const char *event = "Unknown";
    uint8_t mask = 0;
    if (length >= 2 && report[0] == 0x01) {
        mask = report[1] & 0x0F;
        switch (mask) {
        case 0x00: event = "Release"; break;
        case 0x01: event = "Play/Pause DOWN"; break;
        case 0x02: event = "Volume Up DOWN"; break;
        case 0x04: event = "Volume Down DOWN"; break;
        case 0x08: event = "Voice Command DOWN"; break;
        default: event = "Multiple buttons DOWN"; break;
        }
    }
    ESP_LOGI(TAG, "USB HID report [%u]: %s -> %s, volume=%u%%",
             length, bytes, event, volume);
    if (mask & 0x06) {
        synthesizer_app_set_usb_headset_volume(volume);
    }
}

/* Firmware version reported by Board C (CMD_FW_VERSION). */
static uint8_t s_fw_ver[3];
static volatile bool s_fw_ver_ok = false;

/* Headphone detect — updated by CMD_HP_STATUS from Board C */
bool s_hp_plugged = false;

/* SD card socket switch — updated by CMD_SD_STATUS from Board C (IO8).
 * The generation increments only when the state changes, so the poll task
 * can tell a fresh insert/removal from the one-second heartbeat. */
static volatile bool     s_sd_card_present = false;
static volatile uint32_t s_sd_status_generation = 0;

bool sound_comm_sd_card_present(void) { return s_sd_card_present; }
uint32_t sound_comm_sd_status_generation(void) { return s_sd_status_generation; }

/* ── Keypress ACK tracking (for note-on/off retransmit) ──── */
static volatile bool    s_ack_received = false;
static volatile uint8_t s_ack_note     = 0;
#define KEYPRESS_ACK_TIMEOUT_MS  50
#define KEYPRESS_MAX_RETRIES      1

/* ── Forward: test ack handler ── */
void sound_comm_test_ack(uint16_t seq);

/* ── Forward: SD response handler ── */
void sound_comm_on_sd_response(uint8_t cmd, const uint8_t *data, uint8_t len);

/* ── Internal: assemble and send a frame ─────────── */
static esp_err_t sound_comm_send_frame(uint8_t cmd, const uint8_t *data,
                                       size_t data_len)
{
    if (!s_initialised) {
        ESP_LOGE(TAG, "Not initialised — call sound_comm_init() first");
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

    /* ── Debug: print the raw bytes being sent ────────── */
    /* Build hex string of entire frame */
    char hex_buf[256];
    size_t hex_off = 0;
    for (size_t i = 0; i < pos && hex_off < sizeof(hex_buf) - 4; i++) {
        hex_off += snprintf(hex_buf + hex_off, sizeof(hex_buf) - hex_off,
                            "%02X ", frame[i]);
    }
    if (cmd != CMD_PING) {
        ESP_LOGD(TAG, "SEND cmd=0x%02X frame[%d]: %s", cmd, (int)pos, hex_buf);
    }

    /* Transmit */
    s_last_tx_us = esp_timer_get_time();
    int sent = uart_write_bytes(UART_C_PORT, (const char *)frame, pos);
    if (sent != (int)pos) {
        ESP_LOGE(TAG, "uart_write_bytes short: %d/%u", sent, (unsigned)pos);
        return ESP_FAIL;
    }

    /* Wait for TX to complete */
    /* Wait for TX — infrequent commands, 2ms is fine */
    esp_err_t err = uart_wait_tx_done(UART_C_PORT, pdMS_TO_TICKS(2));
    if (err != ESP_OK) {
        //ESP_LOGW(TAG, "uart_wait_tx_done timeout");
    }

    return ESP_OK;
}

/* ── Fast‑path send: no hex dump, no flush, no wait_tx_done ── */
/*   Only use for fire‑and‑forget high‑frequency frames where
 *   every microsecond counts (CMD_KEYPRESS_BITS).              */
static esp_err_t sound_comm_send_frame_fast(uint8_t cmd,
                                            const uint8_t *data,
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

    int sent = uart_write_bytes(UART_C_PORT, (const char *)frame, (int)pos);
    if (sent != (int)pos) {
        return ESP_FAIL;
    }
    /* 5‑byte frame @ 460800 baud ≈ 0.1 ms — no need to block */
    return ESP_OK;
}

/* ── RX task: listen for Board C responses ────────── */

static void sound_comm_rx_task(void *pvParameters)
{
    (void)pvParameters;
    ESP_LOGI(TAG, "RX task started — listening for Board C responses");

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
        int n = uart_read_bytes(UART_C_PORT, &b, 1, pdMS_TO_TICKS(100));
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

                /* Hex dump only for low-rate frames — building it costs
                 * ~133 snprintf() for every 30 Hz waveform frame otherwise. */
                if (cmd != CMD_PONG && cmd != CMD_VU_LEVEL &&
                    cmd != CMD_WAVE_DATA && cmd != CMD_RELAY_TO_A) {
                    char hex_buf[256];
                    size_t hex_off = 0;
                    for (uint8_t i = 0; i < data_idx && hex_off < sizeof(hex_buf) - 4; i++) {
                        hex_off += snprintf(hex_buf + hex_off, sizeof(hex_buf) - hex_off,
                                            "%02X ", buf[i]);
                    }
                    ESP_LOGD(TAG, "RX cmd=0x%02X  data[%d]: %s", cmd, data_idx, hex_buf);
                }

                if (cmd == CMD_ACK_KEYPRESS) {
                    /* Board C confirmed keypress — signal retransmit logic */
                    if (data_idx >= 2) {
                        s_ack_received = true;
                        s_ack_note     = buf[1];
                        ESP_LOGD(TAG, "ACK keypress note=%d", buf[1]);
                    }
                } else if (cmd == CMD_PONG) {
                    s_last_pong_us = esp_timer_get_time();
                    /* PONG: [cmd, cpu, underrun, usb_status, usb_error_le16] */
                    if (data_idx >= 3) {
                        s_board_c_cpu_load = buf[1];
                        s_board_c_underrun = buf[2];
                    }
                    if (data_idx >= 4) {
                        static uint8_t last_usb_status = 0xFF;
                        static uint16_t last_usb_error = 0xFFFF;
                        uint8_t usb_status = buf[3];
                        s_board_c_usb_status = usb_status;
                        uint16_t usb_error = data_idx >= 6
                            ? (uint16_t)buf[4] | ((uint16_t)buf[5] << 8)
                            : 0;
                        s_board_c_usb_error = usb_error;
                        if (usb_status != last_usb_status ||
                            usb_error != last_usb_error) {
                            static const char *names[] = {
                                "disabled", "waiting", "streaming",
                                "unsupported", "init-error", "open-error",
                                "start-error", "transfer-error", "write-error",
                                "loading"
                            };
                            last_usb_status = usb_status;
                            last_usb_error = usb_error;
                            ESP_LOGI(TAG,
                                     "Board C USB-Audio: %s (%u), err=0x%04X",
                                     usb_status < 10 ? names[usb_status]
                                                     : "unknown",
                                     usb_status, usb_error);
                        }
                    }
                    if (data_idx >= 7) {
                        s_board_c_dj_playing_mask = buf[6];
                        if (data_idx >= 23) {
                            for (uint8_t deck = 0; deck < 2; deck++) {
                                uint8_t offset = (uint8_t)(7 + deck * 8);
                                s_board_c_dj_current[deck] =
                                    (uint32_t)buf[offset] |
                                    ((uint32_t)buf[offset + 1] << 8) |
                                    ((uint32_t)buf[offset + 2] << 16) |
                                    ((uint32_t)buf[offset + 3] << 24);
                                s_board_c_dj_total[deck] =
                                    (uint32_t)buf[offset + 4] |
                                    ((uint32_t)buf[offset + 5] << 8) |
                                    ((uint32_t)buf[offset + 6] << 16) |
                                    ((uint32_t)buf[offset + 7] << 24);
                            }
                        }
                        s_board_c_dj_status_generation++;
                    }
                    if (data_idx >= 29) {
                        static uint8_t last_mic_streaming = 0xFF;
                        static uint8_t last_hid_status = 0xFF;
                        static uint8_t last_report_count = 0xFF;
                        uint8_t mic_streaming = buf[23];
                        uint8_t mic_level = buf[24];
                        uint8_t hid_status = buf[25];
                        uint8_t report_count = buf[26];
                        uint8_t button_mask = buf[27];
                        uint8_t usb_volume = buf[28];
                        if (mic_streaming != last_mic_streaming ||
                            hid_status != last_hid_status ||
                            report_count != last_report_count) {
                            ESP_LOGI(TAG,
                                     "USB headset: mic=%u level=%u HID=0x%02X reports=%u mask=0x%02X volume=%u%%",
                                     mic_streaming, mic_level, hid_status,
                                     report_count, button_mask, usb_volume);
                            last_mic_streaming = mic_streaming;
                            last_hid_status = hid_status;
                            last_report_count = report_count;
                        }
                    }
                    if (data_idx >= 32) {
                        /* Mic-path diagnostics appended by newer Board C
                         * builds: stage + esp_err_t.  Logged here because
                         * C's own console is offline in USB host mode. */
                        static uint8_t last_mic_stage = 0xFF;
                        static uint16_t last_mic_error = 0xFFFF;
                        uint8_t mic_stage = buf[29];
                        uint16_t mic_error = (uint16_t)buf[30] |
                                             ((uint16_t)buf[31] << 8);
                        if (mic_stage != last_mic_stage ||
                            mic_error != last_mic_error) {
                            static const char *mic_names[] = {
                                "disabled", "waiting", "streaming",
                                "unsupported", "init-error", "open-error",
                                "start-error", "transfer-error", "write-error"
                            };
                            last_mic_stage = mic_stage;
                            last_mic_error = mic_error;
                            ESP_LOGI(TAG,
                                     "Board C MIC: %s (%u), err=0x%04X",
                                     mic_stage < 9 ? mic_names[mic_stage]
                                                   : "unknown",
                                     mic_stage, mic_error);
                        }
                    }
                    if (data_idx >= 35) {
                        /* Previous mic-diag value (one record of history):
                         * catches records that live < one heartbeat. */
                        static uint8_t last_prev_stage = 0xFE;
                        static uint16_t last_prev_error = 0xFFFE;
                        uint8_t prev_stage = buf[32];
                        uint16_t prev_error = (uint16_t)buf[33] |
                                              ((uint16_t)buf[34] << 8);
                        if (prev_stage != last_prev_stage ||
                            prev_error != last_prev_error) {
                            static const char *pnames[] = {
                                "disabled", "waiting", "streaming",
                                "unsupported", "init-error", "open-error",
                                "start-error", "transfer-error", "write-error"
                            };
                            last_prev_stage = prev_stage;
                            last_prev_error = prev_error;
                            ESP_LOGI(TAG,
                                     "Board C MIC [prev]: %s (%u), err=0x%04X",
                                     prev_stage < 9 ? pnames[prev_stage]
                                                    : "unknown",
                                     prev_stage, prev_error);
                        }
                    }
                } else if (cmd == CMD_REQ_STATUS && data_idx >= 3) {
                    /* Explicit status response: [CMD_REQ_STATUS, cpu_load, underrun] */
                    s_board_c_cpu_load = buf[1];
                    s_board_c_underrun = buf[2];
                }
                else if (cmd == CMD_SD_LIST_RESP || cmd == CMD_SD_LOAD_RESP
                         || cmd == CMD_SD_LIST_PRESETS_RESP) {
                    sound_comm_on_sd_response(cmd, buf, (uint8_t)data_idx);
                }
                else if (cmd == CMD_SLOT_INFO_RESP && data_idx >= 25) {
                    /* 24-byte payload: slot(2)+ok(1)+rate(4)+ch(1)+
                     * frames(4)+dur_ms(4)+trim_start(4)+trim_end(4) LE */
                    s_si.slot = (uint16_t)(buf[1] | (buf[2] << 8));
                    s_si.ok = (buf[3] != 0);
                    s_si.rate_hz = (uint32_t)buf[4] | ((uint32_t)buf[5] << 8) |
                                   ((uint32_t)buf[6] << 16) | ((uint32_t)buf[7] << 24);
                    s_si.channels = buf[8];
                    s_si.frames = (uint32_t)buf[9] | ((uint32_t)buf[10] << 8) |
                                  ((uint32_t)buf[11] << 16) | ((uint32_t)buf[12] << 24);
                    s_si.duration_ms = (uint32_t)buf[13] | ((uint32_t)buf[14] << 8) |
                                       ((uint32_t)buf[15] << 16) | ((uint32_t)buf[16] << 24);
                    s_si.trim_start = (uint32_t)buf[17] | ((uint32_t)buf[18] << 8) |
                                      ((uint32_t)buf[19] << 16) | ((uint32_t)buf[20] << 24);
                    s_si.trim_end = (uint32_t)buf[21] | ((uint32_t)buf[22] << 8) |
                                    ((uint32_t)buf[23] << 16) | ((uint32_t)buf[24] << 24);
                    /* Pitch tune: appended by newer Board C builds (26B). */
                    s_si.pitch_semi  = (data_idx >= 27) ? (int8_t)buf[25] : 0;
                    s_si.pitch_cents = (data_idx >= 27) ? (int8_t)buf[26] : 0;
                    s_si_pending = true;
                }
                else if (cmd == CMD_WAVEFORM_RESP && data_idx >= 4) {
                    /* seq(1)+total(1)+n(1)+n×(min,max int8); total=0 = fail */
                    uint8_t seq = buf[1], total = buf[2], n = buf[3];
                    if (total == 0) {
                        s_wf_failed = true;
                        s_wf_expected = 0;
                    } else if ((int)(4 + 2 * n) <= data_idx) {
                        if (seq == 0) {
                            s_wf_expected = total;
                            s_wf_received = 0;
                        }
                        uint16_t base = (uint16_t)seq * WF_CHUNK;
                        for (uint8_t i = 0; i < n; i++) {
                            uint16_t idx = (uint16_t)(base + i);
                            if (idx >= SOUND_COMM_WF_MAX_BUCKETS) break;
                            s_wf_min[idx] = (int8_t)buf[4 + 2 * i];
                            s_wf_max[idx] = (int8_t)buf[5 + 2 * i];
                        }
                        s_wf_received++;
                        if (s_wf_expected != 0 && s_wf_received >= s_wf_expected) {
                            s_wf_ready = true;
                        }
                    }
                }
                else if (cmd == CMD_FW_VERSION && data_idx >= 4) {
                    s_fw_ver[0] = buf[1];
                    s_fw_ver[1] = buf[2];
                    s_fw_ver[2] = buf[3];
                    s_fw_ver_ok = true;
                }
                else if (cmd == CMD_TRIM_SET_RESP && data_idx >= 4) {
                    s_trim_ack_slot = (uint16_t)(buf[1] | (buf[2] << 8));
                    s_trim_ack_ok = (buf[3] != 0);
                    s_trim_ack_pending = true;
                }
                else if (cmd == CMD_SLOT_PITCH_SET_RESP && data_idx >= 4) {
                    s_sp_ack_slot = (uint16_t)(buf[1] | (buf[2] << 8));
                    s_sp_ack_ok = (buf[3] != 0);
                    s_sp_ack_pending = true;
                }
                else if (cmd == CMD_SLOT_SET_RESP && data_idx >= 4) {
                    s_ss_slot = (uint16_t)(buf[1] | (buf[2] << 8));
                    s_ss_ok = (buf[3] != 0);
                    s_ss_pending = true;
                }
                else if (cmd == CMD_SLOT_LIST_RESP && data_idx >= 6) {
                    /* total(1)+idx(1)+slot(2)+name_len(1)+name(N) — one
                     * frame per populated slot; total=0 = empty list. */
                    uint8_t total = buf[1], idx = buf[2];
                    uint16_t slot = (uint16_t)(buf[3] | (buf[4] << 8));
                    uint8_t nlen = buf[5];
                    if ((int)(6 + nlen) <= data_idx) {
                        if (idx < SOUND_COMM_SL_MAX) {
                            size_t cp = (nlen < 20) ? nlen : 20;
                            memcpy(s_sl_names[idx], &buf[6], cp);
                            s_sl_names[idx][cp] = '\0';
                            s_sl_slots[idx] = slot;
                            uint8_t got = (uint8_t)(idx + 1);
                            if (got > s_sl_count) s_sl_count = got;
                        }
                        s_sl_total = total;
                        if (total == 0 || s_sl_count >= s_sl_total) {
                            s_sl_done = true;
                        }
                    }
                }
                else if (cmd == CMD_SLOT_BANK_LOAD_RESP && data_idx >= 5) {
                    if (s_sb_count < SOUND_COMM_SB_QUEUE) {
                        s_sb_q[s_sb_count].slot =
                            (uint16_t)(buf[1] | (buf[2] << 8));
                        s_sb_q[s_sb_count].bank = buf[3];
                        s_sb_q[s_sb_count].ok = (buf[4] != 0);
                        s_sb_count++;
                    }
                }
                else if (cmd == CMD_SLOT_PATCH_ARM_RESP && data_idx >= 4) {
                    if (s_spa_count < SOUND_COMM_SPA_QUEUE) {
                        s_spa_q[s_spa_count].slot =
                            (uint16_t)(buf[1] | (buf[2] << 8));
                        s_spa_q[s_spa_count].ok = (buf[3] != 0);
                        s_spa_count++;
                    }
                }
                else if (cmd == CMD_KIT_GET_RESP && data_idx >= 28) {
                    /* ok(1) + 13×slot(2) — the whole key→slot kit */
                    s_kit_get_ok = (buf[1] != 0);
                    for (int i = 0; i < 13; i++) {
                        s_kit_get[i] = (uint16_t)(buf[2 + i * 2] |
                                                  (buf[3 + i * 2] << 8));
                    }
                    s_kit_get_pending = true;
                }
                else if (cmd == CMD_KIT_SET_RESP && data_idx >= 2) {
                    s_kit_set_ok = (buf[1] != 0);
                    s_kit_set_pending = true;
                }
                else if (cmd == CMD_MIC_RESP && data_idx >= 7) {
                    /* state(1)+level(1)+peak(1)+secs(2)+name_len(1)+name(N) */
                    uint8_t nlen = buf[6];
                    if ((int)(7 + nlen) <= data_idx) {
                        s_mic_state = buf[1];
                        s_mic_level = buf[2];
                        s_mic_peak  = buf[3];
                        s_mic_secs  = (uint16_t)(buf[4] | (buf[5] << 8));
                        size_t cp = (nlen < MIC_NAME_MAX - 1)
                                        ? nlen : MIC_NAME_MAX - 1;
                        memcpy(s_mic_name, &buf[7], cp);
                        s_mic_name[cp] = '\0';
                        s_mic_pending = true;
                        ESP_LOGI(TAG, "MIC resp: state=%u level=%u peak=%u secs=%u name=%s",
                                 (unsigned)s_mic_state, (unsigned)s_mic_level,
                                 (unsigned)s_mic_peak, (unsigned)s_mic_secs,
                                 s_mic_name);
                    }
                }
                else if (cmd == CMD_BEAT_PULSE && data_idx >= 3) {
                    extern void looper_on_beat_pulse(uint8_t step, uint8_t total_steps);
                    extern void seq_on_beat_pulse(uint8_t step, uint8_t total_steps);
                    looper_on_beat_pulse(buf[1], buf[2]);
                    seq_on_beat_pulse(buf[1], buf[2]);
                }
                else if (cmd == CMD_VU_LEVEL && data_idx >= 2) {
                    /* Real VU: Board C's output peak, 0-100 (Free Play page) */
                    s_vu_level = buf[1];
                }
                else if (cmd == CMD_WAVE_DATA && data_idx >= 2) {
                    /* Waveform frame: signed samples in buf[1..] */
                    uint8_t n = (uint8_t)(data_idx - 1);
                    if (n > sizeof(s_wave_buf)) n = sizeof(s_wave_buf);
                    for (uint8_t i = 0; i < n; i++) s_wave_buf[i] = buf[1 + i];
                    s_wave_len = n;
                    s_wave_gen++;
                }
                else if (cmd == CMD_HP_STATUS && data_idx >= 2) {
                    s_hp_plugged = (buf[1] != 0);
                    ESP_LOGD(TAG, "HP %s", s_hp_plugged ? "plugged" : "unplugged");
                }
                else if (cmd == CMD_SD_STATUS && data_idx >= 2) {
                    bool present = (buf[1] != 0);
                    if (present != s_sd_card_present) {
                        s_sd_card_present = present;
                        s_sd_status_generation++;
                        ESP_LOGI(TAG, "SD card %s",
                                 present ? "inserted" : "removed");
                    }
                }
                else if (cmd == CMD_USB_HEADSET_REPORT && data_idx >= 4) {
                    uint8_t report_len = buf[1];
                    if (report_len <= 64 && data_idx >= report_len + 3) {
                        log_usb_headset_report(&buf[2], report_len,
                                               buf[report_len + 2]);
                    } else {
                        ESP_LOGW(TAG, "Malformed USB HID report frame");
                    }
                }
                else if (cmd == CMD_DJ_STATUS && data_idx >= 18) {
                    s_board_c_dj_playing_mask = buf[1];
                    for (uint8_t deck = 0; deck < 2; deck++) {
                        uint8_t offset = (uint8_t)(2 + deck * 8);
                        s_board_c_dj_current[deck] =
                            (uint32_t)buf[offset] |
                            ((uint32_t)buf[offset + 1] << 8) |
                            ((uint32_t)buf[offset + 2] << 16) |
                            ((uint32_t)buf[offset + 3] << 24);
                        s_board_c_dj_total[deck] =
                            (uint32_t)buf[offset + 4] |
                            ((uint32_t)buf[offset + 5] << 8) |
                            ((uint32_t)buf[offset + 6] << 16) |
                            ((uint32_t)buf[offset + 7] << 24);
                        if (data_idx >= 26) {
                            uint8_t roff = (uint8_t)(18 + deck * 4);
                            s_board_c_dj_rate[deck] =
                                (uint32_t)buf[roff] |
                                ((uint32_t)buf[roff + 1] << 8) |
                                ((uint32_t)buf[roff + 2] << 16) |
                                ((uint32_t)buf[roff + 3] << 24);
                        }
                    }
                    s_board_c_dj_status_generation++;
                }
                else if (cmd == CMD_MIDI_STATUS && data_idx >= 9) {
                    s_midi_flags = (uint8_t)((buf[1] ? 0x01 : 0) |
                                             (buf[2] ? 0x02 : 0) |
                                             (buf[3] ? 0x04 : 0) |
                                             (buf[4] ? 0x08 : 0) |
                                             (buf[5] ? 0x10 : 0));
                    s_midi_channel = buf[6] ? buf[6] : 1;
                    s_midi_notes = (uint16_t)(buf[7] | ((uint16_t)buf[8] << 8));
                    if (data_idx >= 11) {
                        s_midi_stage = buf[9];
                        s_midi_err = buf[10];
                    }
                    s_midi_generation++;
                }
                else if (cmd == CMD_MIDI_IN && data_idx >= 3) {
                    /* [cmd, source, 1..3 MIDI bytes] */
                    if (data_idx == 3 && midi_clock_in_transport(buf[2])) {
                        /* Start, Continue, Stop: here, in order with the
                         * beat pulses that follow them. */
                    } else {
                        midi_in_push(&buf[2], (size_t)(data_idx - 2));
                    }
                }
                else if (cmd == CMD_MIDI_CLOCK_STATE && data_idx >= 4) {
                    midi_clock_on_state(buf[1], (uint16_t)(buf[2] | ((uint16_t)buf[3] << 8)));
                }
                else if (cmd == CMD_HOST_REQ && data_idx >= 2) {
                    host_link_request(&buf[1], (size_t)(data_idx - 1));
                }
                else if (cmd == CMD_RELAY_TO_A && data_idx >= 3) {
                    power_in_midi_from_sound(&buf[1], (size_t)(data_idx - 1));
                }
                else if (cmd == CMD_HOST_SYNC && data_idx >= 2) {
                    host_link_sync_rx(buf[1]);
                }
                else if (cmd == CMD_UART_TEST_ACK && data_idx >= 3) {
                    uint16_t seq = ((uint16_t)buf[1] << 8) | buf[2];
                    sound_comm_test_ack(seq);
                }
                else if (cmd == CMD_DIAG_CODEC && data_idx >= 2) {
                    uint8_t count = (uint8_t)((data_idx - 2) / 2);
                    if (count > SOUND_DIAG_CODEC_REGS) count = SOUND_DIAG_CODEC_REGS;
                    s_diag_codec_ok = (buf[1] != 0);
                    for (uint8_t i = 0; i < count; i++) {
                        s_diag_codec_vals[i * 2]     = buf[2 + i * 2];
                        s_diag_codec_vals[i * 2 + 1] = buf[3 + i * 2];
                    }
                    s_diag_codec_count = count;
                    s_diag_codec_ready = true;
                }
                else if (cmd == CMD_DIAG_TONE && data_idx >= 5) {
                    s_diag_tone_ok   = (buf[1] != 0);
                    s_diag_tone_peak = (uint16_t)(((uint16_t)buf[2] << 8) | buf[3]);
                    s_diag_tone_usb  = (buf[4] != 0);
                    s_diag_tone_attempts = (data_idx >= 6) ? buf[5] : 1;
                    if (data_idx >= 10) {   /* per-channel peaks */
                        s_diag_tone_peak_l = (uint16_t)(((uint16_t)buf[6] << 8) | buf[7]);
                        s_diag_tone_peak_r = (uint16_t)(((uint16_t)buf[8] << 8) | buf[9]);
                    } else {
                        s_diag_tone_peak_l = s_diag_tone_peak;
                        s_diag_tone_peak_r = s_diag_tone_peak;
                    }
                    s_diag_tone_ready = true;
                }
                else if (cmd == CMD_DIAG_SD && data_idx >= 11) {
                    s_diag_sd_mounted  = (buf[1] != 0);
                    s_diag_sd_ok       = buf[2];
                    s_diag_sd_wr_kbps  = (uint16_t)(((uint16_t)buf[3] << 8) | buf[4]);
                    s_diag_sd_rd_kbps  = (uint16_t)(((uint16_t)buf[5] << 8) | buf[6]);
                    s_diag_sd_size_kb  = (uint16_t)(((uint16_t)buf[7] << 8) | buf[8]);
                    s_diag_sd_verified = buf[9];
                    s_diag_sd_free_mb  = (uint16_t)(((uint16_t)buf[10] << 8) | buf[11]);
                    s_diag_sd_ready    = true;
                }
            } else {
                s_rx_csum_err++;
                ESP_LOGW(TAG, "RX checksum mismatch: calc=0x%02X got=0x%02X", calc, b);
            }
            state = RXS_SYNC;
            break;
        }
        }
    }
}

/* ── Public API ──────────────────────────────────── */

esp_err_t sound_comm_init(void)
{
    if (s_initialised) {
        ESP_LOGW(TAG, "Already initialised");
        return ESP_OK;
    }

    uart_config_t uart_config = {
        .baud_rate           = UART_C_BAUD_DEFAULT,
        .data_bits           = UART_DATA_8_BITS,
        .parity              = UART_PARITY_DISABLE,
        .stop_bits           = UART_STOP_BITS_1,
        .flow_ctrl           = UART_HW_FLOWCTRL_DISABLE,
        .rx_flow_ctrl_thresh = 0,
        .source_clk          = UART_SCLK_DEFAULT,
    };

    esp_err_t err = uart_param_config(UART_C_PORT, &uart_config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "uart_param_config: %s", esp_err_to_name(err));
        return err;
    }

    err = uart_set_pin(UART_C_PORT, PIN_UART_C_TX, PIN_UART_C_RX,
                       UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "uart_set_pin: %s", esp_err_to_name(err));
        return err;
    }

    err = uart_driver_install(UART_C_PORT, RX_BUFFER, 512,
                               0, NULL, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "uart_driver_install: %s", esp_err_to_name(err));
        return err;
    }
    uart_set_rx_full_threshold(UART_C_PORT, RX_THRESHOLD);

    /* TX floating (driven by UART), RX pulled UP to hold idle HIGH */
    gpio_set_pull_mode(PIN_UART_C_TX, GPIO_FLOATING);
    gpio_set_pull_mode(PIN_UART_C_RX, GPIO_PULLUP_ONLY);

    midi_in_init();
    host_params_init();

    /* Launch UART receive task — HIGH priority to avoid UART FIFO overflow
     * when LVGL/looper UI refresh hogs the CPU */
    BaseType_t ret = xTaskCreate(sound_comm_rx_task, "sound_rx",
                                   8192, NULL, 6, NULL);
    if (ret != pdPASS) {
        ESP_LOGW(TAG, "RX task not created (non-fatal)");
    }

    s_initialised = true;
    ESP_LOGI(TAG, "Sound comm UART ready: TX=IO%d RX=IO%d baud=%d",
             PIN_UART_C_TX, PIN_UART_C_RX, UART_C_BAUD_DEFAULT);
    return ESP_OK;
}

esp_err_t sound_comm_send(uint8_t cmd, const uint8_t *data, size_t len)
{
    return sound_comm_send_frame(cmd, data, len);
}

esp_err_t sound_comm_send_fast(uint8_t cmd, const uint8_t *data, size_t len)
{
    return sound_comm_send_frame_fast(cmd, data, len);
}

/* ── Screen mirror: lowest priority on the line ──────────────────────── */

esp_err_t sound_comm_send_mirror(const uint8_t *data, size_t len)
{
    if (!s_initialised) return ESP_ERR_INVALID_STATE;
    if (len > UART_FRAME_MAX_DATA) return ESP_ERR_INVALID_ARG;
    uint8_t frame[UART_FRAME_MAX_TOTAL];
    size_t n = uart_frame_assemble(frame, CMD_HOST_RSP_PART, data, len);
    /* Through the driver's buffer like every other frame, so frames never
     * interleave; it has room, since the caller found the line idle. */
    int sent = uart_write_bytes(UART_C_PORT, (const char *)frame, n);
    return sent == (int)n ? ESP_OK : ESP_FAIL;
}

bool sound_comm_line_idle(int64_t quiet_us)
{
    if (!s_initialised) return false;
    if (esp_timer_get_time() - s_last_tx_us < quiet_us) return false;
    /* Nothing queued or on the wire, and no one writing just now. */
    return uart_wait_tx_done(UART_C_PORT, 0) == ESP_OK;
}

/* ── High‑level command wrappers ─────────────────── */

/* ── Fire‑and‑forget keypress bitmask (maximises response time) ── */
esp_err_t sound_comm_send_keypress_bits(uint16_t mask)
{
    uint8_t data[2] = { (uint8_t)(mask & 0xFF), (uint8_t)((mask >> 8) & 0xFF) };
    return sound_comm_send_frame_fast(CMD_KEYPRESS_BITS, data, sizeof(data));
}

/* ── Fire-and-forget note send (no ACK) ──────────── */
esp_err_t sound_comm_send_note(uint8_t cmd,
                                uint8_t note,
                                uint8_t velocity)
{
    uint8_t data[2] = { note, velocity };
    esp_err_t err = sound_comm_send_frame_fast(cmd, data, sizeof(data));
    uart_wait_tx_done(UART_C_PORT, pdMS_TO_TICKS(2));  /* ensure frame is out */
    return err;
}

/* ── Send a note event with ACK‑timeout retransmit ──────── */
static esp_err_t sound_comm_send_note_with_retry(uint8_t cmd,
                                                  uint8_t note,
                                                  uint8_t velocity)
{
    uint8_t data[2] = { note, velocity };
    esp_err_t last_err = ESP_FAIL;

    for (int attempt = 0; attempt < KEYPRESS_MAX_RETRIES; attempt++) {
        /* Clear the ACK flag before sending */
        s_ack_received = false;
        s_ack_note     = 0xFF;

        if (attempt > 0) {
            ESP_LOGW(TAG, "Retransmit attempt %d/%d for cmd=0x%02X note=%d",
                     attempt + 1, KEYPRESS_MAX_RETRIES, cmd, note);
        } else {
            ESP_LOGD(TAG, "NOTE_%s  note=%d  velocity=%d",
                     (cmd == CMD_NOTE_ON) ? "ON" : "OFF", note, velocity);
        }

        last_err = sound_comm_send_frame(cmd, data, sizeof(data));
        if (last_err != ESP_OK) {
            ESP_LOGE(TAG, "Frame send failed on attempt %d", attempt + 1);
            continue;
        }

        /* Poll for ACK with timeout */
        int64_t start_us = esp_timer_get_time();
        int64_t deadline_us = start_us + (KEYPRESS_ACK_TIMEOUT_MS * 1000);

        while (esp_timer_get_time() < deadline_us) {
            if (s_ack_received && s_ack_note == note) {
                return ESP_OK;  /* ACK matched — success */
            }
            vTaskDelay(pdMS_TO_TICKS(2));
        }

        ESP_LOGW(TAG, "No ACK for note=%d within %d ms (attempt %d)",
                 note, KEYPRESS_ACK_TIMEOUT_MS, attempt + 1);
    }

    ESP_LOGE(TAG, "NOTE_%s note=%d FAILED after %d retries",
             (cmd == CMD_NOTE_ON) ? "ON" : "OFF", note,
             KEYPRESS_MAX_RETRIES);
    return ESP_ERR_TIMEOUT;
}

esp_err_t sound_comm_note_on(uint8_t note, uint8_t velocity)
{
    return sound_comm_send_note_with_retry(CMD_NOTE_ON, note, velocity);
}

esp_err_t sound_comm_note_off(uint8_t note, uint8_t velocity)
{
    return sound_comm_send_note_with_retry(CMD_NOTE_OFF, note, velocity);
}

esp_err_t sound_comm_set_param(uint8_t param_id, uint8_t value)
{
    uint8_t data[2] = { param_id, value };
    return sound_comm_send_frame(CMD_SET_PARAM, data, sizeof(data));
}

esp_err_t sound_comm_get_status(uint8_t *cpu_load_pct, uint8_t *underrun)
{
    /* Return latest values from periodic PONG responses.
     * Also send an explicit REQ_STATUS to force a refresh. */
    esp_err_t err = sound_comm_send_frame(CMD_REQ_STATUS, NULL, 0);
    if (cpu_load_pct) *cpu_load_pct = s_board_c_cpu_load;
    if (underrun) *underrun = s_board_c_underrun;
    return err;
}

/* Patches that need the output to themselves.  Selecting one stops a
 * Turntable deck that is still streaming in the background.
 *
 * #256 (dpwe piano) is 25 oscillators per voice.  Measured render cost on
 * Board C: ~40 us per oscillator per 5.33 ms block, so its four voices
 * (100 oscs) are 3.4 ms with a five-note chord held — 64 % of real time.
 * A streaming deck adds SD reads inside the same block, and the pair does
 * not fit: the DAC starves and the audio stutters.  It is not a patch the
 * engine can make cheaper without changing its partials, so the deck is
 * stopped instead of letting the mix break up. */
static const uint16_t s_fx_needs_output_to_itself[] = { 256 };

static bool fx_needs_output_to_itself(uint16_t fx_id)
{
    for (size_t i = 0; i < sizeof(s_fx_needs_output_to_itself) /
                           sizeof(*s_fx_needs_output_to_itself); i++) {
        if (s_fx_needs_output_to_itself[i] == fx_id) return true;
    }
    return false;
}

esp_err_t sound_comm_set_sound_fx(uint16_t fx_id)
{
    /* Single choke point for every patch change (SFX browser, live preview
     * while scrolling, Free Play apply, sequencer FX), so the guard cannot be
     * bypassed by a caller. */
    if (fx_needs_output_to_itself(fx_id) && dj_mode_bg_playing()) {
        ESP_LOGI(TAG, "FX %u needs the output to itself — stopping the "
                 "background deck", (unsigned)fx_id);
        dj_mode_stop_background();
    }
    uint8_t data[2] = { (uint8_t)(fx_id & 0xFF), (uint8_t)((fx_id >> 8) & 0xFF) };
    ESP_LOGI(TAG, "SET_SOUND_FX  id=%d", fx_id);
    return sound_comm_send_frame(CMD_SET_SOUND_FX, data, sizeof(data));
}

esp_err_t sound_comm_set_sampler_mode(bool on, uint8_t bank, bool keytrack)
{
    uint8_t data[3] = { on ? 1 : 0, bank, keytrack ? 1 : 0 };
    ESP_LOGI(TAG, "SAMPLER_MODE  on=%d bank=%u keytrack=%d", data[0], bank,
             keytrack ? 1 : 0);
    return sound_comm_send_frame(CMD_SAMPLER_MODE, data, sizeof(data));
}

esp_err_t sound_comm_set_sampler_kit(const uint16_t *slots, const uint8_t *banks)
{
    if (!slots || !banks) return ESP_ERR_INVALID_ARG;
    uint8_t data[39];
    for (int i = 0; i < 13; i++) {
        data[i * 3]     = (uint8_t)(slots[i] & 0xFF);
        data[i * 3 + 1] = (uint8_t)(slots[i] >> 8);
        data[i * 3 + 2] = banks[i];
    }
    return sound_comm_send_frame(CMD_SAMPLER_KIT, data, sizeof(data));
}

esp_err_t sound_comm_set_mute(bool mute)
{
    uint8_t data[1] = { mute ? 1 : 0 };
    return sound_comm_send_frame(CMD_SET_MUTE, data, sizeof(data));
}

esp_err_t sound_comm_set_sustain(bool on)
{
    uint8_t data[1] = { on ? 1 : 0 };
    return sound_comm_send_frame(CMD_SET_SUSTAIN, data, sizeof(data));
}

esp_err_t sound_comm_ping(void)
{
    /* PING is CMD_PING (0xFF) with no payload */
    return sound_comm_send_frame(CMD_PING, NULL, 0);
}

uint8_t sound_comm_get_vu_level(void)
{
    return s_vu_level;
}

esp_err_t sound_comm_set_vu_stream(bool on)
{
    uint8_t en = on ? 1 : 0;
    return sound_comm_send_frame(CMD_VU_STREAM, &en, 1);
}

esp_err_t sound_comm_set_wave_stream(bool on)
{
    uint8_t en = on ? 1 : 0;
    return sound_comm_send_frame(CMD_WAVE_STREAM, &en, 1);
}

uint8_t sound_comm_get_waveform(int8_t *dst, uint8_t max_len)
{
    uint32_t g1 = s_wave_gen;
    uint8_t n = s_wave_len;
    if (n > max_len) n = max_len;
    for (uint8_t i = 0; i < n; i++) dst[i] = (int8_t)s_wave_buf[i];
    return (s_wave_gen == g1) ? n : 0;   /* torn frame — retry next tick */
}

uint32_t sound_comm_get_wave_gen(void)    { return s_wave_gen; }
uint32_t sound_comm_get_csum_errors(void) { return s_rx_csum_err; }

bool sound_comm_is_alive(void)
{
    if (!s_initialised || s_last_pong_us == 0) {
        return false;
    }
    int64_t now_us = esp_timer_get_time();
    return (now_us - s_last_pong_us) < PONG_TIMEOUT_US;
}

void sound_comm_get_cached_status(uint8_t *cpu_load_pct, uint8_t *underrun)
{
    if (cpu_load_pct) *cpu_load_pct = s_board_c_cpu_load;
    if (underrun) *underrun = s_board_c_underrun;
}

void sound_comm_get_dj_status(uint8_t *playing_mask, uint32_t *generation)
{
    if (playing_mask) *playing_mask = s_board_c_dj_playing_mask;
    if (generation) *generation = s_board_c_dj_status_generation;
}

void sound_comm_get_dj_progress(uint32_t current_frame[2],
                                uint32_t total_frames[2],
                                uint32_t *generation)
{
    for (uint8_t deck = 0; deck < 2; deck++) {
        if (current_frame) current_frame[deck] = s_board_c_dj_current[deck];
        if (total_frames) total_frames[deck] = s_board_c_dj_total[deck];
    }
    if (generation) *generation = s_board_c_dj_status_generation;
}

uint32_t sound_comm_get_dj_sample_rate(uint8_t deck)
{
    return (deck < 2) ? s_board_c_dj_rate[deck] : 0;
}

esp_err_t sound_comm_midi_cfg(uint8_t flags, uint8_t channel)
{
    uint8_t data[2] = { flags, channel };
    return sound_comm_send_frame(CMD_MIDI_CFG, data, sizeof(data));
}

esp_err_t sound_comm_midi_cc(uint8_t cc, uint8_t value)
{
    uint8_t data[2] = { cc, value };
    return sound_comm_send_frame_fast(CMD_MIDI_CC, data, sizeof(data));
}

esp_err_t sound_comm_midi_program(uint8_t program)
{
    return sound_comm_send_frame_fast(CMD_MIDI_PC, &program, 1);
}

esp_err_t sound_comm_midi_bend(uint16_t value)
{
    uint8_t data[2] = { (uint8_t)(value & 0x7F), (uint8_t)((value >> 7) & 0x7F) };
    return sound_comm_send_frame_fast(CMD_MIDI_BEND, data, sizeof(data));
}

esp_err_t sound_comm_midi_hid(uint8_t kind, int8_t dx, int8_t dy)
{
    uint8_t data[3] = { kind, (uint8_t)dx, (uint8_t)dy };
    return sound_comm_send_frame_fast(CMD_MIDI_HID, data, sizeof(data));
}

esp_err_t sound_comm_midi_request_status(void)
{
    return sound_comm_send_frame_fast(CMD_MIDI_STATUS_REQ, NULL, 0);
}

void sound_comm_get_midi_status(sound_comm_midi_status_t *status,
                                uint32_t *generation)
{
    if (!status) return;
    uint8_t f = s_midi_flags;
    status->ble_enabled     = (f & 0x01) != 0;
    status->usb_enabled     = (f & 0x02) != 0;
    status->ble_advertising = (f & 0x04) != 0;
    status->ble_connected   = (f & 0x08) != 0;
    status->usb_mounted     = (f & 0x10) != 0;
    status->channel = s_midi_channel;
    status->notes_sent = s_midi_notes;
    status->ble_stage = s_midi_stage;
    status->ble_error = s_midi_err;
    if (generation) *generation = s_midi_generation;
}

esp_err_t sound_comm_dj_request_status(void)
{
    return sound_comm_send_frame_fast(CMD_DJ_STATUS, NULL, 0);
}

/* ── Chord helpers ───────────────────────────────── */
/* Interval table: 8 qualities × up to 4 notes (0 = no note for triads) */
static const int8_t s_chord_intervals[8][4] = {
    {0, 4, 7,  0},  /* Maj:   root, 3rd, 5th */
    {0, 3, 7,  0},  /* Min:   root, b3rd, 5th */
    {0, 3, 6,  0},  /* Dim:   root, b3rd, b5th */
    {0, 4, 8,  0},  /* Aug:   root, 3rd, #5th */
    {0, 4, 7, 10},   /* Dom7:  root, 3rd, 5th, b7th */
    {0, 4, 7, 11},   /* Maj7:  root, 3rd, 5th, 7th */
    {0, 3, 7, 10},   /* Min7:  root, b3rd, 5th, b7th */
    {0, 3, 6, 10},   /* m7b5:  root, b3rd, b5th, b7th */
};

esp_err_t sound_comm_play_chord(uint8_t root, uint8_t quality,
                                int8_t octave, uint8_t velocity)
{
    if (root > 11 || quality > 7) return ESP_ERR_INVALID_ARG;

    int base = 60 + root + (octave * 12);
    if (base < 0) base = 0;
    if (base > 115) base = 115;

    for (int i = 0; i < 4; i++) {
        int8_t interval = s_chord_intervals[quality][i];
        if (interval == 0 && i > 0) continue;  /* triad: skip 4th note */
        uint8_t note = (uint8_t)(base + interval);
        if (note > 127) note = 127;
        sound_comm_send_note(CMD_NOTE_ON, note, velocity);
    }
    return ESP_OK;
}

esp_err_t sound_comm_stop_chord(uint8_t root, uint8_t quality, int8_t octave)
{
    if (root > 11 || quality > 7) return ESP_ERR_INVALID_ARG;

    int base = 60 + root + (octave * 12);
    if (base < 0) base = 0;
    if (base > 115) base = 115;
    ESP_LOGI(TAG, "STOP_CHORD root=%u qual=%u oct=%d base=%d",
             root, quality, octave, base);
    for (int i = 0; i < 4; i++) {
        int8_t interval = s_chord_intervals[quality][i];
        if (interval == 0 && i > 0) continue;
        uint8_t note = (uint8_t)(base + interval);
        sound_comm_send_note(CMD_NOTE_OFF, note, 0);
    }
    return ESP_OK;
}

/* ── Arbitrary-interval chord (chord machine: sus / 7th / 5th / 9th) ── */

esp_err_t sound_comm_play_chord_notes(uint8_t base_note, const int8_t *intervals,
                                      uint8_t count, uint8_t velocity)
{
    if (!intervals || count == 0 || count > 6) {
        return ESP_ERR_INVALID_ARG;
    }

    int base = (int)base_note;
    if (base < 0) base = 0;
    if (base > 115) base = 115;

    for (uint8_t i = 0; i < count; i++) {
        int note = base + (int)intervals[i];
        if (note < 0) note = 0;
        if (note > 127) note = 127;
        sound_comm_send_note(CMD_NOTE_ON, (uint8_t)note, velocity);
    }
    return ESP_OK;
}

esp_err_t sound_comm_stop_chord_notes(uint8_t base_note, const int8_t *intervals,
                                      uint8_t count)
{
    if (!intervals || count == 0 || count > 6) {
        return ESP_ERR_INVALID_ARG;
    }

    int base = (int)base_note;
    if (base < 0) base = 0;
    if (base > 115) base = 115;

    for (uint8_t i = 0; i < count; i++) {
        int note = base + (int)intervals[i];
        if (note < 0) note = 0;
        if (note > 127) note = 127;
        sound_comm_send_note(CMD_NOTE_OFF, (uint8_t)note, 0);
    }
    return ESP_OK;
}

esp_err_t sound_comm_set_speaker_vol(uint8_t pct)
{
    ESP_LOGD(TAG, "SET_SPEAKER_VOL %u%%", pct);
    uint8_t data[1] = { pct };
    return sound_comm_send_frame(CMD_SET_SPEAKER_VOL, data, sizeof(data));
}

esp_err_t sound_comm_set_hp_vol(uint8_t pct)
{
    ESP_LOGD(TAG, "SET_HP_VOL %u%%", pct);
    uint8_t data[1] = { pct };
    return sound_comm_send_frame(CMD_SET_HP_VOL, data, sizeof(data));
}

esp_err_t sound_comm_set_dual_out(bool enabled)
{
    ESP_LOGD(TAG, "SET_DUAL_OUT %d", (int)enabled);
    uint8_t data[1] = { enabled ? 1U : 0U };
    return sound_comm_send_frame(CMD_SET_DUAL_OUT, data, sizeof(data));
}

esp_err_t sound_comm_set_usb_vol(uint8_t pct)
{
    if (pct > 100) pct = 100;
    ESP_LOGD(TAG, "SET_USB_VOL %u%%", pct);
    uint8_t data[1] = { pct };
    return sound_comm_send_frame(CMD_SET_USB_VOL, data, sizeof(data));
}

esp_err_t sound_comm_set_source_gain(uint8_t source, uint16_t gain_q15)
{
    if (source > SRC_GAIN_DECK) return ESP_ERR_INVALID_ARG;
    if (gain_q15 > 0x7FFFu) gain_q15 = 0x7FFFu;
    uint8_t data[3] = {
        source,
        (uint8_t)(gain_q15 >> 8),
        (uint8_t)(gain_q15 & 0xFFu),
    };
    ESP_LOGD(TAG, "SET_SOURCE_GAIN src=%u q15=%u", source, gain_q15);
    return sound_comm_send_frame(CMD_SET_SOURCE_GAIN, data, sizeof(data));
}

esp_err_t sound_comm_set_mic_vol(uint8_t pct)
{
    if (pct > 100) pct = 100;
    ESP_LOGI(TAG, "SET_MIC_VOL %u%%", pct);
    uint8_t data[1] = { pct };
    return sound_comm_send_frame(CMD_SET_MIC_VOL, data, sizeof(data));
}

bool sound_comm_usb_audio_is_streaming(void)
{
    return s_board_c_usb_status == 2;
}

bool sound_comm_usb_audio_is_loading(void)
{
    return s_board_c_usb_status == 9;
}

esp_err_t sound_comm_set_usb_audio(bool enabled)
{
    uint8_t data[1] = { enabled ? 1 : 0 };
    ESP_LOGI(TAG, "SET_USB_AUDIO %s", enabled ? "ON" : "OFF");
    return sound_comm_send_frame(CMD_SET_USB_AUDIO, data, sizeof(data));
}

esp_err_t sound_comm_usb_update_mode(bool enabled)
{
    uint8_t data[1] = { enabled ? 1 : 0 };
    ESP_LOGD(TAG, "USB_UPDATE_MODE %s", enabled ? "ON" : "OFF");
    return sound_comm_send_frame(CMD_USB_UPDATE_MODE, data, sizeof(data));
}

void sound_comm_get_usb_status(uint8_t *status, uint16_t *error)
{
    if (status) *status = s_board_c_usb_status;
    if (error) *error = s_board_c_usb_error;
}

/* ── Factory diagnostics (Board C) ─────────────────────────── */

esp_err_t sound_comm_diag_codec(void)
{
    ESP_LOGI(TAG, "DIAG_CODEC request");
    return sound_comm_send_frame(CMD_DIAG_CODEC, NULL, 0);
}

esp_err_t sound_comm_diag_tone(uint16_t freq_hz, uint16_t duration_ms)
{
    uint8_t data[3] = {
        (uint8_t)(freq_hz & 0xFF),
        (uint8_t)((freq_hz >> 8) & 0xFF),
        (uint8_t)(duration_ms / 10)
    };
    ESP_LOGI(TAG, "DIAG_TONE %u Hz %u ms", (unsigned)freq_hz,
             (unsigned)duration_ms);
    return sound_comm_send_frame(CMD_DIAG_TONE, data, sizeof(data));
}

bool sound_comm_poll_diag_codec(bool *ok, uint8_t *regs_vals, uint8_t *count)
{
    if (!s_diag_codec_ready) return false;
    s_diag_codec_ready = false;
    if (ok) *ok = s_diag_codec_ok;
    if (count) *count = s_diag_codec_count;
    if (regs_vals) {
        for (uint8_t i = 0; i < SOUND_DIAG_CODEC_REGS * 2; i++) {
            regs_vals[i] = s_diag_codec_vals[i];
        }
    }
    return true;
}

bool sound_comm_poll_diag_tone(bool *ok, uint16_t *peak, bool *usb_streaming,
                               uint8_t *attempts, uint16_t *peak_left,
                               uint16_t *peak_right)
{
    if (!s_diag_tone_ready) return false;
    s_diag_tone_ready = false;
    if (ok) *ok = s_diag_tone_ok;
    if (peak) *peak = s_diag_tone_peak;
    if (usb_streaming) *usb_streaming = s_diag_tone_usb;
    if (attempts) *attempts = s_diag_tone_attempts ? s_diag_tone_attempts : 1;
    if (peak_left) *peak_left = s_diag_tone_peak_l;
    if (peak_right) *peak_right = s_diag_tone_peak_r;
    return true;
}

esp_err_t sound_comm_diag_sd(uint16_t size_kb)
{
    uint8_t data[2] = {
        (uint8_t)(size_kb >> 8),
        (uint8_t)(size_kb & 0xFF),
    };
    ESP_LOGI(TAG, "DIAG_SD request (%u KB)", (unsigned)size_kb);
    return sound_comm_send_frame(CMD_DIAG_SD, data, sizeof(data));
}

bool sound_comm_poll_diag_sd(bool *mounted, uint8_t *ok, uint16_t *wr_kbps,
                             uint16_t *rd_kbps, uint16_t *size_kb,
                             uint8_t *verified, uint16_t *free_mb)
{
    if (!s_diag_sd_ready) return false;
    s_diag_sd_ready = false;
    if (mounted) *mounted = s_diag_sd_mounted;
    if (ok) *ok = s_diag_sd_ok;
    if (wr_kbps) *wr_kbps = s_diag_sd_wr_kbps;
    if (rd_kbps) *rd_kbps = s_diag_sd_rd_kbps;
    if (size_kb) *size_kb = s_diag_sd_size_kb;
    if (verified) *verified = s_diag_sd_verified;
    if (free_mb) *free_mb = s_diag_sd_free_mb;
    return true;
}

esp_err_t sound_comm_pitch_bend(uint16_t value)
{
    uint8_t data[2] = { (uint8_t)(value & 0x7F), (uint8_t)((value >> 7) & 0x7F) };
    return sound_comm_send_frame(CMD_PITCH_BEND, data, sizeof(data));
}

/* ═══════════════════════════════════════════════
 *  SD Card File Operations
 * ═══════════════════════════════════════════════ */

/* ── SD listing state ────────────────────────── */
/* Board C sends a folder in pages of MD7_SD_LIST_PAGE entries.  The pages
 * collect here (in PSRAM, as a full list is ~30 KB) until the whole folder,
 * or SD_RESP_QUEUE_MAX entries of it, has arrived. */
static sd_file_info_t *s_sd_resp_entries    = NULL;
static int            s_sd_resp_count       = 0;     /* entries collected */
static int            s_sd_resp_total       = 0;     /* entries in the folder */
static bool           s_sd_resp_header_rcvd = false; /* current page's header */
static int            s_sd_page_count       = 0;     /* entries in this page */
static int            s_sd_page_rcvd        = 0;     /* of them, arrived */
static int            s_sd_list_start       = 0;     /* this page's first entry */
static char           s_sd_list_path[91]    = {0};

sd_file_info_t *sound_comm_sd_alloc_list(void)
{
    sd_file_info_t *list = heap_caps_calloc(SD_RESP_QUEUE_MAX, sizeof(*list),
                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!list) list = calloc(SD_RESP_QUEUE_MAX, sizeof(*list));
    if (!list) ESP_LOGE(TAG, "SD list: out of memory");
    return list;
}

static void sd_list_reset(void)
{
    s_sd_resp_count       = 0;
    s_sd_resp_total       = 0;
    s_sd_resp_header_rcvd = false;
    s_sd_page_count       = 0;
    s_sd_page_rcvd        = 0;
    s_sd_list_start       = 0;
}

/* Payload: [path_len(1)][path(N)][start(2, LE)]; path_len 0 = card root.
 * Older Board C firmware ignores the start and sends its first page. */
static esp_err_t sd_list_send_page(int start)
{
    uint8_t data[1 + sizeof(s_sd_list_path) + 2];
    uint8_t pl = (uint8_t)strlen(s_sd_list_path);
    data[0] = pl;
    memcpy(&data[1], s_sd_list_path, pl);
    data[1 + pl] = (uint8_t)(start & 0xFF);
    data[2 + pl] = (uint8_t)(start >> 8);
    s_sd_list_start       = start;
    s_sd_resp_header_rcvd = false;
    s_sd_page_count       = 0;
    s_sd_page_rcvd        = 0;
    return sound_comm_send_frame(CMD_SD_LIST, data, (uint8_t)(pl + 3));
}

static uint8_t        s_sd_loaded_bank      = 0xFF;
static char           s_sd_loaded_name[SD_FILENAME_MAX] = {0};
static bool           s_sd_loaded_ok        = false;
static bool           s_sd_loaded_pending   = false;
static uint8_t        s_sd_loaded_preset_count = 0;
static char           s_sd_loaded_preset_names[4][21] = {{0}};

/* ── Preset list response state ──────────────── */
static uint8_t        s_sd_preset_count = 0;
static uint8_t        s_sd_preset_idx[4] = {0};
static char           s_sd_preset_names[4][21] = {{0}};
static bool           s_sd_preset_pending = false;

void sound_comm_sd_discard_responses(void)
{
    sd_list_reset();
    s_sd_loaded_bank = 0xFF;
    s_sd_loaded_name[0] = '\0';
    s_sd_loaded_ok = false;
    s_sd_loaded_pending = false;
    s_sd_loaded_preset_count = 0;
    s_sd_preset_count = 0;
    s_sd_preset_pending = false;
    /* Slot info / waveform / trim ack */
    s_si_pending = false;
    s_wf_buckets_req = 0;
    s_wf_expected = 0;
    s_wf_received = 0;
    s_wf_ready = false;
    s_wf_failed = false;
    s_wf_req_us = 0;
    s_trim_ack_pending = false;
    s_ss_pending = false;
    s_sl_pending = false;
    s_sl_done = false;
    s_sl_timed_out = false;
    s_sl_req_us = 0;
    s_sb_count = 0;
    s_kit_get_pending = false;
    s_kit_set_pending = false;
    s_mic_pending = false;
}

esp_err_t sound_comm_dj_reanchor(uint8_t deck)
{
    /* Re-latch Board C's disc→file mapping at the stream's current frame.
     * Sent when the Turntable page re-attaches to a deck that kept playing in
     * the background; without it the position servo treats the whole
     * background interval as error and seeks backwards. */
    uint8_t data = deck;
    ESP_LOGI(TAG, "DJ_REANCHOR deck=%u", deck);
    return sound_comm_send_frame(CMD_DJ_REANCHOR, &data, 1);
}

esp_err_t sound_comm_fw_version_req(void)
{
    /* Clears the last answer so the caller cannot show a stale build id
     * from a board that has since been reflashed or unplugged. */
    s_fw_ver_ok = false;
    return sound_comm_send_frame(CMD_FW_VERSION, NULL, 0);
}

bool sound_comm_get_fw_version(uint8_t out[3])
{
    if (!s_fw_ver_ok) return false;
    out[0] = s_fw_ver[0];
    out[1] = s_fw_ver[1];
    out[2] = s_fw_ver[2];
    return true;
}

esp_err_t sound_comm_sd_request_list(const char *path)
{
    ESP_LOGI(TAG, "SD_LIST request -> Board C (/%s)", path ? path : "");
    sd_list_reset();
    if (!s_sd_resp_entries) s_sd_resp_entries = sound_comm_sd_alloc_list();
    if (!s_sd_resp_entries) return ESP_ERR_NO_MEM;
    size_t pl = (path && path[0]) ? strlen(path) : 0;
    if (pl > sizeof(s_sd_list_path) - 1) pl = sizeof(s_sd_list_path) - 1;
    memcpy(s_sd_list_path, path ? path : "", pl);
    s_sd_list_path[pl] = '\0';
    return sd_list_send_page(0);
}

esp_err_t sound_comm_sd_load(uint8_t bank, const char *filename, uint8_t preset_idx)
{
    if (bank > 15) return ESP_ERR_INVALID_ARG;
    size_t fname_len = strlen(filename);
    if (fname_len > SD_FILENAME_MAX - 1) fname_len = SD_FILENAME_MAX - 1;

    uint8_t data[2 + SD_FILENAME_MAX];
    data[0] = bank;
    data[1] = preset_idx;
    data[2] = (uint8_t)fname_len;
    memcpy(&data[3], filename, fname_len);

    ESP_LOGI(TAG, "SD_LOAD bank=%d preset=%d file=%s", bank, preset_idx, filename);
    s_sd_loaded_pending = false;
    return sound_comm_send_frame(CMD_SD_LOAD, data, 3 + fname_len);
}

esp_err_t sound_comm_sd_unload(uint8_t bank)
{
    if (bank > 15) return ESP_ERR_INVALID_ARG;
    uint8_t data[1] = { bank };
    ESP_LOGI(TAG, "SD_UNLOAD bank=%d", bank);
    return sound_comm_send_frame(CMD_SD_UNLOAD, data, 1);
}

esp_err_t sound_comm_dj_load(uint8_t deck, const char *filename)
{
    if (deck > 1 || !filename) return ESP_ERR_INVALID_ARG;
    size_t fname_len = strlen(filename);
    if (fname_len > SD_FILENAME_MAX - 1) fname_len = SD_FILENAME_MAX - 1;

    uint8_t data[2 + SD_FILENAME_MAX];
    data[0] = deck;
    data[1] = (uint8_t)fname_len;
    memcpy(&data[2], filename, fname_len);
    return sound_comm_send_frame(CMD_DJ_LOAD, data, 2 + fname_len);
}

esp_err_t sound_comm_dj_transport(uint8_t deck, bool playing)
{
    if (deck > 1) return ESP_ERR_INVALID_ARG;
    uint8_t data[2] = { deck, playing ? 1U : 0U };
    return sound_comm_send_frame(CMD_DJ_TRANSPORT, data, sizeof(data));
}

esp_err_t sound_comm_dj_mix(uint8_t param, uint8_t value)
{
    if (param > DJ_MIX_EQ_TILT) return ESP_ERR_INVALID_ARG;
    if (value > 100) value = 100;
    uint8_t data[2] = { param, value };
    return sound_comm_send_frame_fast(CMD_DJ_MIX, data, sizeof(data));
}

esp_err_t sound_comm_dj_scrub(uint8_t deck, int16_t delta_centidegrees)
{
    if (deck > 1 || delta_centidegrees == 0) return ESP_ERR_INVALID_ARG;
    uint16_t raw = (uint16_t)delta_centidegrees;
    uint8_t data[3] = { deck, (uint8_t)(raw >> 8), (uint8_t)raw };
    return sound_comm_send_frame_fast(CMD_DJ_SCRUB, data, sizeof(data));
}

/* 1000 = 33 1/3 RPM (the platter's nominal 200 deg/s).  A negative rate plays
 * the stream backwards; 0 stops the audio and keeps the file position. */
esp_err_t sound_comm_dj_rate(uint8_t deck, int16_t rate_permille)
{
    if (deck > 1) return ESP_ERR_INVALID_ARG;
    uint16_t raw = (uint16_t)rate_permille;
    uint8_t data[3] = { deck, (uint8_t)(raw >> 8), (uint8_t)raw };
    return sound_comm_send_frame_fast(CMD_DJ_RATE, data, sizeof(data));
}

static uint32_t s_dj_shaft_count;

uint32_t sound_comm_get_dj_shaft_count(void)
{
    return s_dj_shaft_count;
}

/* Raw platter shaft report: absolute angle in centidegrees (0..35999) and the
 * FOC observer's rate in 0.1 deg/s, exactly as Board B sends them in
 * CMD_SHAFT_TELEMETRY.  Fire-and-forget, ~2 ms cadence. */
esp_err_t sound_comm_dj_shaft(uint8_t deck, float angle_deg, float rate_deg_s)
{
    if (deck > 1) return ESP_ERR_INVALID_ARG;
    float a = fmodf(angle_deg, 360.0f);
    if (a < 0.0f) a += 360.0f;
    uint16_t angle_cd = (uint16_t)(lroundf(a * 100.0f) % 36000L);
    long rd = lroundf(rate_deg_s * 10.0f);
    if (rd > 32767) rd = 32767;
    if (rd < -32768) rd = -32768;
    uint16_t rate_dd = (uint16_t)(int16_t)rd;
    uint8_t data[5] = {
        deck,
        (uint8_t)(angle_cd >> 8), (uint8_t)(angle_cd & 0xFF),
        (uint8_t)(rate_dd >> 8), (uint8_t)(rate_dd & 0xFF),
    };
    s_dj_shaft_count++;
    return sound_comm_send_frame_fast(CMD_DJ_SHAFT, data, sizeof(data));
}

esp_err_t sound_comm_sd_list_presets(const char *filename)
{
    size_t fname_len = strlen(filename);
    if (fname_len > SD_FILENAME_MAX - 1) fname_len = SD_FILENAME_MAX - 1;

    uint8_t data[1 + SD_FILENAME_MAX];
    data[0] = (uint8_t)fname_len;
    memcpy(&data[1], filename, fname_len);

    ESP_LOGI(TAG, "SD_LIST_PRESETS file=%s", filename);
    s_sd_preset_pending = false;
    return sound_comm_send_frame(CMD_SD_LIST_PRESETS, data, 1 + fname_len);
}

/* ═══════════════════════════════════════════════
 *  Beat & Sampler · slot info / waveform / trim
 * ═══════════════════════════════════════════════ */

esp_err_t sound_comm_slot_info_req(uint16_t slot)
{
    uint8_t data[2] = { (uint8_t)(slot & 0xFF), (uint8_t)(slot >> 8) };
    s_si_pending = false;
    return sound_comm_send_frame(CMD_SLOT_INFO, data, sizeof(data));
}

bool sound_comm_poll_slot_info(sound_comm_slot_info_t *out)
{
    if (!s_si_pending) return false;
    s_si_pending = false;
    if (out) *out = s_si;
    return true;
}

esp_err_t sound_comm_request_waveform(uint16_t slot, uint8_t buckets)
{
    if (buckets == 0 || buckets > SOUND_COMM_WF_MAX_BUCKETS) {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t data[3] = { (uint8_t)(slot & 0xFF), (uint8_t)(slot >> 8), buckets };
    s_wf_buckets_req = buckets;
    s_wf_expected = 0;
    s_wf_received = 0;
    s_wf_ready = false;
    s_wf_failed = false;
    s_wf_req_us = esp_timer_get_time();
    ESP_LOGI(TAG, "WAVEFORM request slot %u (%u buckets)", (unsigned)slot, buckets);
    return sound_comm_send_frame(CMD_WAVEFORM, data, sizeof(data));
}

bool sound_comm_waveform_busy(void)
{
    return s_wf_req_us != 0 && !s_wf_ready && !s_wf_failed;
}

bool sound_comm_waveform_poll(const int8_t **min, const int8_t **max,
                              uint8_t *buckets, bool *ready, bool *failed)
{
    /* Long files make Board C scan the SD for several seconds (it yields
     * between windows) — allow 12 s before giving up. */
    if (s_wf_req_us != 0 && !s_wf_ready && !s_wf_failed &&
        (esp_timer_get_time() - s_wf_req_us) > 12000000) {
        s_wf_failed = true;
        ESP_LOGW(TAG, "WAVEFORM timed out");
    }
    if (min) *min = s_wf_min;
    if (max) *max = s_wf_max;
    if (buckets) *buckets = s_wf_buckets_req;
    if (ready) *ready = s_wf_ready;
    if (failed) *failed = s_wf_failed;
    return (s_wf_ready || s_wf_failed);
}

esp_err_t sound_comm_trim_set(uint16_t slot, uint32_t start, uint32_t end)
{
    uint8_t data[10];
    data[0] = (uint8_t)(slot & 0xFF);
    data[1] = (uint8_t)(slot >> 8);
    data[2] = (uint8_t)(start);
    data[3] = (uint8_t)(start >> 8);
    data[4] = (uint8_t)(start >> 16);
    data[5] = (uint8_t)(start >> 24);
    data[6] = (uint8_t)(end);
    data[7] = (uint8_t)(end >> 8);
    data[8] = (uint8_t)(end >> 16);
    data[9] = (uint8_t)(end >> 24);
    s_trim_ack_pending = false;
    ESP_LOGI(TAG, "TRIM_SET slot %u: %u..%u", (unsigned)slot,
             (unsigned)start, (unsigned)end);
    return sound_comm_send_frame(CMD_TRIM_SET, data, sizeof(data));
}

esp_err_t sound_comm_slot_pitch_set(uint16_t slot, int8_t semi, int8_t cents)
{
    uint8_t data[4];
    data[0] = (uint8_t)(slot & 0xFF);
    data[1] = (uint8_t)(slot >> 8);
    data[2] = (uint8_t)semi;
    data[3] = (uint8_t)cents;
    s_sp_ack_pending = false;
    ESP_LOGI(TAG, "SLOT_PITCH_SET slot %u: %+d semi %+d cents",
             (unsigned)slot, (int)semi, (int)cents);
    return sound_comm_send_frame(CMD_SLOT_PITCH_SET, data, sizeof(data));
}

bool sound_comm_poll_slot_pitch_ack(uint16_t *slot, bool *ok)
{
    if (!s_sp_ack_pending) return false;
    s_sp_ack_pending = false;
    if (slot) *slot = s_sp_ack_slot;
    if (ok)   *ok = s_sp_ack_ok;
    return true;
}

bool sound_comm_poll_trim_ack(uint16_t *slot, bool *ok)
{
    if (!s_trim_ack_pending) return false;
    s_trim_ack_pending = false;
    if (slot) *slot = s_trim_ack_slot;
    if (ok) *ok = s_trim_ack_ok;
    return true;
}

esp_err_t sound_comm_slot_set(uint16_t slot, const char *filename)
{
    if (!filename) return ESP_ERR_INVALID_ARG;
    size_t flen = strlen(filename);
    if (flen > 128) return ESP_ERR_INVALID_ARG;
    uint8_t data[3 + 128];
    data[0] = (uint8_t)(slot & 0xFF);
    data[1] = (uint8_t)(slot >> 8);
    data[2] = (uint8_t)flen;
    memcpy(&data[3], filename, flen);
    s_ss_pending = false;
    ESP_LOGI(TAG, "SLOT_SET slot %u <- %s", (unsigned)slot, filename);
    return sound_comm_send_frame(CMD_SLOT_SET, data, (uint16_t)(3 + flen));
}

bool sound_comm_poll_slot_set(uint16_t *slot, bool *ok)
{
    if (!s_ss_pending) return false;
    s_ss_pending = false;
    if (slot) *slot = s_ss_slot;
    if (ok) *ok = s_ss_ok;
    return true;
}

esp_err_t sound_comm_slot_list_req(void)
{
    s_sl_count = 0;
    s_sl_total = 0;
    s_sl_done  = false;
    s_sl_timed_out = false;
    s_sl_pending = true;
    s_sl_req_us = esp_timer_get_time();
    ESP_LOGI(TAG, "SLOT_LIST request → Board C");
    return sound_comm_send_frame(CMD_SLOT_LIST_REQ, NULL, 0);
}

int sound_comm_poll_slot_list(sound_comm_slot_name_t *out, int max_entries,
                              bool *timed_out)
{
    if (timed_out) *timed_out = false;
    if (!s_sl_done) {
        /* Board C answers in a handful of small frames — 2 s is plenty. */
        if (s_sl_pending && s_sl_req_us != 0 &&
            (esp_timer_get_time() - s_sl_req_us) > 2000000) {
            s_sl_done = true;
            s_sl_timed_out = true;
            ESP_LOGW(TAG, "SLOT_LIST timed out (%u/%u)",
                     s_sl_count, s_sl_total);
        } else {
            return -1;
        }
    }

    s_sl_done = false;
    s_sl_pending = false;
    s_sl_req_us = 0;
    if (timed_out) *timed_out = s_sl_timed_out;
    s_sl_timed_out = false;

    int n = 0;
    for (int i = 0; i < s_sl_count && out && n < max_entries; i++) {
        out[n].slot = s_sl_slots[i];
        memcpy(out[n].name, s_sl_names[i], sizeof(out[n].name));
        out[n].name[sizeof(out[n].name) - 1] = '\0';
        n++;
    }
    return n;
}

esp_err_t sound_comm_slot_bank_load(uint16_t slot, uint8_t bank)
{
    uint8_t data[3] = { (uint8_t)(slot & 0xFF), (uint8_t)(slot >> 8), bank };
    ESP_LOGI(TAG, "SLOT_BANK_LOAD slot %u → bank %u", (unsigned)slot, bank);
    return sound_comm_send_frame(CMD_SLOT_BANK_LOAD, data, sizeof(data));
}

esp_err_t sound_comm_slot_patch_arm(uint16_t slot)
{
    uint8_t data[2] = { (uint8_t)(slot & 0xFF), (uint8_t)(slot >> 8) };
    ESP_LOGI(TAG, "SLOT_PATCH_ARM slot %u", (unsigned)slot);
    return sound_comm_send_frame(CMD_SLOT_PATCH_ARM, data, sizeof(data));
}

bool sound_comm_poll_slot_patch_arm(uint16_t *slot, bool *ok)
{
    if (s_spa_count == 0) return false;
    if (slot) *slot = s_spa_q[0].slot;
    if (ok)   *ok   = s_spa_q[0].ok;
    s_spa_count--;
    for (int i = 0; i < s_spa_count; i++) s_spa_q[i] = s_spa_q[i + 1];
    return true;
}

bool sound_comm_poll_slot_bank_load(uint16_t *slot, uint8_t *bank, bool *ok)
{
    if (s_sb_count == 0) return false;
    if (slot) *slot = s_sb_q[0].slot;
    if (bank) *bank = s_sb_q[0].bank;
    if (ok)   *ok   = s_sb_q[0].ok;
    s_sb_count--;
    for (int i = 0; i < s_sb_count; i++) s_sb_q[i] = s_sb_q[i + 1];
    return true;
}

esp_err_t sound_comm_kit_get(void)
{
    s_kit_get_pending = false;
    ESP_LOGI(TAG, "KIT_GET request → Board C");
    return sound_comm_send_frame(CMD_KIT_GET, NULL, 0);
}

bool sound_comm_poll_kit_get(uint16_t out[13], bool *ok)
{
    if (!s_kit_get_pending) return false;
    s_kit_get_pending = false;
    if (out) memcpy(out, s_kit_get, sizeof(s_kit_get));
    if (ok) *ok = s_kit_get_ok;
    return true;
}

esp_err_t sound_comm_kit_set(const uint16_t *slots)
{
    if (!slots) return ESP_ERR_INVALID_ARG;
    uint8_t data[26];
    for (int i = 0; i < 13; i++) {
        data[i * 2]     = (uint8_t)(slots[i] & 0xFF);
        data[i * 2 + 1] = (uint8_t)(slots[i] >> 8);
    }
    s_kit_set_pending = false;
    ESP_LOGI(TAG, "KIT_SET → Board C (save to SD)");
    return sound_comm_send_frame(CMD_KIT_SET, data, sizeof(data));
}

bool sound_comm_poll_kit_set(bool *ok)
{
    if (!s_kit_set_pending) return false;
    s_kit_set_pending = false;
    if (ok) *ok = s_kit_set_ok;
    return true;
}

esp_err_t sound_comm_mic_cmd(uint8_t action)
{
    uint8_t data[1] = { action };
    return sound_comm_send_frame(CMD_MIC_REC, data, sizeof(data));
}

bool sound_comm_poll_mic(uint8_t *state, uint8_t *level, uint8_t *peak,
                         uint16_t *secs, char *name, size_t name_len)
{
    if (!s_mic_pending) return false;
    s_mic_pending = false;
    if (state) *state = s_mic_state;
    if (level) *level = s_mic_level;
    if (peak)  *peak  = s_mic_peak;
    if (secs)  *secs  = s_mic_secs;
    if (name && name_len > 0) {
        strncpy(name, s_mic_name, name_len - 1);
        name[name_len - 1] = '\0';
    }
    return true;
}

/* Called from the UART RX handler when a CMD_SD_LIST_RESP or
 * CMD_SD_LOAD_RESP frame arrives.  Stores data for later poll. */
void sound_comm_on_sd_response(uint8_t cmd, const uint8_t *data, uint8_t len)
{
    /* NOTE: `data` points to the raw frame buffer where
     * data[0] = CMD byte.  Payload starts at data[1]. */
    if (cmd == CMD_SD_LIST_RESP) {
        if (!s_sd_resp_header_rcvd && len >= 2) {
            /* A page's header: data[1] = entries in this page, data[2..3] =
             * entries in the whole folder (LE).  Older Board C firmware
             * sends only the first byte and a single page. */
            s_sd_page_count = data[1];
            s_sd_page_rcvd  = 0;
            s_sd_resp_total = (len >= 4)
                ? (int)(data[2] | (data[3] << 8))
                : s_sd_resp_count + s_sd_page_count;
            s_sd_resp_header_rcvd = true;
            ESP_LOGD(TAG, "SD_LIST page from %d: %d of %d entries",
                     s_sd_list_start, s_sd_page_count, s_sd_resp_total);
        } else if (s_sd_resp_header_rcvd && len >= 3) {
            /* Entry frame: data[1]=flags, data[2]=name_len, data[3..]=name */
            s_sd_page_rcvd++;
            if (s_sd_resp_entries && s_sd_resp_count < SD_RESP_QUEUE_MAX) {
                sd_file_info_t *e = &s_sd_resp_entries[s_sd_resp_count];
                e->flags    = data[1];
                e->name_len = data[2];
                size_t copy = (e->name_len < SD_FILENAME_MAX - 1)
                              ? e->name_len : SD_FILENAME_MAX - 1;
                if (copy > 0 && len >= (int)(3 + copy)) {
                    memcpy(e->name, &data[3], copy);
                    e->name[copy] = '\0';
                } else {
                    e->name[0] = '\0';
                }
                s_sd_resp_count++;
            }
        }
    } else if (cmd == CMD_SD_LOAD_RESP && len >= 5) {
        /* data[1]=bank, data[2]=result, data[3]=preset_count,
         * data[4]=name_len, data[5..]=name,
         * then [p0_len][p0_name]...[pN_len][pN_name] */
        s_sd_loaded_bank = data[1];
        s_sd_loaded_ok   = (data[2] == 0x00);
        s_sd_loaded_preset_count = data[3];
        uint8_t name_len = data[4];
        uint8_t data_idx = 5;
        if (name_len > 0 && (int)(data_idx + name_len) <= len) {
            size_t copy = (name_len < SD_FILENAME_MAX - 1)
                          ? name_len : SD_FILENAME_MAX - 1;
            memcpy(s_sd_loaded_name, &data[data_idx], copy);
            s_sd_loaded_name[copy] = '\0';
            data_idx += name_len;
        } else {
            s_sd_loaded_name[0] = '\0';
        }
        /* Parse trailing preset names */
        for (uint8_t p = 0; p < 4; p++) {
            s_sd_loaded_preset_names[p][0] = '\0';
        }
        uint8_t pc = s_sd_loaded_preset_count;
        if (pc > 4) pc = 4;
        for (uint8_t p = 0; p < pc && (int)(data_idx + 1) <= len; p++) {
            uint8_t pl = data[data_idx++];
            if (pl > 20) pl = 20;
            if (pl > 0 && (int)(data_idx + pl) <= len) {
                memcpy(s_sd_loaded_preset_names[p], &data[data_idx], pl);
                s_sd_loaded_preset_names[p][pl] = '\0';
                data_idx += pl;
            }
        }
        s_sd_loaded_pending = true;
        ESP_LOGI(TAG, "SD_LOAD_RESP: bank=%d ok=%d presets=%d name=%s",
                 s_sd_loaded_bank, s_sd_loaded_ok,
                 s_sd_loaded_preset_count, s_sd_loaded_name);
    } else if (cmd == CMD_SD_LIST_PRESETS_RESP && len >= 2) {
        /* data[1]=total, then [file_idx(1)+name_len(1)+name(N)]... */
        s_sd_preset_count = data[1];
        uint8_t data_idx = 2;
        uint8_t pc = (s_sd_preset_count < 4) ? s_sd_preset_count : 4;
        for (uint8_t p = 0; p < pc && (int)(data_idx + 2) <= len; p++) {
            s_sd_preset_idx[p] = data[data_idx++];
            uint8_t nl = data[data_idx++];
            if (nl > 20) nl = 20;
            if (nl > 0 && (int)(data_idx + nl) <= len) {
                memcpy(s_sd_preset_names[p], &data[data_idx], nl);
                s_sd_preset_names[p][nl] = '\0';
                data_idx += nl;
            } else {
                s_sd_preset_names[p][0] = '\0';
            }
        }
        s_sd_preset_pending = true;
        ESP_LOGI(TAG, "SD_LIST_PRESETS_RESP: %d presets", s_sd_preset_count);
    }
}

bool sound_comm_poll_sd_response(sd_file_info_t *entries, int max_entries,
                                  int *out_count,
                                  uint8_t *out_loaded_bank,
                                  char *out_loaded_name, int name_max,
                                  bool *out_loaded_ok,
                                  uint8_t *out_loaded_preset_count,
                                  char (*out_loaded_preset_names)[21],
                                  uint8_t *out_preset_count,
                                  uint8_t *out_preset_idx,
                                  char (*out_preset_names)[21])
{
    bool had_data = false;
    /* -1 until a whole folder listing is in this batch; 0 is a valid
     * answer and means the folder (or the card) is empty. */
    if (out_count) *out_count = -1;

    /* Copy file listing entries to caller — only once every page has
     * arrived.  When a page completes and the folder has more, ask for the
     * next page from here, not the UART RX handler. */
    bool page_done = s_sd_resp_header_rcvd && s_sd_page_rcvd >= s_sd_page_count;
    if (entries && out_count && page_done && s_sd_page_count > 0
        && s_sd_resp_count < s_sd_resp_total
        && s_sd_resp_count < SD_RESP_QUEUE_MAX) {
        sd_list_send_page(s_sd_list_start + s_sd_page_count);
    } else if (entries && out_count && page_done && s_sd_resp_entries) {
        int n = (s_sd_resp_count < max_entries) ? s_sd_resp_count : max_entries;
        memcpy(entries, s_sd_resp_entries, (size_t)n * sizeof(sd_file_info_t));
        *out_count = n;
        had_data = true;
        if (s_sd_resp_total > SD_RESP_QUEUE_MAX) {
            ESP_LOGW(TAG, "SD list: showing %d of %d entries",
                     SD_RESP_QUEUE_MAX, s_sd_resp_total);
        }
        /* Reset for next request */
        sd_list_reset();
    }

    /* Copy load response */
    if (s_sd_loaded_pending) {
        s_sd_loaded_pending = false;
        if (out_loaded_bank)          *out_loaded_bank = s_sd_loaded_bank;
        if (out_loaded_name && name_max > 0) {
            strncpy(out_loaded_name, s_sd_loaded_name, name_max - 1);
            out_loaded_name[name_max - 1] = '\0';
        }
        if (out_loaded_ok)            *out_loaded_ok   = s_sd_loaded_ok;
        if (out_loaded_preset_count)  *out_loaded_preset_count = s_sd_loaded_preset_count;
        if (out_loaded_preset_names) {
            for (int p = 0; p < 4; p++) {
                strncpy(out_loaded_preset_names[p],
                        s_sd_loaded_preset_names[p], 20);
                out_loaded_preset_names[p][20] = '\0';
            }
        }
        had_data = true;
    }

    /* Copy preset list response */
    if (s_sd_preset_pending) {
        s_sd_preset_pending = false;
        if (out_preset_count)  *out_preset_count = s_sd_preset_count;
        if (out_preset_idx) {
            memcpy(out_preset_idx, s_sd_preset_idx, 4 * sizeof(uint8_t));
        }
        if (out_preset_names) {
            for (int p = 0; p < 4; p++) {
                strncpy(out_preset_names[p], s_sd_preset_names[p], 20);
                out_preset_names[p][20] = '\0';
            }
        }
        had_data = true;
    }

    return had_data;
}

/* ═══════════════════════════════════════════════
 *  Drum & Sequencer Commands
 * ═══════════════════════════════════════════════ */

esp_err_t sound_comm_set_bpm(uint16_t bpm)
{
    uint8_t data[2] = { (uint8_t)(bpm & 0xFF), (uint8_t)(bpm >> 8) };
    return sound_comm_send_frame_fast(CMD_SET_BPM, data, sizeof(data));
}

esp_err_t sound_comm_sequencer_run(bool on)
{
    uint8_t data[1] = { on ? 1 : 0 };
    return sound_comm_send_frame_fast(CMD_SEQUENCER_RUN, data, sizeof(data));
}

esp_err_t sound_comm_set_pattern_len(uint8_t len, uint8_t step_ticks)
{
    /* PPQ 48: 12 ticks = one 16th note (the step of the drum looper and the
     * pulse grid of the sequencer page). */
    if (step_ticks == 0) step_ticks = 12;
    uint8_t data[2] = { len, step_ticks };
    return sound_comm_send_frame_fast(CMD_SET_PATTERN_LEN, data, sizeof(data));
}

esp_err_t sound_comm_sequencer_clear(void)
{
    return sound_comm_send_frame_fast(CMD_SEQUENCER_CLEAR, NULL, 0);
}

esp_err_t sound_comm_schedule_drum(uint8_t step, uint8_t pattern_len,
                                    uint8_t drum_note, uint8_t velocity,
                                    uint8_t tag)
{
    uint8_t data[5] = { step, pattern_len, drum_note, velocity, tag };
    return sound_comm_send_frame_fast(CMD_SET_DRUM_PATTERN, data, sizeof(data));
}

esp_err_t sound_comm_seq_note(uint8_t step, uint8_t pattern_len,
                               uint8_t note, uint8_t velocity,
                               uint8_t dur_steps, uint8_t target,
                               uint8_t tag, uint8_t tag_off)
{
    uint8_t data[8] = { step, pattern_len, note, velocity,
                        dur_steps, target, tag, tag_off };
    return sound_comm_send_frame_fast(CMD_SEQ_NOTE, data, sizeof(data));
}

/* ── Sequencer track channels (4-track sequencer) ── */

esp_err_t sound_comm_seq_track_setup(uint8_t track, uint8_t type,
                                     uint16_t patch)
{
    uint8_t data[4] = { track, type, (uint8_t)(patch & 0xFF),
                        (uint8_t)(patch >> 8) };
    return sound_comm_send(CMD_SEQ_TRK_SETUP, data, sizeof(data));
}

esp_err_t sound_comm_seq_track_kit(uint8_t track,
                                   const sound_comm_seq_kit_t kit[13])
{
    uint8_t data[1 + 13 * 4];
    data[0] = track;
    for (int i = 0; i < 13; i++) {
        data[1 + i * 4]     = kit[i].kind;
        data[1 + i * 4 + 1] = (uint8_t)(kit[i].val & 0xFF);
        data[1 + i * 4 + 2] = (uint8_t)(kit[i].val >> 8);
        data[1 + i * 4 + 3] = kit[i].bank;
    }
    return sound_comm_send(CMD_SEQ_TRK_KIT, data, sizeof(data));
}

esp_err_t sound_comm_seq_track_note(uint8_t track, bool on, uint8_t note,
                                    uint8_t velocity)
{
    uint8_t data[4] = { track, on ? 1 : 0, note, velocity };
    return sound_comm_send_frame_fast(CMD_SEQ_TRK_NOTE, data, sizeof(data));
}

esp_err_t sound_comm_seq_track_param(uint8_t track, uint8_t param,
                                     uint8_t value)
{
    uint8_t data[3] = { track, param, value };
    return sound_comm_send(CMD_SEQ_TRK_PARAM, data, sizeof(data));
}

esp_err_t sound_comm_looper_note(uint8_t voice, uint8_t drum_note,
                                 uint8_t velocity)
{
    uint8_t data[3] = { voice, drum_note, velocity };
    return sound_comm_send_frame_fast(CMD_LOOPER_VOICE_NOTE, data, sizeof(data));
}

esp_err_t sound_comm_looper_voice_fx(uint8_t voice, uint8_t pan, int8_t pitch)
{
    uint8_t data[3] = { voice, pan, (uint8_t)((int)pitch + 24) };
    return sound_comm_send(CMD_LOOPER_VOICE_FX, data, sizeof(data));
}

esp_err_t sound_comm_drum_note(uint8_t drum_note, uint8_t velocity)
{
    uint8_t data[2] = { drum_note, velocity };
    return sound_comm_send_frame_fast(CMD_DRUM_NOTE, data, sizeof(data));
}

esp_err_t sound_comm_drums_off(void)
{
    uint8_t data[2] = { 0, 0 };  /* note=0 vel=0 → all drums off */
    return sound_comm_send_frame_fast(CMD_DRUM_NOTE, data, sizeof(data));
}

esp_err_t sound_comm_drums_on(void)
{
    return sound_comm_send_frame_fast(CMD_DRUMS_ON, NULL, 0);
}

/* ═══════════════════════════════════════════════
 *  UART Packet Loss Test (Board C)
 * ═══════════════════════════════════════════════ */

static uint32_t s_test_sent_c = 0;
static uint32_t s_test_recv_c = 0;

/* Called from RX task when CMD_UART_TEST_ACK received */
void sound_comm_test_ack(uint16_t seq)
{
    s_test_recv_c++;
    (void)seq;
}

esp_err_t sound_comm_test_send_c(uint16_t seq, uint8_t payload_len)
{
    uint8_t data[32];
    data[0] = (uint8_t)(seq & 0xFF);
    data[1] = (uint8_t)((seq >> 8) & 0xFF);
    for (uint8_t i = 2; i < 2 + payload_len && i < 32; i++) data[i] = (uint8_t)i;
    s_test_sent_c++;
    return sound_comm_send_frame_fast(CMD_UART_TEST, data, 2 + payload_len);
}

void sound_comm_test_stats_c(uint32_t *sent, uint32_t *recv)
{
    *sent = s_test_sent_c;
    *recv = s_test_recv_c;
}
