/*
 * mode_dj_mixer.c — Turntable mode (Board A)
 *
 * A single-deck digital scratch instrument in the spirit of the WOW machine:
 * one WAV on Board C's deck A, M1 is the motorised platter and M0 the ±50%
 * pitch knob.
 *
 *   M1      platter — playback rate follows the disc, so the groove can be
 *           dragged, held or spun backwards
 *   M0      pitch   — 101 absolute detents, centre detent = 0%
 *   AUX3    platter on / off       C key   mirrors AUX3
 *   AUX2    WAV browser            C#      deck stop (transport off)
 *   AUX1    next WAV               D / D#  next / previous WAV
 *                                  E       pitch → 0% (moves the knob)
 *
 * Stopping the platter leaves the deck live at rate 0: the disc is free and
 * a hand scratch still sounds, like a turntable with its motor switched off.
 * C# takes the deck fully offline for silence.
 *
 * Pitch is physical: the platter's target velocity is 200 deg/s (33 1/3 RPM)
 * scaled by the knob, and the audio rate is derived from the measured disc
 * speed exactly as before.  That keeps the platter-master invariant intact —
 * the record position still mirrors the disc at any pitch.
 */
#include "modes/mode_dj_mixer.h"
#include "comm/motor_comm.h"
#include "comm/sound_comm.h"
#include "core/cmd_protocol.h"
#include "core/synthesizer_app.h"
#include "input/piano_keyboard.h"
#include "ui/ui_dj_browser.h"
#include "ui/ui_dj_mixer.h"
#include "ui/ui_mode_nav.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <math.h>
#include <string.h>

static const char *TAG = "TURNTABLE";

#define TT_DECK                 0        /* Board C DJ deck used for audio */
#define TT_PITCH_MOTOR          0        /* M0 = pitch knob                */
#define TT_PLATTER_MOTOR        1        /* M1 = platter                   */

#define TT_PITCH_DETENTS        101
#define TT_PITCH_CENTER_NOTCH   50
#define TT_PITCH_RANGE          50
#define TT_PITCH_CENTER_CDEG \
    ((uint16_t)(((uint32_t)TT_PITCH_CENTER_NOTCH * 36000U + TT_PITCH_DETENTS / 2) \
                / TT_PITCH_DETENTS))

#define TT_START_STATUS_GRACE_US 500000
#define TT_SCRUB_START_GRACE_US  700000
#define TT_STATUS_INTERVAL_US    100000
#define TT_PITCH_SNAP_US         1200000
#define TT_PITCH_SNAP_RESEND_US  150000
/* Entering through the Fn menu leaves M0 parked on the old mode's angle;
 * wait for the nav restore to finish before claiming it back. */
#define TT_PITCH_NAV_SETTLE_US   900000
#define TT_UI_INTERVAL_US        33333   /* ~30 fps platter/progress       */
/* Smallest platter movement worth a repaint.  Measured against the angle last
 * PAINTED (not the per-frame delta) so a slow hand drag accumulates instead
 * of never crossing the threshold: Board B reports ~50 Hz, so a 0.2°/frame
 * gate silently demanded >10 °/s and the needle sat still below that. */
#define TT_UI_MIN_DEG            0.05f

/* Platter-master transport (unchanged from the DJ mixer):
 *   nominal 200 deg/s (33 1/3 RPM) = rate 1000
 *   rate = measured disc speed / nominal * 1000
 * so the disc's direction and speed are the deck's direction and speed. */
#define TT_NOMINAL_DEG_S         200.0f
#define TT_RATE_MAX_PM           2500
#define TT_RATE_ZERO_DEG_S       5.0f
#define TT_RATE_RESUME_DEG_S     15.0f
#define TT_VEL_FILTER_TAU_S      0.012f
#define TT_RATE_MIN_DELTA_PM     3
#define TT_POS_SEND_INTERVAL_US  50000

/* ── State ─────────────────────────────────────── */
static sd_file_info_t s_files[SD_RESP_QUEUE_MAX];
static uint8_t s_file_count;
static bool s_list_ready;
static uint8_t s_cursor;
static char s_loaded_name[SD_FILENAME_MAX];
static bool s_loaded;
static bool s_loading;
static bool s_autoplay;
static bool s_playing;          /* platter motor driven                 */
static bool s_transport_on;     /* deck stream live (rate 0 = scratch)  */
static bool s_at_end;
static bool s_browser_active;
static bool s_active;

