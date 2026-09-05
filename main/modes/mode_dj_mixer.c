#include "modes/mode_dj_mixer.h"
#include "comm/motor_comm.h"
#include "comm/sound_comm.h"
#include "core/cmd_protocol.h"
#include "input/piano_keyboard.h"
#include "ui/ui_dj_mixer.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <string.h>

static const char *TAG = "DJ_MIXER";

#define DJ_DECKS 2
#define DJ_MOTOR_UPDATE_MS 50
#define DJ_ROTATION_CDEG_PER_SEC 20000
#define DJ_START_STATUS_GRACE_US 500000

static sd_file_info_t s_wav_files[SD_RESP_QUEUE_MAX];
static uint8_t s_wav_count;
static bool s_list_ready;
static uint8_t s_cursor[DJ_DECKS];
static char s_loaded_name[DJ_DECKS][SD_FILENAME_MAX];
static bool s_loaded[DJ_DECKS];
static bool s_loading[DJ_DECKS];
static bool s_playing[DJ_DECKS];
static float s_motor_angle[DJ_DECKS];
static uint16_t s_motor_start_cdeg[DJ_DECKS];
static int64_t s_play_started_us[DJ_DECKS];
static uint32_t s_play_status_generation[DJ_DECKS];
static int64_t s_last_motor_update_us;
static uint8_t s_crossfader = 50;
static uint8_t s_master = 80;
static uint8_t s_eq_tilt = 50;
static bool s_active;
static bool s_ui_dirty;

static uint8_t clamp_percent(int value)
{
    if (value < 0) return 0;
    if (value > 100) return 100;
    return (uint8_t)value;
}

static const char *selected_name(uint8_t deck)
{
    if (s_wav_count == 0 || deck >= DJ_DECKS) return "NO WAV FILES";
    return s_wav_files[s_cursor[deck]].name;
}

static void refresh_ui(void)
{
    dj_mixer_view_t view = {
        .selected = { selected_name(0), selected_name(1) },
        .loaded = { s_loaded_name[0], s_loaded_name[1] },
        .file_count = s_wav_count,
        .list_ready = s_list_ready,
        .cursor = { s_cursor[0], s_cursor[1] },
        .is_loaded = { s_loaded[0], s_loaded[1] },
        .is_loading = { s_loading[0], s_loading[1] },
        .is_playing = { s_playing[0], s_playing[1] },
        .angle = { s_motor_angle[0], s_motor_angle[1] },
        .crossfader = s_crossfader,
        .master = s_master,
        .eq_tilt = s_eq_tilt,
    };
    dj_mixer_page_update(&view);
    s_ui_dirty = false;
}

static void set_deck_playing(uint8_t deck, bool playing)
{
    if (deck >= DJ_DECKS || !s_loaded[deck]) return;
    s_playing[deck] = playing;
    sound_comm_dj_transport(deck, playing);
    if (playing) {
        uint16_t angle_deg = 0;
        motor_comm_get_angle(deck, &angle_deg);
        s_motor_start_cdeg[deck] = (uint16_t)(angle_deg * 100U);
        s_play_started_us[deck] = esp_timer_get_time();
        sound_comm_get_dj_status(NULL, &s_play_status_generation[deck]);
    } else {
        motor_comm_set_mode(deck, MOTOR_MODE_DETENT);
        motor_comm_set_detents(deck, s_wav_count > 0 ? s_wav_count : 1);
    }
    s_ui_dirty = true;
}

void dj_mode_enter(void)
{
    sound_comm_sd_discard_responses();
    s_active = true;
    s_wav_count = 0;
    s_list_ready = false;
    s_cursor[0] = 0;
    s_cursor[1] = 0;
    s_loading[0] = false;
    s_loading[1] = false;
    s_playing[0] = false;
    s_playing[1] = false;
    piano_keyboard_set_bitmask_sender(NULL);
    sound_comm_drums_on();
    sound_comm_dj_mix(DJ_MIX_CROSSFADER, s_crossfader);
    sound_comm_dj_mix(DJ_MIX_MASTER, s_master);
    sound_comm_dj_mix(DJ_MIX_EQ_TILT, s_eq_tilt);
    sound_comm_sd_request_list();
    s_ui_dirty = true;
    refresh_ui();
}

