/*
 * mode_dj_mixer.c — Turntable mode (Board A)
 *
 * A single-deck digital scratch instrument in the spirit of the WOW machine:
 * one WAV or MP3 on Board C's deck A, M1 is the motorised platter and M0 the
 * ±50% pitch knob.
 *
 *   M1      platter — playback rate follows the disc, so the groove can be
 *           dragged, held or spun backwards
 *   M0      pitch   — 101 absolute detents, centre detent = 0%; while the
 *           track browser is open M0 is the file selector (one detent per
 *           file) and M1 is parked
 *   AUX3    platter on / off       C key   mirrors AUX3
 *   AUX2    track browser          C#      deck stop (transport off)
 *   AUX1    next track             D / D#  next / previous track
 *                                  E       pitch → 0% (moves the knob)
 *
 * Stopping the platter leaves the deck live at rate 0: the disc is free and
 * a hand scratch still sounds, like a turntable with its motor switched off.
 * C# takes the deck fully offline for silence.
 *
 * Background playback: leaving the page while a WAV record is playing hands
 * the deck over free-running at the current pitch instead of stopping it, so
 * Free Play, the Looper or any other mode can be played over the record.
 * MP3 tracks stop when the page is left (no background playback).  Coming
 * back re-attaches the platter after re-latching Board C's disc mapping
 * (CMD_DJ_REANCHOR).  Beat & Sampler stops it, because it loads WAVs into the
 * same SD presets the deck streams from.
 *
 * Pitch is physical: the platter's target velocity is 200 deg/s (33 1/3 RPM)
 * scaled by the knob, and the audio rate is derived from the measured disc
 * speed exactly as before.  That keeps the platter-master invariant intact —
 * the record position still mirrors the disc at any pitch.
 */
#include "modes/mode_dj_mixer.h"
#include "comm/motor_comm.h"
#include "comm/sound_comm.h"
#include "md7_protocol.h"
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

#define TT_START_STATUS_GRACE_US 500000
#define TT_SCRUB_START_GRACE_US  700000
#define TT_STATUS_INTERVAL_US    100000
#define TT_PITCH_SNAP_US         1200000
#define TT_PITCH_SNAP_RESEND_US  150000
/* Entering through the Fn menu leaves M0 parked on the old mode's angle;
 * wait for the nav restore to finish before claiming it back. */
#define TT_PITCH_NAV_SETTLE_US   900000
/* Platter repaint gate.  The app poll task ticks every 10 ms, so anything
 * larger than that quantises up to the next tick — 33333 used to land on
 * 40 ms, which is the lag felt on the needle.  Keep it just under the tick
 * so every tick repaints. */
#define TT_UI_INTERVAL_US         9000
/* Smallest platter movement worth a repaint.  Measured against the angle last
 * PAINTED (not the per-frame delta) so a slow hand drag accumulates instead
 * of never crossing the threshold: Board B reports ~50 Hz, so a 0.2°/frame
 * gate silently demanded >10 °/s and the needle sat still below that. */
#define TT_UI_MIN_DEG            0.05f

/* Platter drive target: nominal 200 deg/s (33 1/3 RPM) x the pitch knob. */
#define TT_NOMINAL_DEG_S         200.0f
/* Free-running (background) rate ceiling; mirrors Board C's clamp. */
#define TT_RATE_MAX_PM           3000

/* ── Fast shaft relay (CMD_SHAFT_TELEMETRY → CMD_DJ_SHAFT) ────────
 * Board B sends absolute angle + rate every 2 ms; this path forwards the M1
 * values to Board C unchanged while the platter is in control of the deck.
 * Board C turns them into rate and file travel (velocity blend, deg/s →
 * permille, stop dwell/crawl, direction, position servo) — A only decides
 * WHEN the platter owns the deck, which depends on UI/motor state it alone
 * knows (browser, nav overlay, spin-up grace).  Absolute values, so a lost
 * frame costs one 2 ms sample instead of offsetting the disc→file mapping. */