static int8_t s_pitch_pct;
static bool s_pitch_snap_pending;
static int64_t s_pitch_snap_start_us;
static int64_t s_pitch_snap_last_send_us;
static bool s_pitch_center_pending;   /* centre once the nav restore ends */
static int64_t s_pitch_center_at_us;
static bool s_nav_was_active;

static int16_t s_audio_rate_pm;      /* last rate sent; 0 = stopped         */
static float s_platter_deg_s;        /* filtered platter speed              */
static float s_disc_accum_cdeg;      /* platter travel not yet reported     */
static int64_t s_last_pos_send_us;
static float s_last_platter_angle;
static float s_platter_angle;        /* live M1 angle for the UI            */
static int64_t s_last_angle_us;

static int64_t s_play_started_us;
static uint32_t s_play_status_generation;
static uint32_t s_current_frame;
static uint32_t s_total_frames;
static uint32_t s_sample_rate;      /* Hz, from Board C (0 = unknown)      */
static uint32_t s_progress_generation;
static int64_t s_last_status_request_us;
static int64_t s_last_ui_us;
static float s_ui_angle;             /* platter angle last pushed to the UI */
static int64_t s_platter_retarget_us;   /* pitched target after spin-up  */
static bool s_ui_dirty;

static void load_selected(bool autoplay);

static float pitch_factor(void)
{
    return (100.0f + (float)s_pitch_pct) / 100.0f;
}

static float platter_target_deg_s(void)
{
    return TT_NOMINAL_DEG_S * pitch_factor();
}

/* M1 velocity command: signed centidegrees per second. */
static int16_t platter_target_cdeg_s(void)
{
    return (int16_t)lroundf(platter_target_deg_s() * 100.0f);
}

static int8_t notch_to_pitch(uint8_t notch)
{
    int pct = (int)(notch % TT_PITCH_DETENTS) - TT_PITCH_CENTER_NOTCH;
    if (pct < -TT_PITCH_RANGE) pct = -TT_PITCH_RANGE;
    if (pct > TT_PITCH_RANGE) pct = TT_PITCH_RANGE;
    return (int8_t)pct;
}

static void apply_platter_drive(void)
{
    if (!s_playing || s_browser_active) return;
    s_platter_retarget_us = 0;
    motor_comm_set_velocity(TT_PLATTER_MOTOR, platter_target_cdeg_s());
}

/* Board B precharges its velocity loop for the nominal 33 1/3 RPM target, so
 * the disc reaches speed in about a second only at that exact command.
 * Start there and let the pitched target take over once the disc is rolling:
 * the audio then pitches up/down like a real platter instead of crawling
 * from rest at an off-nominal speed. */
static void start_platter_spin(int64_t now_us)
{
    /* Re-assert the drive law before the velocity: the platter can be left in
     * another mode (self-test open-loop drive, a Board B reboot) and a
     * velocity command alone does not bring the driver back. */
    motor_comm_set_mode(TT_PLATTER_MOTOR, MOTOR_MODE_FREE_SPIN);
    motor_comm_set_velocity(TT_PLATTER_MOTOR,
                            (int16_t)lroundf(TT_NOMINAL_DEG_S * 100.0f));
    s_platter_retarget_us = s_pitch_pct != 0 ? now_us + 400000 : 0;
}

/* ── UI ────────────────────────────────────────── */
static void refresh_ui(void)
{
    const char *name = "NO WAV";
    if (s_loading) {
        name = s_loaded_name[0] ? s_loaded_name : "LOADING";
    } else if (s_loaded) {
        name = s_loaded_name;
    } else if (s_file_count > 0) {
        name = s_files[s_cursor].name;
    } else if (s_list_ready) {
        name = "NO WAV FILES";
    } else {
        name = "SCANNING SD...";
    }

    dj_mixer_view_t view = {
        .file = name,
        .list_ready = s_list_ready,
        .is_loaded = s_loaded,
        .is_loading = s_loading,
        .is_playing = s_playing,
        .transport_on = s_transport_on,
        .at_end = s_at_end,
        .file_count = s_file_count,
        .cursor = s_cursor,
        .pitch_pct = s_pitch_pct,
        .platter_deg = s_platter_angle,
        .current_frame = s_current_frame,
        .total_frames = s_total_frames,
        .sample_rate = s_sample_rate,
    };
    dj_mixer_page_update(&view);
    s_ui_dirty = false;
}

