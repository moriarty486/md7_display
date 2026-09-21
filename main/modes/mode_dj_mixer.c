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
#define DJ_START_STATUS_GRACE_US 500000
#define DJ_SCRUB_START_GRACE_US 700000
#define DJ_STATUS_INTERVAL_US 100000
/* ── Platter-master transport ────────────────────
 * The deck's playback rate follows the disc, so the WAV position mirrors the
 * encoder at all times (Board C reports frames, which is the platter position).
 *   nominal 200 deg/s (33 1/3 RPM) = rate 1000
 *   small drag  -> rate < 1000 -> plays slower (pitch down)
 *   pushed fwd  -> rate > 1000 -> plays faster / fast-forward
 *   held still  -> speed reads 0 -> rate 0 -> audio stops, position retained
 *   spun back   -> negative rate -> plays backwards (Board C flips its read
 *                  window in RAM, so the position walks back with the disc)
 * There is no hold detection: a disc fighting the motor simply measures as
 * zero speed, and zero speed is zero playback rate. */
#define DJ_NOMINAL_DEG_S 200.0f
#define DJ_RATE_MAX_PERMILLE 2500
#define DJ_RATE_ZERO_DEG_S 5.0f     /* below this the deck is commanded to stop */
/* Hysteresis for the stop deadband: leaving the stopped state needs a
 * clearly intentional push.  Without it, a disc dragged slowly across the
 * 5 deg/s boundary toggles stop/start every poll — each stop freezes the
 * stream and each restart re-triggers the oscillator, so the audio rattles
 * between frozen and restarting (heard as corruption on slow spins). */
#define DJ_RATE_RESUME_DEG_S 15.0f
/* Response time of the platter-speed estimate.  Board B reports its own
 * shaft velocity (measured and filtered in its 1 kHz control loop) in every
 * status frame, so this only has to blend what already arrives smooth: ~1
 * sample of 10 ms updates feels like a direct drive without timestamp
 * jitter modulating the pitch.  0.0f disables smoothing entirely. */
#define DJ_VEL_FILTER_TAU_S 0.012f
#define DJ_RATE_MIN_DELTA_PM 3      /* only resend for a >= 0.3% speed change */
#define DJ_POS_SEND_INTERVAL_US 50000   /* disc-position servo period */