#define TT_FAST_STALE_US       200000   /* no fast frame → fall back to legacy */

/* ── State ─────────────────────────────────────── */
static sd_file_info_t *s_files;  /* SD_RESP_QUEUE_MAX entries, PSRAM */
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
static uint16_t s_pitch_snap_cdeg;    /* detent angle the snap drives M0 to  */
static int64_t s_pitch_snap_start_us;
static int64_t s_pitch_snap_last_send_us;
static bool s_pitch_center_pending;   /* centre once the nav restore ends */
static int64_t s_pitch_center_at_us;
static bool s_nav_was_active;

/* Background playback: the deck keeps streaming after the page is left, at
 * the current pitch, with the platter released.  Free Play / Looper (and any
 * other mode) then plays over the record instead of cutting it.  Cleared when
 * the page is re-opened (it re-attaches) or when the user stops the deck. */
static bool s_bg_play;

static float s_last_platter_angle;
static float s_platter_angle;        /* live M1 angle for the UI            */
static void dj_fast_shaft(uint8_t motor, float angle_deg, float rate_deg_s);

static int64_t s_relay_seen_us;      /* last fast frame from Board B        */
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

static bool filename_is_mp3(const char *filename)
{
    if (!filename) return false;
    size_t len = strlen(filename);
    if (len < 4) return false;
    const char *ext = filename + len - 4;
    return ext[0] == '.' &&
           (ext[1] == 'm' || ext[1] == 'M') &&
           (ext[2] == 'p' || ext[2] == 'P') &&
           ext[3] == '3';
}

static float platter_target_deg_s(void)
{
    return TT_NOMINAL_DEG_S * pitch_factor();
}

/* Rate for a free-running deck (background playback, page left): the pitch
 * factor applied to 1.0x, clamped to the same ceiling Board C uses.  Never 0,
 * so the transport stays up. */
