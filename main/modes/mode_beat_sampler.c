/*
 * mode_beat_sampler.c — Beat & Sampler mode (SD file browser + preset picker)
 * Extracted from synthesizer_app.c
 */
#include "mode_beat_sampler.h"
#include "mode_chord.h"       /* s_chord_label */
#include "mode_freeplay.h"    /* s_fp_engine_label, s_fp_octave_label */
#include "comm/sound_comm.h"
#include "comm/motor_comm.h"
#include "core/cmd_protocol.h"
#include "input/piano_keyboard.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <stdio.h>
#include <string.h>

static const char *TAG = "BEAT_SMP";

/* ── Global state (extern'd via mode_chord.h / mode_freeplay.h) ── */
// s_chord_label   — used for file/preset listings
// s_fp_engine_label — shows loaded sample name
// s_fp_octave_label  — shows sampler octave

/* ═══════════════════════════════════════════════════
 *  Sampler mode state
 * ═══════════════════════════════════════════════════ */
static uint8_t  s_sampler_bank   = 0;
static int8_t   s_sampler_octave = 0;
static char     s_sampler_file[100] = {0};
static char     s_sampler_preset_name[21] = {0};
typedef enum { SAMPLER_UI_BROWSE, SAMPLER_UI_PICK_PRESET, SAMPLER_UI_LOADING, SAMPLER_UI_PLAY } sampler_ui_t;
static sampler_ui_t s_sampler_ui = SAMPLER_UI_BROWSE;
static uint8_t  s_sampler_preset_count = 0;
static uint8_t  s_sampler_preset_idx[4] = {0};
static char     s_sampler_preset_names[4][21] = {{0}};
static int      s_sampler_preset_cursor = 0;

/* ── SD file explorer state ────────────────────── */
static bool       s_file_explorer_active = false;
static bool       s_file_list_loaded     = false;
static sd_file_info_t s_file_entries[SD_RESP_QUEUE_MAX];
static int        s_file_count           = 0;
static int        s_file_cursor          = 0;
static bool       s_file_load_pending    = false;
static int64_t    s_sampler_req_time     = 0;
static int        s_sampler_req_retries  = 0;
static uint8_t    s_sampler_load_idx     = 0;
#define SAMPLER_REQ_TIMEOUT_MS  800
#define SAMPLER_REQ_MAX_RETRIES 3

/* ── Externs from main app (for key handler routing) ── */
extern bool s_btn_aux1_pressed;
extern bool s_btn_aux2_pressed;

/* ═══════════════════════════════════════════════════
 *  Public API
 * ═══════════════════════════════════════════════════ */

bool beat_sampler_is_file_explorer_active(void)
{
    return s_file_explorer_active;
}

void beat_sampler_mode_enter(void)
{
    piano_keyboard_set_bitmask_sender(sound_comm_send_keypress_bits);
    sound_comm_send(CMD_ALL_NOTES_OFF, NULL, 0);
    sound_comm_set_sound_fx(31);  /* switch to sampler engine */
    s_sampler_ui = SAMPLER_UI_BROWSE;
    s_file_explorer_active = false;
    s_file_list_loaded = false;
    s_file_count = 0;
    s_file_cursor = 0;
}

void beat_sampler_mode_exit(void)
{
    s_file_explorer_active = false;
    s_file_list_loaded = false;
}

