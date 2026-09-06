#include "modes/mode_dj_mixer.h"
#include "comm/motor_comm.h"
#include "comm/sound_comm.h"
#include "core/cmd_protocol.h"
#include "core/synthesizer_app.h"
#include "input/piano_keyboard.h"
#include "ui/ui_dj_browser.h"
#include "ui/ui_dj_mixer.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <math.h>
#include <string.h>

static const char *TAG = "DJ_MIXER";

#define DJ_DECKS 2
#define DJ_PLATTER_SPEED_CDEG_S 20000
#define DJ_START_STATUS_GRACE_US 500000
#define DJ_SCRUB_START_GRACE_US 700000
#define DJ_SCRUB_FORWARD_MIN_DEG_S 300.0f
#define DJ_SCRUB_REWIND_MAX_DEG_S -40.0f
#define DJ_SCRUB_SEND_INTERVAL_US 50000
#define DJ_STATUS_INTERVAL_US 100000
#define DJ_HOLD_ENTER_DEG_S 15.0f
#define DJ_HOLD_ENTER_US 120000
#define DJ_HOLD_PROBE_CDEG_S 3000
#define DJ_HOLD_RELEASE_DEG_S 20.0f
#define DJ_HOLD_RELEASE_US 80000

static sd_file_info_t s_wav_files[SD_RESP_QUEUE_MAX];
static uint8_t s_wav_count;
static bool s_list_ready;
static uint8_t s_cursor[DJ_DECKS];
static char s_loaded_name[DJ_DECKS][SD_FILENAME_MAX];
static bool s_loaded[DJ_DECKS];
static bool s_loading[DJ_DECKS];
static bool s_playing[DJ_DECKS];
static bool s_hold_paused[DJ_DECKS];
static int64_t s_hold_candidate_us[DJ_DECKS];
static int64_t s_release_candidate_us[DJ_DECKS];
static bool s_browser_active;
static float s_last_motor_angle[DJ_DECKS];
static int64_t s_last_angle_us;
static int32_t s_scrub_accum_cdeg[DJ_DECKS];
static int64_t s_last_scrub_send_us[DJ_DECKS];
static int64_t s_play_started_us[DJ_DECKS];
static uint32_t s_play_status_generation[DJ_DECKS];
static uint32_t s_current_frame[DJ_DECKS];
static uint32_t s_total_frames[DJ_DECKS];
static uint32_t s_progress_generation;
static int64_t s_last_status_request_us;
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
        .is_held = { s_hold_paused[0], s_hold_paused[1] },
        .current_frame = { s_current_frame[0], s_current_frame[1] },
        .total_frames = { s_total_frames[0], s_total_frames[1] },
        .crossfader = s_crossfader,
        .master = s_master,
        .eq_tilt = s_eq_tilt,
    };
    dj_mixer_page_update(&view);
    s_ui_dirty = false;
}

static const char *browser_row(uint8_t deck, int8_t offset)
{
    if (s_wav_count == 0) return offset == 0 ? "NO WAV FILES" : "";
    int index = (int)s_cursor[deck] + offset;
    while (index < 0) index += s_wav_count;
    while (index >= s_wav_count) index -= s_wav_count;
    return s_wav_files[index].name;
}

static void refresh_browser(void)
{
    bool confirmed[DJ_DECKS] = {
        s_loaded[0] && strcmp(selected_name(0), s_loaded_name[0]) == 0,
        s_loaded[1] && strcmp(selected_name(1), s_loaded_name[1]) == 0,
    };
    dj_browser_view_t view = {
        .rows = {
            { browser_row(0, -1), browser_row(0, 0), browser_row(0, 1) },
            { browser_row(1, -1), browser_row(1, 0), browser_row(1, 1) },
        },
        .cursor = { s_cursor[0], s_cursor[1] },
        .file_count = s_wav_count,
        .loading = { s_loading[0], s_loading[1] },
        .confirmed = { confirmed[0], confirmed[1] },
    };
    dj_browser_page_update(&view);
    s_ui_dirty = false;
}

static void set_deck_playing(uint8_t deck, bool playing)
{
    if (deck >= DJ_DECKS || !s_loaded[deck]) return;
    s_playing[deck] = playing;
    s_hold_paused[deck] = false;
    s_hold_candidate_us[deck] = 0;
    s_release_candidate_us[deck] = 0;
    sound_comm_dj_transport(deck, playing);
    if (playing) {
        motor_comm_set_velocity(deck, DJ_PLATTER_SPEED_CDEG_S);
        motor_comm_get_angle_f(deck, &s_last_motor_angle[deck]);
        s_play_started_us[deck] = esp_timer_get_time();
        s_last_angle_us = s_play_started_us[deck];
        s_scrub_accum_cdeg[deck] = 0;
        sound_comm_get_dj_status(NULL, &s_play_status_generation[deck]);
    } else {
        motor_comm_set_velocity(deck, 0);
        motor_comm_set_mode(deck, s_browser_active ? MOTOR_MODE_DETENT
                                                   : MOTOR_MODE_FREE_SPIN);
        if (s_browser_active) {
            motor_comm_set_detents(deck, s_wav_count > 0 ? s_wav_count : 1);
        }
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
    s_hold_paused[0] = false;
    s_hold_paused[1] = false;
    s_browser_active = false;
    s_last_angle_us = 0;
    motor_comm_set_mode(0, MOTOR_MODE_FREE_SPIN);
    motor_comm_set_mode(1, MOTOR_MODE_FREE_SPIN);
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
        motor_comm_set_velocity(deck, 0);
        s_playing[deck] = false;
        s_hold_paused[deck] = false;
        s_loading[deck] = false;
    }
    sound_comm_dj_mix(DJ_MIX_EQ_TILT, 50);
    s_active = false;
}