void dj_mode_exit(void)
{
    for (uint8_t deck = 0; deck < DJ_DECKS; deck++) {
        if (s_playing[deck]) sound_comm_dj_transport(deck, false);
        s_playing[deck] = false;
        s_loading[deck] = false;
    }
    sound_comm_dj_mix(DJ_MIX_EQ_TILT, 50);
    s_active = false;
}

void dj_mode_handle_aux(uint8_t deck)
{
    if (!s_active || deck >= DJ_DECKS) return;
    if (s_wav_count == 0) {
        sound_comm_sd_request_list();
        return;
    }

    const char *selected = selected_name(deck);
    if (s_loaded[deck] && strcmp(selected, s_loaded_name[deck]) == 0) {
        set_deck_playing(deck, !s_playing[deck]);
        return;
    }

    if (s_playing[deck]) set_deck_playing(deck, false);
    s_loaded[deck] = false;
    s_loaded_name[deck][0] = '\0';
    s_loading[deck] = true;
    sound_comm_dj_load(deck, selected);
    s_ui_dirty = true;
    refresh_ui();
}

void dj_mode_handle_key(uint8_t note, bool on)
{
    if (!s_active || !on) return;
    switch (note) {
    case 61: sound_comm_drum_note(36, 120); break;
    case 63: sound_comm_drum_note(38, 120); break;
    case 66: sound_comm_drum_note(42, 110); break;
    case 68: sound_comm_drum_note(46, 110); break;
    case 70: sound_comm_drum_note(49, 115); break;
    case 60:
        s_crossfader = clamp_percent((int)s_crossfader - 10);
        sound_comm_dj_mix(DJ_MIX_CROSSFADER, s_crossfader);
        break;
    case 62:
        s_crossfader = 50;
        sound_comm_dj_mix(DJ_MIX_CROSSFADER, s_crossfader);
        break;
    case 64:
        s_crossfader = clamp_percent((int)s_crossfader + 10);
        sound_comm_dj_mix(DJ_MIX_CROSSFADER, s_crossfader);
        break;
    case 65:
        s_master = clamp_percent((int)s_master - 5);
        sound_comm_dj_mix(DJ_MIX_MASTER, s_master);
        break;
    case 67:
        s_master = clamp_percent((int)s_master + 5);
        sound_comm_dj_mix(DJ_MIX_MASTER, s_master);
        break;
    case 69:
        s_eq_tilt = clamp_percent((int)s_eq_tilt - 10);
        sound_comm_dj_mix(DJ_MIX_EQ_TILT, s_eq_tilt);
        break;
    case 71:
        s_eq_tilt = clamp_percent((int)s_eq_tilt + 10);
        sound_comm_dj_mix(DJ_MIX_EQ_TILT, s_eq_tilt);
        break;
    default:
        return;
    }
    s_ui_dirty = true;
    refresh_ui();
}

void dj_mode_update_angles(float m0_deg, float m1_deg, int8_t octave)
{
    (void)octave;
    float angles[DJ_DECKS] = { m0_deg, m1_deg };
    for (uint8_t deck = 0; deck < DJ_DECKS; deck++) {
        s_motor_angle[deck] = angles[deck];
        if (s_playing[deck]) s_ui_dirty = true;
        if (!s_playing[deck] && !s_loading[deck] && s_wav_count > 0) {
            uint8_t cursor = (uint8_t)((angles[deck] * s_wav_count) / 360.0f);
            if (cursor >= s_wav_count) cursor = s_wav_count - 1;
            if (cursor != s_cursor[deck]) {
                s_cursor[deck] = cursor;
                s_ui_dirty = true;
            }
        }
    }
}