static void refresh_browser(void)
{
    int first = 0;
    if ((int)s_file_count > DJ_BROWSER_ROWS) {
        first = (int)s_cursor - DJ_BROWSER_ROWS / 2;
        if (first < 0) first = 0;
        if (first > (int)s_file_count - DJ_BROWSER_ROWS) {
            first = (int)s_file_count - DJ_BROWSER_ROWS;
        }
    }

    dj_browser_view_t view = { 0 };
    for (int i = 0; i < DJ_BROWSER_ROWS; i++) {
        int index = first + i;
        view.rows[i] = index < (int)s_file_count ? s_files[index].name : "";
    }
    view.cursor_row = (uint8_t)((int)s_cursor - first);
    view.loaded_row = -1;
    if (s_loaded && !s_loading) {
        for (int i = 0; i < DJ_BROWSER_ROWS; i++) {
            int index = first + i;
            if (index < (int)s_file_count &&
                strcmp(s_files[index].name, s_loaded_name) == 0) {
                view.loaded_row = (int8_t)i;
                break;
            }
        }
    }
    view.count = s_file_count;
    view.loading = s_loading;
    view.loaded = s_loaded && !s_loading && s_file_count > 0 &&
                  strcmp(s_files[s_cursor].name, s_loaded_name) == 0;
    dj_browser_page_update(&view);
    s_ui_dirty = false;
}

/* ── Transport ─────────────────────────────────── */
/* Stop the motor but keep the deck stream live at rate 0: the platter is
 * then free and a hand scratch still makes sound, exactly like a turntable
 * with its motor switched off. */
static void stop_platter(void)
{
    if (!s_playing) return;
    s_playing = false;
    s_audio_rate_pm = 0;
    s_platter_retarget_us = 0;
    sound_comm_dj_rate(TT_DECK, 0);
    motor_comm_set_velocity(TT_PLATTER_MOTOR, 0);
    motor_comm_set_mode(TT_PLATTER_MOTOR, MOTOR_MODE_FREE_SPIN);
    s_ui_dirty = true;
    ESP_LOGI(TAG, "Platter stop @ frame %lu/%lu (deck live)",
             (unsigned long)s_current_frame, (unsigned long)s_total_frames);
}

/* Take the deck fully offline (mode exit, file change, browser, EOF). */
static void stop_transport(void)
{
    if (s_playing) stop_platter();
    if (s_transport_on) {
        sound_comm_dj_transport(TT_DECK, false);
        s_transport_on = false;
    }
    s_platter_retarget_us = 0;
    s_ui_dirty = true;
}

static void start_playback(void)
{
    if (!s_active || s_playing || s_loading || !s_loaded) return;

    int64_t now_us = esp_timer_get_time();
    s_playing = true;
    s_audio_rate_pm = 1000;
    /* The spin-up starts at nominal even when pitched; seed the speed
     * estimate there so the filtered rate joins the real disc smoothly. */
    s_platter_deg_s = TT_NOMINAL_DEG_S;
    motor_comm_get_angle_f(TT_PLATTER_MOTOR, &s_last_platter_angle);
    s_last_angle_us = now_us;
    s_play_started_us = now_us;
    s_disc_accum_cdeg = 0.0f;
    s_last_pos_send_us = 0;

    if (!s_transport_on) {
        sound_comm_dj_transport(TT_DECK, true);
        s_transport_on = true;
    }
    sound_comm_dj_rate(TT_DECK, s_audio_rate_pm);
    start_platter_spin(now_us);
    sound_comm_get_dj_status(NULL, &s_play_status_generation);
    s_ui_dirty = true;
    ESP_LOGI(TAG, "Play %s @ %+d%%", s_loaded_name, (int)s_pitch_pct);
}

static void reload_loaded(void)
{
    if (!s_loaded_name[0]) return;
    stop_transport();
    s_loaded = false;
    s_loading = true;
    s_autoplay = true;
    s_at_end = false;
    s_current_frame = 0;
    s_total_frames = 0;
    s_sample_rate = 0;
    sound_comm_dj_load(TT_DECK, s_loaded_name);
    s_ui_dirty = true;
}

static void load_selected(bool autoplay)
{
    if (s_file_count == 0) {
        sound_comm_sd_request_list(NULL);
        return;
    }
    if (s_loading) return;          /* one load in flight at a time */
    stop_transport();
    strncpy(s_loaded_name, s_files[s_cursor].name, SD_FILENAME_MAX - 1);
    s_loaded_name[SD_FILENAME_MAX - 1] = '\0';
    s_loaded = false;
    s_loading = true;
    s_autoplay = autoplay;
    s_at_end = false;
    s_current_frame = 0;
    s_total_frames = 0;
    s_sample_rate = 0;
    sound_comm_dj_load(TT_DECK, s_loaded_name);
    ESP_LOGI(TAG, "Load %s (autoplay=%d)", s_loaded_name, (int)autoplay);
    s_ui_dirty = true;
}