void dj_mode_restore_motors(void)
{
    if (!s_active) return;
    for (uint8_t deck = 0; deck < DJ_DECKS; deck++) {
        if (s_browser_active) {
            motor_comm_set_velocity(deck, 0);
            motor_comm_set_mode(deck, MOTOR_MODE_DETENT);
            motor_comm_set_detents(deck, s_wav_count > 0 ? s_wav_count : 1);
        } else if (s_playing[deck]) {
            motor_comm_set_velocity(deck, DJ_PLATTER_SPEED_CDEG_S);
        } else {
            motor_comm_set_velocity(deck, 0);
            motor_comm_set_mode(deck, MOTOR_MODE_FREE_SPIN);
        }
    }
}

static void load_selected_deck(uint8_t deck)
{
    if (deck >= DJ_DECKS) return;
    if (s_wav_count == 0) {
        sound_comm_sd_request_list();
        return;
    }
    const char *selected = selected_name(deck);
    if (s_playing[deck]) set_deck_playing(deck, false);
    s_loaded[deck] = false;
    s_loaded_name[deck][0] = '\0';
    s_loading[deck] = true;
    sound_comm_dj_load(deck, selected);
    s_ui_dirty = true;
    refresh_browser();
}

void dj_mode_handle_aux1(void)
{
    if (!s_active) return;
    if (s_browser_active) load_selected_deck(0);
    else if (s_loaded[0]) set_deck_playing(0, !s_playing[0]);
}

void dj_mode_handle_aux3(void)
{
    if (!s_active) return;
    if (s_browser_active) load_selected_deck(1);
    else if (s_loaded[1]) set_deck_playing(1, !s_playing[1]);
}