void dj_mode_poll(void)
{
    if (!s_active) return;

    int count = 0;
    uint8_t loaded_deck = 0xFF;
    char loaded_name[SD_FILENAME_MAX] = {0};
    bool loaded_ok = false;
    bool had_response = sound_comm_poll_sd_response(
        s_wav_files, SD_RESP_QUEUE_MAX, &count,
        &loaded_deck, loaded_name, sizeof(loaded_name), &loaded_ok,
        NULL, NULL, NULL, NULL, NULL);

    if (had_response && loaded_deck == 0xFF) {
        s_wav_count = 0;
        for (int index = 0; index < count && s_wav_count < SD_RESP_QUEUE_MAX; index++) {
            if (s_wav_files[index].flags & 0x01) {
                if (s_wav_count != index) {
                    s_wav_files[s_wav_count] = s_wav_files[index];
                }
                s_wav_count++;
            }
        }
        for (uint8_t left = 0; left < s_wav_count; left++) {
            for (uint8_t right = left + 1; right < s_wav_count; right++) {
                if (strcasecmp(s_wav_files[left].name, s_wav_files[right].name) > 0) {
                    sd_file_info_t swap = s_wav_files[left];
                    s_wav_files[left] = s_wav_files[right];
                    s_wav_files[right] = swap;
                }
            }
        }
        s_list_ready = true;
        s_cursor[0] = 0;
        s_cursor[1] = s_wav_count > 1 ? 1 : 0;
        uint16_t detents = s_wav_count > 0 ? s_wav_count : 1;
        motor_comm_set_detents(0, detents);
        motor_comm_set_detents(1, detents);
        s_ui_dirty = true;
    }

    if (had_response && loaded_deck < DJ_DECKS) {
        s_loading[loaded_deck] = false;
        if (loaded_ok) {
            strncpy(s_loaded_name[loaded_deck], loaded_name, SD_FILENAME_MAX - 1);
            s_loaded_name[loaded_deck][SD_FILENAME_MAX - 1] = '\0';
            s_loaded[loaded_deck] = true;
            set_deck_playing(loaded_deck, true);
        } else {
            s_loaded[loaded_deck] = false;
            s_loaded_name[loaded_deck][0] = '\0';
            ESP_LOGE(TAG, "Deck %u failed to load %s", loaded_deck, loaded_name);
        }
        s_ui_dirty = true;
    }

    int64_t now_us = esp_timer_get_time();
    uint8_t remote_playing = 0;
    uint32_t status_generation = 0;
    sound_comm_get_dj_status(&remote_playing, &status_generation);
    for (uint8_t deck = 0; deck < DJ_DECKS; deck++) {
        if (s_playing[deck] &&
            now_us - s_play_started_us[deck] >= DJ_START_STATUS_GRACE_US &&
            status_generation != s_play_status_generation[deck] &&
            (remote_playing & (1U << deck)) == 0) {
            s_playing[deck] = false;
            motor_comm_set_mode(deck, MOTOR_MODE_DETENT);
            motor_comm_set_detents(deck, s_wav_count > 0 ? s_wav_count : 1);
            s_ui_dirty = true;
        }
    }

    if (now_us - s_last_motor_update_us >= DJ_MOTOR_UPDATE_MS * 1000LL) {
        s_last_motor_update_us = now_us;
        for (uint8_t deck = 0; deck < DJ_DECKS; deck++) {
            if (!s_playing[deck]) continue;
            int64_t elapsed_us = now_us - s_play_started_us[deck];
            uint32_t advance = (uint32_t)((elapsed_us * DJ_ROTATION_CDEG_PER_SEC) / 1000000LL);
            uint16_t target = (uint16_t)((s_motor_start_cdeg[deck] + advance) % 36000U);
            motor_comm_set_angle_fast(deck, target);
        }
    }

    if (s_ui_dirty) refresh_ui();
}