void beat_sampler_handle_aux1(void)
{
    /* ── PICK_PRESET: load the selected preset ── */
    if (s_sampler_ui == SAMPLER_UI_PICK_PRESET && s_sampler_preset_count > 0) {
        uint8_t n = (s_sampler_preset_count < 4) ? s_sampler_preset_count : 4;
        if (s_sampler_preset_cursor < n) {
            uint8_t file_idx = s_sampler_preset_idx[s_sampler_preset_cursor];
            ESP_LOGI(TAG, "AUX1: loading preset %d (file_idx=%d): %s",
                     s_sampler_preset_cursor, file_idx,
                     s_sampler_preset_names[s_sampler_preset_cursor]);
            strncpy(s_sampler_preset_name, s_sampler_preset_names[s_sampler_preset_cursor], 20);
            sound_comm_sd_load(s_sampler_bank, s_sampler_file, file_idx);
            s_file_load_pending = true;
            s_sampler_ui = SAMPLER_UI_LOADING;
            s_sampler_req_time = esp_timer_get_time();
            s_sampler_req_retries = 0;
            s_sampler_load_idx = file_idx;
        }
        return;
    }

    /* ── PLAY: go back to browse ── */
    if (s_sampler_ui == SAMPLER_UI_PLAY) {
        s_sampler_ui = SAMPLER_UI_BROWSE;
        s_file_explorer_active = true;
        s_file_list_loaded = false;
        s_file_count = 0;
        sound_comm_sd_request_list();
        return;
    }

    /* ── BROWSE: toggle file explorer ── */
    if (s_file_explorer_active && s_file_count > 0) {
        if (s_file_cursor < s_file_count) {
            sd_file_info_t *sel = &s_file_entries[s_file_cursor];
            if (sel->flags & 0x02) {
                /* SF2: request preset list first */
                ESP_LOGI(TAG, "AUX1: SF2 selected, requesting presets: %s", sel->name);
                strncpy(s_sampler_file, sel->name, SD_FILENAME_MAX - 1);
                s_sampler_file[SD_FILENAME_MAX - 1] = '\0';
                sound_comm_sd_list_presets(sel->name);
                s_sampler_ui = SAMPLER_UI_LOADING;
                s_sampler_preset_count = 0;
                s_sampler_req_time = esp_timer_get_time();
                s_sampler_req_retries = 0;
            } else if (sel->flags & 0x01) {
                /* WAV: load directly */
                ESP_LOGI(TAG, "AUX1: loading WAV: %s", sel->name);
                sound_comm_sd_load(s_sampler_bank, sel->name, 0);
                s_file_load_pending = true;
                s_sampler_ui = SAMPLER_UI_LOADING;
                s_sampler_req_time = esp_timer_get_time();
                s_sampler_req_retries = 0;
                s_sampler_load_idx = 0;
            }
        }
        s_file_explorer_active = false;
    } else {
        /* Enter file explorer (or re-request if open but empty) */
        s_file_explorer_active = true;
        s_file_list_loaded = false;
        s_file_count = 0;
        s_file_cursor = 0;
        sound_comm_sd_request_list();
        ESP_LOGI(TAG, "AUX1: file explorer opened, requesting SD list…");
    }
}

void beat_sampler_handle_aux2(void)
{
    /* ── Back from preset picker ── */
    if (s_sampler_ui == SAMPLER_UI_PICK_PRESET) {
        s_sampler_ui = SAMPLER_UI_BROWSE;
        s_file_explorer_active = true;
        s_file_list_loaded = false;
        s_file_count = 0;
        sound_comm_sd_request_list();
        ESP_LOGI(TAG, "AUX2: back to file browser");
        return;
    }
}