static void play_pause(void)
{
    if (s_playing) {
        stop_platter();
        return;
    }
    if (s_loading) return;
    if (!s_loaded) {
        if (s_file_count > 0) load_selected(true);
        else sound_comm_sd_request_list(NULL);
        return;
    }
    if (s_at_end) {
        reload_loaded();
        return;
    }
    start_playback();
}

static void cursor_step(int dir)
{
    if (s_file_count == 0) {
        sound_comm_sd_request_list(NULL);
        return;
    }
    int cursor = (int)s_cursor + dir;
    while (cursor < 0) cursor += s_file_count;
    while (cursor >= (int)s_file_count) cursor -= s_file_count;
    s_cursor = (uint8_t)cursor;
    s_ui_dirty = true;
}

static void step_file(int dir)
{
    if (s_file_count == 0) {
        sound_comm_sd_request_list(NULL);
        return;
    }
    if (s_loading) return;
    bool was_playing = s_playing;
    cursor_step(dir);
    load_selected(was_playing);
}

/* ── Pitch ─────────────────────────────────────── */
static void begin_pitch_snap(void)
{
    s_pitch_center_pending = false;
    s_pitch_center_at_us = 0;
    s_pitch_pct = 0;
    s_pitch_snap_pending = true;
    s_pitch_snap_start_us = esp_timer_get_time();
    s_pitch_snap_last_send_us = 0;
    if (s_playing) apply_platter_drive();
    s_ui_dirty = true;
}

static void pitch_snap_poll(int64_t now_us)
{
    if (!s_pitch_snap_pending || !s_active) return;

    if (mode_nav_is_active()) {
        /* Fn nav owns M0 — drop the move rather than fight the overlay. */
        s_pitch_snap_pending = false;
        return;
    }

    if (now_us - s_pitch_snap_start_us >= TT_PITCH_SNAP_US) {
        motor_comm_set_mode(TT_PITCH_MOTOR, MOTOR_MODE_DETENT);
        motor_comm_set_detents(TT_PITCH_MOTOR, TT_PITCH_DETENTS);
        s_pitch_snap_pending = false;
        s_ui_dirty = true;
        return;
    }

    if (s_pitch_snap_last_send_us == 0 ||
        now_us - s_pitch_snap_last_send_us >= TT_PITCH_SNAP_RESEND_US) {
        s_pitch_snap_last_send_us = now_us;
        motor_comm_set_angle(TT_PITCH_MOTOR, TT_PITCH_CENTER_CDEG);
    }
}

/* ── WAV browser ───────────────────────────────── */
static void browser_open(void)
{
    if (!s_active || s_browser_active) return;
    stop_transport();
    s_browser_active = true;
    motor_comm_set_velocity(TT_PLATTER_MOTOR, 0);
    motor_comm_set_mode(TT_PLATTER_MOTOR, MOTOR_MODE_DETENT);
    motor_comm_set_detents(TT_PLATTER_MOTOR,
                           s_file_count > 0 ? s_file_count : 1);
    /* The knob is the absolute selector: start the highlight on whatever
     * detent the platter is parked on so it does not jump on the first
     * status frame. */
    if (s_file_count > 0) {
        float deg = 0.0f;
        if (motor_comm_get_angle_f(TT_PLATTER_MOTOR, &deg) == ESP_OK) {
            uint32_t notch = (uint32_t)lroundf(deg * s_file_count / 360.0f) %
                             s_file_count;
            s_cursor = (uint8_t)notch;
        }
    }
    synthesizer_app_show_page(PAGE_DJ_BROWSER);
    refresh_browser();
    ESP_LOGI(TAG, "Browser open (%u files)", (unsigned)s_file_count);
}

static void browser_close(void)
{
    if (!s_browser_active) return;
    s_browser_active = false;
    motor_comm_set_velocity(TT_PLATTER_MOTOR, 0);
    motor_comm_set_mode(TT_PLATTER_MOTOR, MOTOR_MODE_FREE_SPIN);
    synthesizer_app_show_page(PAGE_DJ_MIXER);
    refresh_ui();
}