void dj_mode_handle_aux2(void)
{
    if (!s_active) return;
    s_browser_active = !s_browser_active;
    if (s_browser_active) {
        for (uint8_t deck = 0; deck < DJ_DECKS; deck++) {
            if (s_hold_paused[deck]) {
                sound_comm_dj_transport(deck, true);
                s_hold_paused[deck] = false;
            }
            motor_comm_set_velocity(deck, 0);
            motor_comm_set_mode(deck, MOTOR_MODE_DETENT);
            motor_comm_set_detents(deck, s_wav_count > 0 ? s_wav_count : 1);
        }
        synthesizer_app_show_page(PAGE_DJ_BROWSER);
        refresh_browser();
    } else {
        for (uint8_t deck = 0; deck < DJ_DECKS; deck++) {
            if (s_playing[deck]) {
                motor_comm_set_velocity(deck, DJ_PLATTER_SPEED_CDEG_S);
                motor_comm_get_angle_f(deck, &s_last_motor_angle[deck]);
                s_play_started_us[deck] = esp_timer_get_time();
                s_scrub_accum_cdeg[deck] = 0;
            } else {
                motor_comm_set_mode(deck, MOTOR_MODE_FREE_SPIN);
            }
        }
        synthesizer_app_show_page(PAGE_DJ_MIXER);
        refresh_ui();
    }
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
    int64_t now_us = esp_timer_get_time();
    float dt = s_last_angle_us > 0 ? (float)(now_us - s_last_angle_us) / 1000000.0f : 0.0f;
    for (uint8_t deck = 0; deck < DJ_DECKS; deck++) {
        float measured_velocity = 0.0f;
        motor_comm_get_velocity_f(deck, &measured_velocity);
        float delta = angles[deck] - s_last_motor_angle[deck];
        if (delta > 180.0f) delta -= 360.0f;
        if (delta < -180.0f) delta += 360.0f;
        if (s_browser_active && !s_loading[deck] && s_wav_count > 0) {
            uint8_t cursor = (uint8_t)((angles[deck] * s_wav_count) / 360.0f);
            if (cursor >= s_wav_count) cursor = s_wav_count - 1;
            if (cursor != s_cursor[deck]) {
                s_cursor[deck] = cursor;
                s_ui_dirty = true;
            }
        } else if (s_playing[deck] && s_hold_paused[deck] && dt > 0.0f) {
            if (measured_velocity >= DJ_HOLD_RELEASE_DEG_S) {
                if (s_release_candidate_us[deck] == 0) {
                    s_release_candidate_us[deck] = now_us;
                } else if (now_us - s_release_candidate_us[deck] >=
                           DJ_HOLD_RELEASE_US) {
                    s_hold_paused[deck] = false;
                    s_release_candidate_us[deck] = 0;
                    sound_comm_dj_transport(deck, true);
                    motor_comm_set_velocity(deck, DJ_PLATTER_SPEED_CDEG_S);
                    s_play_started_us[deck] = now_us;
                    sound_comm_get_dj_status(NULL, &s_play_status_generation[deck]);
                    s_ui_dirty = true;
                }
            } else {
                s_release_candidate_us[deck] = 0;
                if (delta > 0.10f || delta < -0.10f) {
                    s_scrub_accum_cdeg[deck] += (int32_t)(delta * 100.0f);
                }
            }
        } else if (s_playing[deck] && dt > 0.0f &&
                   now_us - s_play_started_us[deck] >= DJ_SCRUB_START_GRACE_US) {
            if (fabsf(measured_velocity) <= DJ_HOLD_ENTER_DEG_S) {
                if (s_hold_candidate_us[deck] == 0) {
                    s_hold_candidate_us[deck] = now_us;
                } else if (now_us - s_hold_candidate_us[deck] >= DJ_HOLD_ENTER_US) {
                    s_hold_candidate_us[deck] = 0;
                    s_hold_paused[deck] = true;
                    sound_comm_dj_transport(deck, false);
                    motor_comm_set_velocity(deck, DJ_HOLD_PROBE_CDEG_S);
                    s_scrub_accum_cdeg[deck] = 0;
                    s_ui_dirty = true;
                }
            } else {
                s_hold_candidate_us[deck] = 0;
            }
            float expected = 200.0f * dt;
            float manual_delta = delta - expected;
            if (measured_velocity >= DJ_SCRUB_FORWARD_MIN_DEG_S ||
                measured_velocity <= DJ_SCRUB_REWIND_MAX_DEG_S) {
                s_scrub_accum_cdeg[deck] += (int32_t)(manual_delta * 100.0f);
            }
        }
        if (s_playing[deck] &&
            (now_us - s_last_scrub_send_us[deck]) >= DJ_SCRUB_SEND_INTERVAL_US &&
            (s_scrub_accum_cdeg[deck] >= 25 || s_scrub_accum_cdeg[deck] <= -25)) {
            int32_t amount = s_scrub_accum_cdeg[deck];
            if (amount > INT16_MAX) amount = INT16_MAX;
            if (amount < INT16_MIN) amount = INT16_MIN;
            sound_comm_dj_scrub(deck, (int16_t)amount);
            s_scrub_accum_cdeg[deck] -= amount;
            s_last_scrub_send_us[deck] = now_us;
        }
        s_last_motor_angle[deck] = angles[deck];
    }
    s_last_angle_us = now_us;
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
            s_current_frame[loaded_deck] = 0;
            s_total_frames[loaded_deck] = 0;
        } else {
            s_loaded[loaded_deck] = false;
            s_loaded_name[loaded_deck][0] = '\0';
            ESP_LOGE(TAG, "Deck %u failed to load %s", loaded_deck, loaded_name);
        }
        s_ui_dirty = true;
    }

    int64_t now_us = esp_timer_get_time();
    if (now_us - s_last_status_request_us >= DJ_STATUS_INTERVAL_US) {
        s_last_status_request_us = now_us;
        sound_comm_dj_request_status();
    }
    uint8_t remote_playing = 0;
    uint32_t status_generation = 0;
    sound_comm_get_dj_status(&remote_playing, &status_generation);
    uint32_t progress_generation = 0;
    uint32_t current[2], total[2];
    sound_comm_get_dj_progress(current, total, &progress_generation);
    if (progress_generation != s_progress_generation) {
        s_progress_generation = progress_generation;
        memcpy(s_current_frame, current, sizeof(current));
        memcpy(s_total_frames, total, sizeof(total));
        s_ui_dirty = true;
    }
    for (uint8_t deck = 0; deck < DJ_DECKS; deck++) {
        if (s_playing[deck] &&
            !s_hold_paused[deck] &&
            now_us - s_play_started_us[deck] >= DJ_START_STATUS_GRACE_US &&
            status_generation != s_play_status_generation[deck] &&
            (remote_playing & (1U << deck)) == 0) {
            s_playing[deck] = false;
            motor_comm_set_velocity(deck, 0);
            motor_comm_set_mode(deck, s_browser_active ? MOTOR_MODE_DETENT
                                                       : MOTOR_MODE_FREE_SPIN);
            if (s_browser_active) {
                motor_comm_set_detents(deck, s_wav_count > 0 ? s_wav_count : 1);
            }
            s_ui_dirty = true;
        }
    }

    if (s_ui_dirty) {
        if (s_browser_active) refresh_browser();
        else refresh_ui();
    }
}