void beat_sampler_poll(void)
{
    int count = 0;
    uint8_t loaded_bank = 0xFF;
    char loaded_name[SD_FILENAME_MAX] = {0};
    bool loaded_ok = false;
    uint8_t loaded_preset_count = 0;
    char loaded_preset_names[4][21] = {{0}};
    uint8_t list_preset_count = 0;
    uint8_t list_preset_idx[4] = {0};
    char list_preset_names[4][21] = {{0}};

    bool had = sound_comm_poll_sd_response(s_file_entries, SD_RESP_QUEUE_MAX,
                                            &count,
                                            &loaded_bank, loaded_name,
                                            SD_FILENAME_MAX, &loaded_ok,
                                            &loaded_preset_count, loaded_preset_names,
                                            &list_preset_count, list_preset_idx,
                                            list_preset_names);

    /* ── Retry timeout ── */
    if (!had && s_sampler_ui == SAMPLER_UI_LOADING && s_sampler_req_time != 0) {
        int64_t elapsed_ms = (esp_timer_get_time() - s_sampler_req_time) / 1000;
        if (elapsed_ms > SAMPLER_REQ_TIMEOUT_MS) {
            if (s_sampler_req_retries < SAMPLER_REQ_MAX_RETRIES) {
                s_sampler_req_retries++;
                s_sampler_req_time = esp_timer_get_time();
                if (s_file_load_pending) {
                    ESP_LOGW(TAG, "Load timeout, retry %d/%d", s_sampler_req_retries,
                             SAMPLER_REQ_MAX_RETRIES);
                    sound_comm_sd_load(s_sampler_bank, s_sampler_file,
                                       s_sampler_load_idx);
                } else {
                    ESP_LOGW(TAG, "Preset list timeout, retry %d/%d",
                             s_sampler_req_retries, SAMPLER_REQ_MAX_RETRIES);
                    sound_comm_sd_list_presets(s_sampler_file);
                }
            } else {
                ESP_LOGE(TAG, "Request failed after %d retries, back to browse",
                         SAMPLER_REQ_MAX_RETRIES);
                s_sampler_ui = SAMPLER_UI_BROWSE;
                s_file_load_pending = false;
                s_sampler_preset_count = 0;
                s_sampler_req_time = 0;
            }
        }
    }
    if (!had) return;

    /* ── File listing arrived ── */
    if (count > 0) {
        s_file_count = count;
        s_file_list_loaded = true;
        s_file_cursor = 0;
    }

    /* ── Preset list arrived ── */
    if (list_preset_count > 0) {
        s_sampler_req_time = 0;
        s_sampler_preset_count = list_preset_count;
        memcpy(s_sampler_preset_idx, list_preset_idx, sizeof(list_preset_idx));
        memcpy(s_sampler_preset_names, list_preset_names, sizeof(list_preset_names));
        s_sampler_preset_cursor = 0;
        s_sampler_ui = SAMPLER_UI_PICK_PRESET;
        ESP_LOGI(TAG, "Preset list: %d presets", list_preset_count);
    }

    /* ── Load confirmation ── */
    if (loaded_bank != 0xFF && loaded_name[0] != '\0') {
        s_sampler_req_time = 0;
        s_file_load_pending = false;
        strncpy(s_sampler_file, loaded_name, SD_FILENAME_MAX - 1);
        s_sampler_file[SD_FILENAME_MAX - 1] = '\0';
        if (loaded_ok) {
            s_sampler_ui = SAMPLER_UI_PLAY;
            sound_comm_set_sound_fx(31);
            if (s_sampler_preset_name[0] == '\0') {
                strncpy(s_sampler_preset_name, loaded_name, 20);
                s_sampler_preset_name[20] = '\0';
            }
            /* Set corner label AFTER sound FX switch so it takes priority */
            ESP_LOGI(TAG, "Loaded: %s → engine=Sampler", s_sampler_preset_name);
        }
    }
}

void beat_sampler_update_notches(uint8_t m0_notch, uint8_t m1_notch)
{
    /* ── File explorer mode: M0 angle navigates file list ── */
    if (s_file_explorer_active && s_file_list_loaded && s_file_count > 0) {
        uint16_t m0_angle = 0;
        motor_comm_get_angle(0, &m0_angle);
        int cursor = (int)(((uint32_t)m0_angle * (uint32_t)s_file_count) / 360U);
        if (cursor >= s_file_count) cursor = s_file_count - 1;
        int8_t octave = (int8_t)(m1_notch % 5) - 2;
        if (cursor != s_file_cursor) {
            s_file_cursor = cursor;
        }
        if (octave != s_sampler_octave) {
            s_sampler_octave = octave;
            sound_comm_send_fast(CMD_SET_OCTAVE, (const uint8_t *)&octave, 1);
        }
        return;
    }

    /* ── Preset picker mode ── */
    if (s_sampler_ui == SAMPLER_UI_PICK_PRESET && s_sampler_preset_count > 0) {
        uint8_t n = (s_sampler_preset_count < 4) ? s_sampler_preset_count : 4;
        uint8_t cursor = m0_notch % n;
        if (cursor != (uint8_t)s_sampler_preset_cursor) {
            s_sampler_preset_cursor = cursor;
        }
        int8_t octave = (int8_t)(m1_notch % 5) - 2;
        if (octave != s_sampler_octave) {
            s_sampler_octave = octave;
            sound_comm_send_fast(CMD_SET_OCTAVE, (const uint8_t *)&octave, 1);
        }
        return;
    }

    /* ── Play mode: just octave ── */
    int8_t octave = (int8_t)(m1_notch % 5) - 2;
    if (octave != s_sampler_octave) {
        s_sampler_octave = octave;
        sound_comm_send_fast(CMD_SET_OCTAVE, (const uint8_t *)&octave, 1);
    }
}