static void browser_load_and_play(void)
{
    if (s_file_count == 0) {
        sound_comm_sd_request_list(NULL);
        return;
    }
    load_selected(true);
    s_browser_active = false;
    motor_comm_set_velocity(TT_PLATTER_MOTOR, 0);
    motor_comm_set_mode(TT_PLATTER_MOTOR, MOTOR_MODE_FREE_SPIN);
    synthesizer_app_show_page(PAGE_DJ_MIXER);
    refresh_ui();
}

/* ── Mode lifecycle ────────────────────────────── */
void dj_mode_enter(void)
{
    sound_comm_sd_discard_responses();
    s_active = true;
    s_file_count = 0;
    s_list_ready = false;
    s_cursor = 0;
    s_loaded_name[0] = '\0';
    s_loaded = false;
    s_loading = false;
    s_autoplay = false;
    s_playing = false;
    s_transport_on = false;
    s_at_end = false;
    s_browser_active = false;
    s_pitch_snap_pending = false;
    s_pitch_center_pending = false;
    s_pitch_center_at_us = 0;
    s_audio_rate_pm = 0;
    s_platter_retarget_us = 0;
    s_platter_deg_s = TT_NOMINAL_DEG_S;
    s_disc_accum_cdeg = 0.0f;
    s_last_pos_send_us = 0;
    s_last_angle_us = 0;
    s_last_ui_us = 0;
    s_ui_angle = 0.0f;
    s_current_frame = 0;
    s_total_frames = 0;
    s_sample_rate = 0;
    s_progress_generation = 0;
    s_last_status_request_us = 0;
    s_ui_dirty = true;

    /* Keys are transport/file controls here — never send the note bitmask
     * to Board C (the keyboard scanner fires it in parallel with the
     * per-key callback). */
    piano_keyboard_set_bitmask_sender(NULL);

    s_platter_angle = 0.0f;
    s_last_platter_angle = 0.0f;
    motor_comm_get_angle_f(TT_PLATTER_MOTOR, &s_last_platter_angle);
    s_platter_angle = s_last_platter_angle;
    s_ui_angle = s_platter_angle;

    /* M0 is an absolute 101-detent knob, but the same disc is a menu wheel
     * in every other mode — including Settings, which parks it at 0°.  Start
     * the turntable at 0% and let the knob re-centre (E does the same). */
    s_pitch_pct = 0;
    motor_comm_set_mode(TT_PITCH_MOTOR, MOTOR_MODE_DETENT);
    motor_comm_set_detents(TT_PITCH_MOTOR, TT_PITCH_DETENTS);
    motor_comm_set_velocity(TT_PLATTER_MOTOR, 0);
    motor_comm_set_mode(TT_PLATTER_MOTOR, MOTOR_MODE_FREE_SPIN);

    /* Single deck: hard-left crossfader, full master, flat EQ. */
    sound_comm_dj_mix(DJ_MIX_CROSSFADER, 0);
    sound_comm_dj_mix(DJ_MIX_MASTER, 100);
    sound_comm_dj_mix(DJ_MIX_EQ_TILT, 50);

    sound_comm_sd_request_list(NULL);
    refresh_ui();

    s_nav_was_active = mode_nav_is_active();
    if (s_nav_was_active) {
        /* Set crossfader etc. above; the angle restore runs after us. */
        s_pitch_center_pending = true;
        s_pitch_center_at_us = 0;
    } else {
        begin_pitch_snap();
    }
}

void dj_mode_exit(void)
{
    stop_transport();
    motor_comm_set_velocity(TT_PLATTER_MOTOR, 0);
    motor_comm_set_mode(TT_PLATTER_MOTOR, MOTOR_MODE_FREE_SPIN);
    s_playing = false;
    s_autoplay = false;
    s_loading = false;
    s_browser_active = false;
    s_pitch_snap_pending = false;
    s_pitch_center_pending = false;
    s_active = false;
    sound_comm_dj_mix(DJ_MIX_EQ_TILT, 50);
}