static int16_t bg_rate_pm(void)
{
    long pm = lroundf(pitch_factor() * 1000.0f);
    if (pm > TT_RATE_MAX_PM) pm = TT_RATE_MAX_PM;
    if (pm < -TT_RATE_MAX_PM) pm = -TT_RATE_MAX_PM;
    if (pm == 0) pm = 1;
    return (int16_t)pm;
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

static uint16_t pitch_cdeg(int notch)
{
    if (notch < 0) notch = 0;
    if (notch >= TT_PITCH_DETENTS) notch = TT_PITCH_DETENTS - 1;
    return (uint16_t)(((uint32_t)notch * 36000U + TT_PITCH_DETENTS / 2) /
                      TT_PITCH_DETENTS);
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
    const char *name = "NO TRACK";
    if (s_loading) {
        name = s_loaded_name[0] ? s_loaded_name : "LOADING";
    } else if (s_loaded) {
        name = s_loaded_name;
    } else if (s_file_count > 0) {
        name = s_files[s_cursor].name;
    } else if (s_list_ready) {
        name = "NO TRACKS";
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
    view.card_present = sound_comm_sd_card_present();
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
    s_bg_play = false;
    s_platter_retarget_us = 0;
    s_ui_dirty = true;
}

static void start_playback(void)
{
    if (!s_active || s_playing || s_loading || !s_loaded) return;

    int64_t now_us = esp_timer_get_time();
    s_playing = true;
    motor_comm_get_angle_f(TT_PLATTER_MOTOR, &s_last_platter_angle);
    s_last_angle_us = now_us;
    s_play_started_us = now_us;

    if (!s_transport_on) {
        sound_comm_dj_transport(TT_DECK, true);
        s_transport_on = true;
    } else {
        /* Play starts a fresh disc→file mapping: the platter relay is held
         * during the spin-up grace while the deck already runs at the chosen
         * pitch, so the first relayed frame after the grace re-latches it
         * instead of servoing the whole grace window as a position error. */
        sound_comm_dj_reanchor(TT_DECK);
    }
    /* Play at the chosen pitch until the spin-up grace ends; after that the
     * relayed shaft frames drive the deck. */
    sound_comm_dj_rate(TT_DECK, bg_rate_pm());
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

void dj_mode_card_changed(void)
{
    if (!s_active) return;            /* mode entry starts afresh */
    /* The file list belonged to the old card: forget it and ask for the new
     * one.  The reply rebuilds s_files and refreshes the browser. */
    s_file_count = 0;
    s_list_ready = false;
    s_cursor = 0;
    sound_comm_sd_request_list(NULL);

    if (sound_comm_sd_card_present()) {
        reload_loaded();
    } else {
        /* The card took the loaded file with it — nothing left to play. */
        stop_transport();
        s_loaded = false;
        s_loaded_name[0] = '\0';
        s_loading = false;
        s_at_end = false;
    }
    s_autoplay = false;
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
/* Drive M0 to the detent for `notch` and ignore its notch frames until it
 * gets there (they still describe the detent it is leaving). */
static void begin_pitch_snap_to(int notch)
{
    s_pitch_center_pending = false;
    s_pitch_center_at_us = 0;
    s_pitch_snap_cdeg = pitch_cdeg(notch);
    s_pitch_snap_pending = true;
    s_pitch_snap_start_us = esp_timer_get_time();
    s_pitch_snap_last_send_us = 0;
    if (s_playing) apply_platter_drive();
    s_ui_dirty = true;
}

static void begin_pitch_snap(void)
{
    s_pitch_pct = 0;
    begin_pitch_snap_to(TT_PITCH_CENTER_NOTCH);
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
        motor_comm_set_angle(TT_PITCH_MOTOR, s_pitch_snap_cdeg);
    }
}

/* ── Track browser (WAV / MP3) ──────────────────── */
/* M0 is the browser's absolute file selector: DETENT with one detent per
 * file, while M1 (the platter) is parked. */
static void browser_claim_m0(void)
{
    s_pitch_snap_pending = false;
    s_pitch_center_pending = false;
    s_pitch_center_at_us = 0;
    motor_comm_set_mode(TT_PITCH_MOTOR, MOTOR_MODE_DETENT);
    motor_comm_set_detents(TT_PITCH_MOTOR,
                           s_file_count > 0 ? s_file_count : 1);
}

/* Hand M0 back to the pitch knob at the pitch it had before the browser
 * opened: the detent it is parked on now is a file index, not a pitch.  The
 * snap drives it back and ignores the file-index notch frames on the way. */
static void browser_release_m0(void)
{
    s_pitch_snap_pending = false;
    motor_comm_set_mode(TT_PITCH_MOTOR, MOTOR_MODE_DETENT);
    motor_comm_set_detents(TT_PITCH_MOTOR, TT_PITCH_DETENTS);
    begin_pitch_snap_to(TT_PITCH_CENTER_NOTCH + (int)s_pitch_pct);
}

static void browser_open(void)
{
    if (!s_active || s_browser_active) return;
    stop_transport();
    s_browser_active = true;
    browser_claim_m0();
    motor_comm_set_velocity(TT_PLATTER_MOTOR, 0);
    motor_comm_set_mode(TT_PLATTER_MOTOR, MOTOR_MODE_FREE_SPIN);
    /* The knob is the absolute selector: start the highlight on whatever
     * detent M0 is parked on so it does not jump on the first status frame. */
    if (s_file_count > 0) {
        float deg = 0.0f;
        if (motor_comm_get_angle_f(TT_PITCH_MOTOR, &deg) == ESP_OK) {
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
    browser_release_m0();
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
    browser_release_m0();
    motor_comm_set_velocity(TT_PLATTER_MOTOR, 0);
    motor_comm_set_mode(TT_PLATTER_MOTOR, MOTOR_MODE_FREE_SPIN);
    synthesizer_app_show_page(PAGE_DJ_MIXER);
    refresh_ui();
}

/* ── Mode lifecycle ────────────────────────────── */
void dj_mode_enter(void)
{
    if (!s_files) s_files = sound_comm_sd_alloc_list();
    /* Coming back to a deck that kept playing in the background: keep its
     * file and transport, and re-attach the platter below instead of
     * reloading from scratch. */
    const bool resume_bg = s_bg_play && s_transport_on;
    /* Re-attaching a background deck: keep it off the platter relay until
     * the re-attach at the end of this function — the platter is released
     * until then, and relayed "stopped" frames would park the deck. */
    if (resume_bg) s_transport_on = false;

    sound_comm_sd_discard_responses();
    s_active = true;
    s_file_count = 0;
    s_list_ready = false;
    s_cursor = 0;
    s_loading = false;
    s_autoplay = false;
    s_playing = false;
    s_at_end = false;
    if (!resume_bg) {
        s_loaded_name[0] = '\0';
        s_loaded = false;
        s_transport_on = false;
        s_current_frame = 0;
        s_total_frames = 0;
        s_sample_rate = 0;
    }
    s_browser_active = false;
    s_pitch_snap_pending = false;
    s_pitch_center_pending = false;
    s_pitch_center_at_us = 0;
    s_platter_retarget_us = 0;
    s_last_angle_us = 0;
    s_last_ui_us = 0;
    s_ui_angle = 0.0f;
    if (!resume_bg) {
        s_current_frame = 0;
        s_total_frames = 0;
        s_sample_rate = 0;
    }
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

    /* Fast shaft relay: take over from the 5 ms status path.  Board C owns
     * the angle baseline and re-seeds it on the first frame it receives.
     * If a background deck is about to be re-attached, hold the relay until
     * the spin-up grace after start_playback(): the platter is still and
     * motor-released until then, and a relayed "stopped" rate would park the
     * deck that is meant to keep playing. */
    s_relay_seen_us = 0;
    s_play_started_us = esp_timer_get_time();
    motor_comm_set_shaft_cb(dj_fast_shaft);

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

    if (resume_bg) {
        /* Re-attach to the deck that kept playing.  The stream advanced while
         * the platter did not, so start_playback() re-latches Board C's disc
         * mapping before the first position report can be mistaken for a
         * huge error.  From here on it is a normal playing deck and the disc
         * scrubs again. */
        s_bg_play = false;
        s_transport_on = true;      /* start_playback skips re-trigger */
        const bool finished = s_total_frames > 0 &&
                              s_current_frame + 1 >= s_total_frames;
        if (finished) {
            stop_transport();
            s_at_end = true;
            ESP_LOGI(TAG, "Background deck had reached the end");
        } else {
            start_playback();
            ESP_LOGI(TAG, "Background deck re-attached @ frame %lu",
                     (unsigned long)s_current_frame);
        }
    }
}

bool dj_mode_bg_playing(void)
{
    return s_bg_play;
}

void dj_mode_stop_background(void)
{
    if (!s_bg_play) return;
    ESP_LOGI(TAG, "Background play stopped (%s)", s_loaded_name);
    s_bg_play = false;
    sound_comm_dj_rate(TT_DECK, 0);       /* Board C fades the deck out */
    sound_comm_dj_transport(TT_DECK, false);
    s_transport_on = false;
    s_loaded = false;
    s_loaded_name[0] = '\0';
}

void dj_mode_exit(void)
{
    /* Background playback: leaving the page must not cut the record.  A deck
     * that is playing is handed over free-running — the platter is released
     * and the stream is pinned to the current pitch — so the user can play
     * over it in Free Play or the Looper.  Everything else still tears down. */
    const bool mp3_loaded = filename_is_mp3(s_loaded_name);
    const bool keep_streaming = s_transport_on && s_playing && !mp3_loaded;
    if (mp3_loaded && s_transport_on && s_playing) {
        ESP_LOGI(TAG, "MP3 background playback disabled (%s)", s_loaded_name);
    }
    if (keep_streaming) {
        s_bg_play = true;
        const int16_t bg_rate = bg_rate_pm();
        sound_comm_dj_rate(TT_DECK, bg_rate);
        ESP_LOGI(TAG, "Background play: %s @ %+d%% (rate %d)",
                 s_loaded_name, (int)s_pitch_pct, (int)bg_rate);
    } else {
        stop_transport();        /* also clears s_bg_play */
    }

    motor_comm_set_velocity(TT_PLATTER_MOTOR, 0);
    motor_comm_set_mode(TT_PLATTER_MOTOR, MOTOR_MODE_FREE_SPIN);
    s_playing = false;
    s_autoplay = false;
    s_loading = false;
    s_browser_active = false;
    s_pitch_snap_pending = false;
    s_pitch_center_pending = false;
    s_active = false;
    motor_comm_set_shaft_cb(NULL);   /* the RX task must not call into us */
    s_relay_seen_us = 0;
    sound_comm_dj_mix(DJ_MIX_EQ_TILT, 50);
}

void dj_mode_restore_motors(void)
{
    if (!s_active) return;

    /* The overlay may have used M1 as a menu/volume knob.  Re-baseline the
     * platter angle for every state so the next angle frame cannot turn that
     * rotation into a position-servo seek. */
    int64_t now_us = esp_timer_get_time();
    motor_comm_get_angle_f(TT_PLATTER_MOTOR, &s_last_platter_angle);
    s_ui_angle = s_last_platter_angle;
    s_last_angle_us = 0;              /* swallow the first frame */

    if (s_browser_active) {
        /* The overlay borrowed both knobs: give M0 back to the file selector
         * and park the platter. */
        browser_claim_m0();
        motor_comm_set_velocity(TT_PLATTER_MOTOR, 0);
        motor_comm_set_mode(TT_PLATTER_MOTOR, MOTOR_MODE_FREE_SPIN);
    } else if (s_playing) {
        motor_comm_set_mode(TT_PITCH_MOTOR, MOTOR_MODE_DETENT);
        motor_comm_set_detents(TT_PITCH_MOTOR, TT_PITCH_DETENTS);
        s_play_started_us = now_us;      /* fresh scrub grace after overlay */
        /* The deck kept streaming while the overlay held the platter relay;
         * re-anchor the disc mapping at the resumed stream position. */
        sound_comm_dj_reanchor(TT_DECK);
        sound_comm_dj_rate(TT_DECK, bg_rate_pm());
        start_platter_spin(now_us);
    } else {
        motor_comm_set_mode(TT_PITCH_MOTOR, MOTOR_MODE_DETENT);
        motor_comm_set_detents(TT_PITCH_MOTOR, TT_PITCH_DETENTS);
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
    case 64:    /* E  pitch back to 0% (M0 is the file selector in the browser) */
        if (!s_browser_active) begin_pitch_snap();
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
    (void)m1_notch;
    if (!s_active) return;

    if (s_browser_active) {
        /* M0 is the file selector while the browser is open; its detents
         * are file indexes, not pitch positions. */
        if (s_file_count > 0) {
            uint8_t cursor = (uint8_t)(m0_notch % s_file_count);
            if (cursor != s_cursor) {
                s_cursor = cursor;
                s_ui_dirty = true;
            }
        }
        return;
    }

    if (!s_pitch_snap_pending) {
        int8_t pitch = notch_to_pitch(m0_notch);
        if (pitch != s_pitch_pct) {
            s_pitch_pct = pitch;
            if (s_playing) apply_platter_drive();
            s_ui_dirty = true;
        }
    }
}

/* ── Fast shaft relay ──────────────────────────────────────────────────
 * Runs in Board A's UART RX task once per CMD_SHAFT_TELEMETRY, i.e. every
 * ~2 ms.  While the platter is in control of the deck, the M1 angle/rate is
 * forwarded to Board C unchanged (CMD_DJ_SHAFT).  Board C owns what the
 * motion means — velocity blend, deg/s → rate, stop dwell/crawl, direction
 * and the disc→file position servo — so the deck's transport semantics live
 * on one board.  This side only decides WHEN the platter is in control,
 * which depends on UI/motor state only Board A knows. */
static void dj_fast_shaft(uint8_t motor, float angle_deg, float rate_deg_s)
{
    if (motor != TT_PLATTER_MOTOR) return;
    if (!s_active) return;

    int64_t now_us = esp_timer_get_time();
    s_relay_seen_us = now_us;
    s_platter_angle = angle_deg;      /* freshest angle for the next repaint */

    /* The Fn overlay turns M1 into the volume knob, the browser uses it as a
     * file selector, and the motor needs a moment to spin up: none of that
     * motion is the platter playing the record. */
    const bool ready = s_transport_on && !s_browser_active &&
                       !synthesizer_app_nav_busy() &&
                       (!s_playing ||
                        now_us - s_play_started_us >= TT_SCRUB_START_GRACE_US);
    if (!ready) return;
    sound_comm_dj_shaft(TT_DECK, angle_deg, rate_deg_s);
}

/** True while Board B's fast frames are still arriving.  False means the
 *  legacy 5 ms-status path owns the relay (older Board B firmware, or the
 *  board went away), so the turntable keeps working exactly as before. */
static bool fast_shaft_live(void)
{
    return s_relay_seen_us != 0 &&
           (esp_timer_get_time() - s_relay_seen_us) < TT_FAST_STALE_US;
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
    /* Fast frames arriving?  Then dj_fast_shaft() already relayed this frame,
     * and this path only keeps the UI in step.  Otherwise synthesize the same
     * raw shaft report from the 5 ms status angle + rate, so the deck still
     * follows the platter (older Board B firmware / lost fast stream); Board
     * C's stale check deals with any gap across an overlay. */
    if (!fast_shaft_live() &&
        s_transport_on && !s_browser_active && !synthesizer_app_nav_busy() &&
        dt > 0.0f &&
        (!s_playing ||
         now_us - s_play_started_us >= TT_SCRUB_START_GRACE_US)) {
        float inst = 0.0f;
        if (motor_comm_get_velocity_f(TT_PLATTER_MOTOR, &inst) != ESP_OK) {
            inst = delta / dt;
        }
        sound_comm_dj_shaft(TT_DECK, m1_deg, inst);
    }

    /* While fast frames arrive they own s_platter_angle: the 5 ms status is
     * older and would drag the UI back. */
    if (!fast_shaft_live()) {
        s_platter_angle = m1_deg;
    }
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
            if (!s_browser_active) begin_pitch_snap();
        }
        if (!s_browser_active) pitch_snap_poll(now_us);
    }

    int count = 0;
    uint8_t loaded_deck = 0xFF;
    char loaded_name[SD_FILENAME_MAX] = {0};
    bool loaded_ok = false;
    bool had_response = sound_comm_poll_sd_response(
        s_files, SD_RESP_QUEUE_MAX, &count,
        &loaded_deck, loaded_name, sizeof(loaded_name), &loaded_ok,
        NULL, NULL, NULL, NULL, NULL);

    /* count >= 0: a whole folder listing came back in this batch (0 = an
     * empty folder or no card; -1 = none yet, e.g. a page still to come). */
    if (had_response && count >= 0) {
        s_file_count = 0;
        for (int index = 0; index < count && s_file_count < SD_RESP_QUEUE_MAX;
             index++) {
            if (s_files[index].flags & (0x01 | 0x08)) {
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
            motor_comm_set_detents(TT_PITCH_MOTOR,
                                   s_file_count > 0 ? s_file_count : 1);
        }
        ESP_LOGI(TAG, "SD list: %u tracks", (unsigned)s_file_count);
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