static sd_file_info_t s_wav_files[SD_RESP_QUEUE_MAX];
static uint8_t s_wav_count;
static bool s_list_ready;
static uint8_t s_cursor[DJ_DECKS];
static char s_loaded_name[DJ_DECKS][SD_FILENAME_MAX];
static bool s_loaded[DJ_DECKS];
static bool s_loading[DJ_DECKS];
static bool s_playing[DJ_DECKS];
static int16_t s_audio_rate_pm[DJ_DECKS];  /* last rate sent; 1000 = nominal, 0 = stopped */
static float s_platter_deg_s[DJ_DECKS];    /* filtered platter speed */
static float s_disc_accum_cdeg[DJ_DECKS];  /* platter travel not yet reported */
static int64_t s_last_pos_send_us[DJ_DECKS];
static bool s_browser_active;
static float s_last_motor_angle[DJ_DECKS];
static int64_t s_last_angle_us;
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
    s_audio_rate_pm[deck] = 0;
    sound_comm_dj_transport(deck, playing);
    if (playing) {
        motor_comm_set_dj_spin(deck, true);
        motor_comm_get_angle_f(deck, &s_last_motor_angle[deck]);
        s_play_started_us[deck] = esp_timer_get_time();
        s_last_angle_us = s_play_started_us[deck];
        s_disc_accum_cdeg[deck] = 0.0f;
        s_last_pos_send_us[deck] = 0;
        /* Start the speed estimate at nominal so the rate command is sane
         * before the filter has settled. */
        s_platter_deg_s[deck] = DJ_NOMINAL_DEG_S;
        sound_comm_dj_rate(deck, 1000);
        s_audio_rate_pm[deck] = 1000;
        sound_comm_get_dj_status(NULL, &s_play_status_generation[deck]);
    } else {
        motor_comm_set_dj_spin(deck, false);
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
    for (uint8_t deck = 0; deck < DJ_DECKS; deck++) {
        s_audio_rate_pm[deck] = 0;
        s_platter_deg_s[deck] = DJ_NOMINAL_DEG_S;
        s_disc_accum_cdeg[deck] = 0.0f;
        s_last_pos_send_us[deck] = 0;
    }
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
        motor_comm_set_dj_spin(deck, false);
        s_playing[deck] = false;
        s_audio_rate_pm[deck] = 0;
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
            motor_comm_set_dj_spin(deck, false);
            motor_comm_set_mode(deck, MOTOR_MODE_DETENT);
            motor_comm_set_detents(deck, s_wav_count > 0 ? s_wav_count : 1);
        } else if (s_playing[deck]) {
            motor_comm_set_dj_spin(deck, true);
        } else {
            motor_comm_set_dj_spin(deck, false);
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
            motor_comm_set_dj_spin(deck, false);
            motor_comm_set_mode(deck, MOTOR_MODE_DETENT);
            motor_comm_set_detents(deck, s_wav_count > 0 ? s_wav_count : 1);
        }
        synthesizer_app_show_page(PAGE_DJ_BROWSER);
        refresh_browser();
    } else {
        for (uint8_t deck = 0; deck < DJ_DECKS; deck++) {
            if (s_playing[deck]) {
                motor_comm_set_dj_spin(deck, true);
                motor_comm_get_angle_f(deck, &s_last_motor_angle[deck]);
                s_play_started_us[deck] = esp_timer_get_time();
                s_disc_accum_cdeg[deck] = 0.0f;
                s_last_pos_send_us[deck] = 0;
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
        } else if (s_playing[deck] && dt > 0.0f &&
                   now_us - s_play_started_us[deck] >= DJ_SCRUB_START_GRACE_US) {
            /* Platter-master transport.  The playback rate follows the disc,
             * so the WAV position always mirrors the encoder.  The speed comes
             * from Board B's shaft-velocity telemetry, not from differencing
             * the angles here: the angle arrives in 0.01 deg steps on a 5 ms
             * cadence while this callback polls at ~10 ms, so delta/dt beats
             * against the sampling window -- the rate wandered +-10% and
             * averaged ~5% slow, leaving the position servo to drag the
             * stream forward several times a second. */
            float inst = 0.0f;
            if (motor_comm_get_velocity_f(deck, &inst) != ESP_OK) {
                inst = delta / dt;   /* fallback: angle difference */
            }
            float alpha = (DJ_VEL_FILTER_TAU_S > 0.0f)
                        ? dt / (dt + DJ_VEL_FILTER_TAU_S)
                        : 1.0f;
            s_platter_deg_s[deck] += alpha * (inst - s_platter_deg_s[deck]);
            float v = s_platter_deg_s[deck];

            /* Signed pass-through: the disc's direction is the deck's
             * direction.  Board C plays the stream backwards for a negative
             * rate, so back-scrubbing is audible.  Sent as soon as it changes
             * by >0.3% so holding or releasing the disc is immediate. */
            float stop_deg_s = (s_audio_rate_pm[deck] == 0)
                             ? DJ_RATE_RESUME_DEG_S  /* must exceed this to start */
                             : DJ_RATE_ZERO_DEG_S;   /* once rolling, stops below this */
            long rate = (fabsf(v) < stop_deg_s)
                      ? 0
                      : lroundf(v / DJ_NOMINAL_DEG_S * 1000.0f);
            if (rate > DJ_RATE_MAX_PERMILLE) rate = DJ_RATE_MAX_PERMILLE;
            if (rate < -DJ_RATE_MAX_PERMILLE) rate = -DJ_RATE_MAX_PERMILLE;
            int16_t target_rate = (int16_t)rate;
            long change = labs((long)target_rate - (long)s_audio_rate_pm[deck]);
            if (change >= DJ_RATE_MIN_DELTA_PM) {
                sound_comm_dj_rate(deck, target_rate);
                s_audio_rate_pm[deck] = target_rate;
            }

            /* Position servo: report the platter's travel so Board C can pull
             * the audio frame position back onto the disc.  The rate above
             * supplies the pitch; this makes the *span* match, so a forward
             * turn followed by the same reverse turn retraces the file
             * instead of drifting (the rate alone loses everything the disc
             * does below the deadband, and every quantisation step). */
            s_disc_accum_cdeg[deck] += delta * 100.0f;
            if ((now_us - s_last_pos_send_us[deck]) >= DJ_POS_SEND_INTERVAL_US) {
                int32_t travel = (int32_t)lroundf(s_disc_accum_cdeg[deck]);
                if (travel != 0) {
                    sound_comm_dj_pos(deck, travel);
                    s_disc_accum_cdeg[deck] -= (float)travel;
                    s_last_pos_send_us[deck] = now_us;
                }
            }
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
        /* Only a genuine end-of-file ends the deck.  A rate-0 stop (disc
         * held, or spun back) also silences the oscillator, so the playing
         * mask alone would otherwise be mistaken for EOF and kill the spin. */
        bool at_end = s_total_frames[deck] > 0 &&
                      s_current_frame[deck] + 1 >= s_total_frames[deck];
        if (s_playing[deck] && at_end &&
            now_us - s_play_started_us[deck] >= DJ_START_STATUS_GRACE_US &&
            status_generation != s_play_status_generation[deck] &&
            (remote_playing & (1U << deck)) == 0) {
            s_playing[deck] = false;
            motor_comm_set_dj_spin(deck, false);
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