void dj_mode_restore_motors(void)
{
    if (!s_active) return;

    motor_comm_set_mode(TT_PITCH_MOTOR, MOTOR_MODE_DETENT);
    motor_comm_set_detents(TT_PITCH_MOTOR, TT_PITCH_DETENTS);

    /* The overlay may have used M1 as a menu/volume knob.  Re-baseline the
     * platter angle for every state so the next angle frame cannot turn that
     * rotation into a position-servo seek. */
    int64_t now_us = esp_timer_get_time();
    motor_comm_get_angle_f(TT_PLATTER_MOTOR, &s_last_platter_angle);
    s_ui_angle = s_last_platter_angle;
    s_last_angle_us = 0;              /* swallow the first frame */
    s_disc_accum_cdeg = 0.0f;
    s_last_pos_send_us = 0;

    if (s_browser_active) {
        motor_comm_set_velocity(TT_PLATTER_MOTOR, 0);
        motor_comm_set_mode(TT_PLATTER_MOTOR, MOTOR_MODE_DETENT);
        motor_comm_set_detents(TT_PLATTER_MOTOR,
                               s_file_count > 0 ? s_file_count : 1);
    } else if (s_playing) {
        s_play_started_us = now_us;      /* fresh scrub grace after overlay */
        s_platter_deg_s = TT_NOMINAL_DEG_S;
        s_audio_rate_pm = 1000;
        sound_comm_dj_rate(TT_DECK, s_audio_rate_pm);
        start_platter_spin(now_us);
    } else {
        motor_comm_set_velocity(TT_PLATTER_MOTOR, 0);
        motor_comm_set_mode(TT_PLATTER_MOTOR, MOTOR_MODE_FREE_SPIN);
    }
    s_ui_dirty = true;
}

/* ── Input ─────────────────────────────────────── */
/* AUX1 = next WAV (also steps the file cursor in the browser). */
void dj_mode_handle_aux1(void)
{
    if (!s_active) return;
    if (s_browser_active) {
        cursor_step(+1);
        refresh_browser();
        return;
    }
    step_file(+1);
    if (!mode_nav_is_active()) refresh_ui();
}

void dj_mode_handle_aux2(void)
{
    if (!s_active) return;
    if (s_browser_active) browser_close();
    else browser_open();
}

/* AUX3 = play / stop (loads and plays the highlighted file in the browser). */
void dj_mode_handle_aux3(void)
{
    if (!s_active) return;
    if (s_browser_active) {
        browser_load_and_play();
        return;
    }
    play_pause();
    if (!mode_nav_is_active()) refresh_ui();
}

bool dj_led_browser_active(void) { return s_active && s_browser_active; }
bool dj_led_playing(void)        { return s_active && s_playing; }

void dj_mode_handle_key(uint8_t note, bool on)
{
    if (!s_active || !on) return;
    switch (note) {
    case 60:    /* C  play / stop */
    case 72:    /* C-high mirrors it */
        if (s_browser_active) browser_load_and_play();
        else play_pause();
        break;
    case 61:    /* C# deck stop / back out of the browser */
        if (s_browser_active) browser_close();
        else stop_transport();
        break;
    case 62:    /* D  next WAV */
        if (s_browser_active) cursor_step(+1);
        else step_file(+1);
        break;
    case 63:    /* D# previous WAV */
        if (s_browser_active) cursor_step(-1);
        else step_file(-1);
        break;
    case 64:    /* E  pitch back to 0% */
        begin_pitch_snap();
        break;
    default:
        return;
    }
    if (!mode_nav_is_active()) {
        if (s_browser_active) refresh_browser();
        else refresh_ui();
    }
}

void dj_mode_handle_notches(uint8_t m0_notch, uint8_t m1_notch)
{
    if (!s_active) return;

    if (!s_pitch_snap_pending) {
        int8_t pitch = notch_to_pitch(m0_notch);
        if (pitch != s_pitch_pct) {
            s_pitch_pct = pitch;
            if (s_playing) apply_platter_drive();
            if (!s_browser_active) s_ui_dirty = true;
        }
    }

    if (s_browser_active && s_file_count > 0) {
        uint8_t cursor = (uint8_t)(m1_notch % s_file_count);
        if (cursor != s_cursor) {
            s_cursor = cursor;
            s_ui_dirty = true;
        }
    }
}

void dj_mode_update_angles(float m0_deg, float m1_deg, int8_t octave)
{
    (void)m0_deg;
    (void)octave;
    if (!s_active) return;

    int64_t now_us = esp_timer_get_time();
    float dt = s_last_angle_us > 0
             ? (float)(now_us - s_last_angle_us) / 1000000.0f : 0.0f;
    float delta = m1_deg - s_last_platter_angle;
    if (delta > 180.0f) delta -= 360.0f;
    if (delta < -180.0f) delta += 360.0f;
    /* A jump this large in one 10-20 ms frame is a stale baseline (overlay
     * returned, Board B reconnected), never a hand scratch — re-seed it
     * instead of servoing the audio by the artefact.  The bound has to grow
     * with the disc speed: at +50 % pitch the disc covers the fixed 45 deg in
     * 150 ms, so one late report would look stale, drop the update, and the
     * stream would then have to be yanked back by a seek. */
    float jump_limit = 3.0f * fabsf(s_platter_deg_s) * dt;
    if (jump_limit < 45.0f) jump_limit = 45.0f;
    if (jump_limit > 180.0f) jump_limit = 180.0f;
    bool discontinuity = fabsf(delta) > jump_limit;

    if (s_transport_on && !s_browser_active && !discontinuity && dt > 0.0f &&
        (!s_playing ||
         now_us - s_play_started_us >= TT_SCRUB_START_GRACE_US)) {
        /* Platter-master transport: the audio rate follows the measured
         * disc speed, so pitch, drag, hold and back-spin are all just what
         * the disc is doing.  Velocity comes from Board B's filtered shaft
         * telemetry; the angle difference is only the fallback. */
        float inst = 0.0f;
        if (motor_comm_get_velocity_f(TT_PLATTER_MOTOR, &inst) != ESP_OK) {
            inst = delta / dt;
        }
        float alpha = (TT_VEL_FILTER_TAU_S > 0.0f)
                    ? dt / (dt + TT_VEL_FILTER_TAU_S) : 1.0f;
        s_platter_deg_s += alpha * (inst - s_platter_deg_s);
        float velocity = s_platter_deg_s;

        float stop_deg_s = (s_audio_rate_pm == 0)
                         ? TT_RATE_RESUME_DEG_S : TT_RATE_ZERO_DEG_S;
        long rate = (fabsf(velocity) < stop_deg_s)
                  ? 0
                  : lroundf(velocity / TT_NOMINAL_DEG_S * 1000.0f);
        if (rate > TT_RATE_MAX_PM) rate = TT_RATE_MAX_PM;
        if (rate < -TT_RATE_MAX_PM) rate = -TT_RATE_MAX_PM;
        int16_t target_rate = (int16_t)rate;
        long change = labs((long)target_rate - (long)s_audio_rate_pm);
        if (change >= TT_RATE_MIN_DELTA_PM) {
            sound_comm_dj_rate(TT_DECK, target_rate);
            s_audio_rate_pm = target_rate;
        }

        /* Position servo: report the platter's actual travel so Board C
         * retraces the same span of the file in both directions. */
        s_disc_accum_cdeg += delta * 100.0f;
        if ((now_us - s_last_pos_send_us) >= TT_POS_SEND_INTERVAL_US) {
            int32_t travel = (int32_t)lroundf(s_disc_accum_cdeg);
            if (travel != 0) {
                sound_comm_dj_pos(TT_DECK, travel);
                s_disc_accum_cdeg -= (float)travel;
                s_last_pos_send_us = now_us;
            }
        }
    }

    s_platter_angle = m1_deg;
    s_last_platter_angle = m1_deg;
    s_last_angle_us = now_us;

    if (!s_browser_active && !mode_nav_is_active() &&
        (now_us - s_last_ui_us) >= TT_UI_INTERVAL_US) {
        float moved = m1_deg - s_ui_angle;
        if (moved > 180.0f) moved -= 360.0f;
        if (moved < -180.0f) moved += 360.0f;
        if (fabsf(moved) >= TT_UI_MIN_DEG) {
            s_last_ui_us = now_us;
            s_ui_angle = m1_deg;
            refresh_ui();
        }
    }
}

void dj_mode_poll(void)
{
    if (!s_active) return;

    int64_t now_us = esp_timer_get_time();
    bool nav_active = mode_nav_is_active();
    if (nav_active) {
        if (s_pitch_snap_pending) {
            /* Interrupted mid-centre: re-arm once the overlay is gone. */
            s_pitch_center_pending = true;
        }
        s_pitch_snap_pending = false;
        s_nav_was_active = true;
    } else {
        if (s_nav_was_active) {
            s_nav_was_active = false;
            if (s_pitch_center_pending) {
                s_pitch_center_at_us = now_us + TT_PITCH_NAV_SETTLE_US;
            }
        }
        if (s_pitch_center_pending && s_pitch_center_at_us != 0 &&
            now_us >= s_pitch_center_at_us) {
            s_pitch_center_pending = false;
            s_pitch_center_at_us = 0;
            begin_pitch_snap();
        }
        pitch_snap_poll(now_us);
    }

    int count = 0;
    uint8_t loaded_deck = 0xFF;
    char loaded_name[SD_FILENAME_MAX] = {0};
    bool loaded_ok = false;
    bool had_response = sound_comm_poll_sd_response(
        s_files, SD_RESP_QUEUE_MAX, &count,
        &loaded_deck, loaded_name, sizeof(loaded_name), &loaded_ok,
        NULL, NULL, NULL, NULL, NULL);

    if (had_response && loaded_deck == 0xFF) {
        s_file_count = 0;
        for (int index = 0; index < count && s_file_count < SD_RESP_QUEUE_MAX;
             index++) {
            if (s_files[index].flags & 0x01) {
                if (s_file_count != index) {
                    s_files[s_file_count] = s_files[index];
                }
                s_file_count++;
            }
        }
        for (uint8_t left = 0; left < s_file_count; left++) {
            for (uint8_t right = left + 1; right < s_file_count; right++) {
                if (strcasecmp(s_files[left].name, s_files[right].name) > 0) {
                    sd_file_info_t swap = s_files[left];
                    s_files[left] = s_files[right];
                    s_files[right] = swap;
                }
            }
        }
        s_list_ready = true;
        if (s_cursor >= s_file_count) s_cursor = 0;
        if (s_browser_active && !nav_active) {
            motor_comm_set_detents(TT_PLATTER_MOTOR,
                                   s_file_count > 0 ? s_file_count : 1);
        }
        ESP_LOGI(TAG, "SD list: %u WAV files", (unsigned)s_file_count);
        s_ui_dirty = true;
    }

    if (had_response && loaded_deck == TT_DECK) {
        s_loading = false;
        if (loaded_ok) {
            strncpy(s_loaded_name, loaded_name, SD_FILENAME_MAX - 1);
            s_loaded_name[SD_FILENAME_MAX - 1] = '\0';
            s_loaded = true;
            s_current_frame = 0;
            s_total_frames = 0;
            s_sample_rate = 0;
            s_at_end = false;
            ESP_LOGI(TAG, "Loaded %s", s_loaded_name);
            /* Under the Fn overlay the app owns both motors — leave the
             * autoplay armed and let the deferred start below run once the
             * overlay is gone. */
            if (s_autoplay && !nav_active) {
                s_autoplay = false;
                if (s_browser_active) {
                    s_browser_active = false;
                    motor_comm_set_mode(TT_PLATTER_MOTOR,
                                        MOTOR_MODE_FREE_SPIN);
                    synthesizer_app_show_page(PAGE_DJ_MIXER);
                }
                start_playback();
            }
        } else {
            s_loaded = false;
            s_loaded_name[0] = '\0';
            s_autoplay = false;
            ESP_LOGE(TAG, "Failed to load %s", loaded_name);
        }
        s_ui_dirty = true;
    }

    if (!nav_active && s_autoplay && s_loaded && !s_loading) {
        s_autoplay = false;
        if (s_browser_active) {
            s_browser_active = false;
            motor_comm_set_mode(TT_PLATTER_MOTOR, MOTOR_MODE_FREE_SPIN);
            synthesizer_app_show_page(PAGE_DJ_MIXER);
        }
        start_playback();
    }

    if (!nav_active && s_playing && s_platter_retarget_us &&
        now_us >= s_platter_retarget_us) {
        s_platter_retarget_us = 0;
        motor_comm_set_velocity(TT_PLATTER_MOTOR, platter_target_cdeg_s());
    }

    if (now_us - s_last_status_request_us >= TT_STATUS_INTERVAL_US) {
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
        uint32_t rate = sound_comm_get_dj_sample_rate(TT_DECK);
        if (current[TT_DECK] != s_current_frame ||
            total[TT_DECK] != s_total_frames || rate != s_sample_rate) {
            s_current_frame = current[TT_DECK];
            s_total_frames = total[TT_DECK];
            s_sample_rate = rate;
            s_ui_dirty = true;
        }
    }

    /* End of file: the deck silences itself at the end of the sample.  Only
     * a genuine EOF stops the transport — a rate-0 stop (disc held) also
     * silences it, and that must not be mistaken for the end. */
    bool at_end = s_total_frames > 0 &&
                  s_current_frame + 1 >= s_total_frames;
    if (!nav_active && s_playing && at_end &&
        now_us - s_play_started_us >= TT_START_STATUS_GRACE_US &&
        status_generation != s_play_status_generation &&
        (remote_playing & (1U << TT_DECK)) == 0) {
        s_at_end = true;
        stop_transport();
        ESP_LOGI(TAG, "End of file");
    }

    if (s_ui_dirty && !nav_active) {
        if (s_browser_active) refresh_browser();
        else refresh_ui();
    }
}
