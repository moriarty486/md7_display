/*
 * mode_drum_looper.c — Drum Sequencer (16-step × 7-voice, 3-mode)
 *
 * M0/M1 cascade: M0=sub-zone(4 det), M1=zone(4 det)
 * Combined step = M1×4 + M0 → 0..15
 * M0 wrap-around (3→0) advances M1 by 1 notch.
 */
#include "mode_drum_looper.h"
#include "comm/motor_comm.h"
#include "comm/sound_comm.h"
#include "ui/ui_drum_looper.h"
#include "esp_lvgl_port.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <string.h>

static const char *TAG = "LOOPER";

/* ── Voice bank (all reassignable) ──────────── */
#define NUM_VOICE_BANK  12
static const uint8_t s_voice_bank_notes[NUM_VOICE_BANK] = {
    35, 38, 42, 46, 48, 45, 39,   /* Kick,Snare,CHH,OHH,HiTom,LoTom,Clap */
    49, 51, 56, 62, 69            /* Crash, Ride, Cowbell, Conga, Cabasa */
};
static const char *s_voice_bank_names[NUM_VOICE_BANK] = {
    "Kick","Snare","CHH","OHH","HiTom","LoTom","Clap",
    "Crash","Ride","Cowbell","Conga","Cabasa"
};

/* Per-preset colours — used for text, cells, and WS2811 LED */
static const uint32_t s_voice_bank_colors[NUM_VOICE_BANK] = {
    0x00FFCC,  /* 0  Kick      cyan           */
    0xFF4466,  /* 1  Snare     hot red        */
    0xFFD93D,  /* 2  CHH       acid yellow    */
    0xFFAA00,  /* 3  OHH       amber          */
    0xC77DFF,  /* 4  HiTom     violet         */
    0x7B4FFF,  /* 5  LoTom     deep violet    */
    0xFF6B35,  /* 6  Clap      orange         */
    0xFFFFFF,  /* 7  Crash     white          */
    0x48DBFB,  /* 8  Ride      ice blue       */
    0xFF9F43,  /* 9  Cowbell   warm orange    */
    0xA8E063,  /* 10 Conga     lime green     */
    0xE0AAFF,  /* 11 Cabasa    pale lavender  */
};

/* Brighter highlight for current-step active cells */
static const uint32_t s_voice_bank_highlight[NUM_VOICE_BANK] = {
    0x44FFDD,  /* 0  Kick      bright cyan    */
    0xFF7799,  /* 1  Snare     bright red     */
    0xFFEE88,  /* 2  CHH       bright yellow  */
    0xFFCC55,  /* 3  OHH       bright amber   */
    0xDDAFFF,  /* 4  HiTom     bright violet  */
    0xAA7FFF,  /* 5  LoTom     bright d violet*/
    0xFFAA77,  /* 6  Clap      bright orange  */
    0xFFFFFF,  /* 7  Crash     white (max)    */
    0x88FDFF,  /* 8  Ride      bright ice blue*/
    0xFFCC88,  /* 9  Cowbell   bright orange  */
    0xCCFF88,  /* 10 Conga     bright lime    */
    0xF0CCFF,  /* 11 Cabasa    bright lavender*/
};

/* Current voice assignments (indices into voice bank) */
uint8_t looper_drum_notes[LOOPER_VOICES] = {35, 38, 42, 46, 48, 45, 39};
const char *looper_drum_names[LOOPER_VOICES] = {"Kick","Snare","CHH","OHH","HiTom","LoTom","Clap"};
static uint8_t s_voice_bank_idx[LOOPER_VOICES] = {0, 1, 2, 3, 4, 5, 6};

/* ── Pattern state ─────────────────────────── */
static uint8_t  s_pattern[LOOPER_STEPS];   /* bitmask per step, bits 0-6 */
static uint8_t  s_cur_step   = 0;
static uint8_t  s_cur_voice  = 0;           /* 0-6, selected by keyboard */
static looper_mode_t s_mode  = LOOPER_MODE_PAUSE;
static bool     s_playing    = false;

/* ── Motor state ────────────────────────────── */
static int s_last_m0 = -1;
static int s_last_m1 = -1;

/* ── Transport ─────────────────────────────── */
static uint16_t s_bpm = 120;
static bool     s_m0_hold_active = false;
static bool     s_m0_hold_want   = false;
static int64_t  s_m0_hold_us     = 0;
/* A grip can last as long as the user likes, but a *lost* release edge must
 * never leave the loop muted forever.  Board B gives up on its own after 15 s,
 * so this only catches a link that never reports the end. */
#define M0_HOLD_MAX_US 20000000LL
static bool     s_c_alive_last   = false;
static int64_t  s_last_pulse_us  = 0;
static int64_t  s_last_restart_us = 0;

/* ── Forward ────────────────────────────────── */
static void jog_fire_step(uint8_t step);
static void schedule_full_pattern(void);
static void clear_sequencer(void);

/* ═══════════════════════════════════════════════
 *  Init / Exit
 * ═══════════════════════════════════════════════ */

void looper_mode_enter(void)
{
    /* Default voice assignments: first 7 bank entries */
    for (int v = 0; v < LOOPER_VOICES; v++) {
        s_voice_bank_idx[v]  = v;
        looper_drum_notes[v] = s_voice_bank_notes[v];
        looper_drum_names[v] = s_voice_bank_names[v];
    }

    /* Default pattern: kick on 0,4,8,12; snare on 4,12; CHH on evens */
    for (int i = 0; i < LOOPER_STEPS; i++) s_pattern[i] = 0;
    s_pattern[0]  |= 0x01;
    s_pattern[4]  |= 0x01 | 0x02;
    s_pattern[8]  |= 0x01;
    s_pattern[12] |= 0x01 | 0x02;
    for (int i = 0; i < LOOPER_STEPS; i += 2) s_pattern[i] |= 0x04;  /* CHH */

    s_cur_step  = 0;
    s_cur_voice = 0;
    s_m0_hold_active = false;
    s_m0_hold_want   = false;
    s_last_pulse_us = esp_timer_get_time();
    s_mode      = LOOPER_MODE_PAUSE;
    s_playing   = false;
    s_last_m0   = -1;
    s_last_m1   = -1;

    /* Board B handles all motor config via CMD_LOOPER_CASCADE */
    motor_comm_set_looper_cascade(true);
    /* Restore the GM drum kit on Board C — it may have been torn down by a
     * previous play/pause (i10V0) or superseded by another mode's FX. */
    sound_comm_drums_on();
    /* Board C's AMY sequencer is the master clock: sync tempo + 16-step
     * pattern length, then start it so beat pulses drive M1 stepping. */
    sound_comm_set_bpm(s_bpm);
    /* 16 steps span 4 bars → each step is one beat (48 ticks at PPQ 48),
     * which also makes Board C's beat pulses arrive once per step. */
    sound_comm_set_pattern_len(LOOPER_STEPS, 48);
    sound_comm_sequencer_run(true);
    ESP_LOGI(TAG, "Looper 16×7 entered | mode=EDIT | BPM=%d | cascade=ON", s_bpm);
}

void looper_mode_exit(void)
{
    motor_comm_set_looper_cascade(false);
    clear_sequencer();
    sound_comm_sequencer_run(false);  /* stop beat pulses to other modes */
    s_playing = false;
    s_m0_hold_active = false;
    s_m0_hold_want   = false;
    ESP_LOGI(TAG, "Looper mode exit | cascade=OFF");
}

/* ═══════════════════════════════════════════════
 *  Getters
 * ═══════════════════════════════════════════════ */

bool looper_is_playing(void)    { return s_playing; }
uint16_t looper_get_bpm(void)   { return s_bpm; }
uint8_t looper_get_cur_step(void)  { return s_cur_step; }
uint8_t looper_get_cur_voice(void) { return s_cur_voice; }
looper_mode_t looper_get_mode(void) { return s_mode; }

uint32_t looper_get_drum_color(uint8_t voice_idx)
{
    if (voice_idx >= LOOPER_VOICES) return 0xCCCCCC;
    uint8_t bank_i = s_voice_bank_idx[voice_idx];
    if (bank_i >= NUM_VOICE_BANK) return 0xCCCCCC;
    return s_voice_bank_colors[bank_i];
}

uint32_t looper_get_drum_highlight(uint8_t voice_idx)
{
    if (voice_idx >= LOOPER_VOICES) return 0xFFFFFF;
    uint8_t bank_i = s_voice_bank_idx[voice_idx];
    if (bank_i >= NUM_VOICE_BANK) return 0xFFFFFF;
    return s_voice_bank_highlight[bank_i];
}

uint8_t looper_get_step(uint8_t step)
{
    if (step < LOOPER_STEPS) return s_pattern[step];
    return 0;
}

/* ═══════════════════════════════════════════════
 *  Step model — encoder is the ONLY authority:
 *    • every encoder notch change → step = notch → play sound
 *    • Board B's motor always tries to advance one notch per beat,
 *      even while the user grabs the disc
 *    • grab: notch stops changing → step frozen (motor keeps pushing)
 *    • release: motor catches up → notch moves → steps resume
 *    • rotate left/right: notch decrements/increments → step + sound
 * ═══════════════════════════════════════════════ */

void looper_update_notches(uint8_t m0_notch, uint8_t m1_notch)
{
    if (m0_notch >= 4) m0_notch = 3;
    if (m1_notch >= 16) m1_notch = 15;

    bool changed = false;

    /* The encoder notch drives the step in every mode: play beats move
     * the motor (motor → notch → step), and manual rotation scrubs. */
    if (m1_notch != s_last_m1) {
        s_last_m1 = m1_notch;
        s_cur_step = m1_notch % LOOPER_STEPS;
        jog_fire_step(s_cur_step);   /* every step change plays sound */
        changed = true;
    }
    if (m0_notch != s_last_m0) {
        s_last_m0 = m0_notch;
    }

    if (changed) {
        ESP_LOGI(TAG, "Step %d (beat %d) [m0=%d m1=%d]%s", s_cur_step, s_cur_step % 4,
                 m0_notch, m1_notch, s_playing ? " beat-sync" : "");
        sequencer_request_refresh();
    }
}

/* ── Fire all active notes at a given step (jog) ── */
static void jog_fire_step(uint8_t step)
{
    if (!s_playing) {
        sound_comm_drums_on();          /* i10V6 — restore voices */
    }
    uint8_t bits = s_pattern[step];
    for (int v = 0; v < LOOPER_VOICES; v++) {
        if (bits & (1U << v)) {
            uint8_t vel = 100;
            if (v == 2 || v == 3) vel = 70;
            else if (v >= 4) vel = 85;
            sound_comm_drum_note(looper_drum_notes[v], vel);
        }
    }
}

/* ═══════════════════════════════════════════════
 *  Voice toggle (keyboard or external)
 * ═══════════════════════════════════════════════ */

void looper_toggle_voice(uint8_t voice_idx)
{
    if (voice_idx >= LOOPER_VOICES) return;

    uint8_t mask = (1U << voice_idx);
    if (s_pattern[s_cur_step] & mask) {
        s_pattern[s_cur_step] &= ~mask;
        ESP_LOGI(TAG, "Voice %d OFF @ step %d", voice_idx, s_cur_step);
    } else {
        s_pattern[s_cur_step] |= mask;
        ESP_LOGI(TAG, "Voice %d ON  @ step %d (%s)",
                 voice_idx, s_cur_step,
                 looper_drum_names[voice_idx]);
        /* Preview sound */
        if (s_mode == LOOPER_MODE_EDIT) {
            sound_comm_drum_note(looper_drum_notes[voice_idx], 80);
        }
    }
    s_cur_voice = voice_idx;
    sequencer_page_refresh();
}

/* ── FN + key: cycle voice assignment through bank ── */
void looper_reassign_voice(uint8_t voice_idx)
{
    if (voice_idx >= LOOPER_VOICES) return;

    s_voice_bank_idx[voice_idx] =
        (s_voice_bank_idx[voice_idx] + 1) % NUM_VOICE_BANK;

    uint8_t bank_i = s_voice_bank_idx[voice_idx];
    looper_drum_notes[voice_idx] = s_voice_bank_notes[bank_i];
    looper_drum_names[voice_idx] = s_voice_bank_names[bank_i];

    ESP_LOGI(TAG, "Voice %d reassigned → %s (MIDI %d)",
             voice_idx,
             looper_drum_names[voice_idx],
             looper_drum_notes[voice_idx]);

    /* Preview the new sound */
    sound_comm_drum_note(looper_drum_notes[voice_idx], 80);
    sequencer_force_full_refresh();  /* full repaint — preset colour changed */
}

/* ── Keyboard note handler ──────────────────── */
void looper_handle_note(uint8_t midi_note, bool on)
{
    if (!on) return;  /* only act on key press */

    /* Map white keys C4(60) through B4(71) to voice 0-6 */
    /* White key MIDI notes: 60=C, 62=D, 64=E, 65=F, 67=G, 69=A, 71=B */
    static const uint8_t s_white_keys[LOOPER_VOICES] = {60,62,64,65,67,69,71};
    int voice = -1;
    for (int i = 0; i < LOOPER_VOICES; i++) {
        if (midi_note == s_white_keys[i]) { voice = i; break; }
    }
    if (voice < 0) return;

    looper_toggle_voice((uint8_t)voice);
}

/* ═══════════════════════════════════════════════
 *  Mode & Transport
 * ═══════════════════════════════════════════════ */

void looper_handle_aux1(void)
{
    /* AUX1 currently unused in looper — pattern is always editable in PAUSE */
}

/* Board C is the master clock; if it ever stops (a missed hold edge, a B or C
 * reboot) nothing would be scheduled again.  Restart it when playing but
 * silent for a couple of seconds. */
void looper_poll(void)
{
    /* Apply a hold edge reported by Board B (app task only).  Board B can keep
     * reporting a hold long after the hand is gone (it latches while the
     * transport is stopped), so a start edge is only honoured while rolling
     * and never for longer than a grip can last.  Otherwise a stale edge muted
     * the loop the instant PLAY was pressed. */
    int64_t hold_now = esp_timer_get_time();
    bool hold_want = s_m0_hold_want;
    if (hold_want && (hold_now - s_m0_hold_us) > M0_HOLD_MAX_US) {
        hold_want = false;      /* lost release edge: resume anyway */
        s_m0_hold_want = false;
        ESP_LOGW(TAG, "M0 hold stale (>%d s) — resuming", (int)(M0_HOLD_MAX_US / 1000000));
    }
    if (s_mode == LOOPER_MODE_PLAY && hold_want != s_m0_hold_active) {
        s_m0_hold_active = hold_want;
        s_m0_hold_us = hold_now;
        if (!s_m0_hold_active) {
            s_last_pulse_us = hold_now;   /* don't trip the clock watchdog */
            s_last_restart_us = 0;
        }
        sound_comm_sequencer_run(!s_m0_hold_active);
        ESP_LOGI(TAG, "M0 hold %s — loop %s",
                 s_m0_hold_active ? "start" : "end",
                 s_m0_hold_active ? "paused" : "resumed");
    }
    if (s_mode != LOOPER_MODE_PLAY) {
        s_m0_hold_want   = false;   /* nothing to hold while stopped */
        s_m0_hold_active = false;
        s_c_alive_last = sound_comm_is_alive();
        return;
    }

    /* Board C came back (reboot / brown-out): its pattern and clock are gone,
     * so push the whole looper state again. */
    bool alive = sound_comm_is_alive();
    if (alive && !s_c_alive_last) {
        ESP_LOGW(TAG, "Board C back — re-pushing looper state");
        sound_comm_drums_on();
        sound_comm_set_bpm(s_bpm);
        sound_comm_set_pattern_len(LOOPER_STEPS, 48);
        schedule_full_pattern();
        sound_comm_sequencer_run(true);
        s_last_pulse_us = esp_timer_get_time();
    }
    s_c_alive_last = alive;

    if (s_m0_hold_active) return;
    int64_t now = esp_timer_get_time();
    if (s_last_pulse_us == 0) {
        s_last_pulse_us = now;
        return;
    }
    if (now - s_last_pulse_us < 2000000) return;
    if (now - s_last_restart_us < 2000000) return;
    s_last_restart_us = now;
    s_last_pulse_us = now;
    ESP_LOGW(TAG, "no beat pulses — restarting Board C clock");
    sound_comm_set_bpm(s_bpm);
    sound_comm_sequencer_run(true);
}

void looper_handle_aux3(void)
{
    ESP_LOGI(TAG, "AUX3 entry: s_mode=%d s_playing=%d", (int)s_mode, (int)s_playing);
    if (s_mode == LOOPER_MODE_PLAY) {
        sound_comm_drums_off();
        s_mode      = LOOPER_MODE_PAUSE;
        s_playing   = false;
        /* Manual nudging again: M0 may drive M1. */
        motor_comm_set_looper_cascade(true);
    } else if (s_mode == LOOPER_MODE_PAUSE) {
        /* Board C's sequencer is the master clock — beat pulses command
         * M1 to advance, and the encoder notch drives the steps. */
        sound_comm_drums_on();
        sound_comm_set_bpm(s_bpm);
        /* Always restart Board C's clock: a hold or a previous stop may have
         * left it off, and then nothing would ever be scheduled again. */
        sound_comm_sequencer_run(true);
        /* Transport start is authoritative: whatever Board B reported while we
         * were stopped is history, so begin with a clean (unheld) transport. */
        s_m0_hold_want   = false;
        s_m0_hold_active = false;
        s_m0_hold_us     = esp_timer_get_time();
        s_last_pulse_us  = s_m0_hold_us;
        s_mode      = LOOPER_MODE_PLAY;
        s_playing   = true;
        /* The beat now owns M1 — tell Board B to stop letting M0 drive it. */
        motor_comm_set_looper_cascade(true);
    }
    /* EDIT mode: AUX3 does nothing */
    ESP_LOGI(TAG, "AUX3 → %s", s_playing ? "PLAY" : "PAUSE");
    sequencer_page_refresh();
}

/* ── BPM cycle ──────────────────────────────── */
static const uint16_t s_bpm_presets[] = {60, 80, 100, 120, 140, 160, 180, 200};
#define BPM_PRESET_COUNT (sizeof(s_bpm_presets)/sizeof(s_bpm_presets[0]))

void looper_cycle_bpm(void)
{
    /* Find current BPM in presets, advance to next */
    for (size_t i = 0; i < BPM_PRESET_COUNT; i++) {
        if (s_bpm == s_bpm_presets[i]) {
            s_bpm = s_bpm_presets[(i + 1) % BPM_PRESET_COUNT];
            break;
        }
    }
    /* Master clock lives on Board C — push the new tempo immediately */
    sound_comm_set_bpm(s_bpm);
    ESP_LOGI(TAG, "BPM → %d", s_bpm);
    sequencer_page_refresh();
}

/* ── Schedule all active steps to Board C sequencer ── */
static void schedule_full_pattern(void)
{
    uint8_t tag = 0;
    for (int step = 0; step < LOOPER_STEPS; step++) {
        for (int v = 0; v < LOOPER_VOICES; v++) {
            if (s_pattern[step] & (1U << v)) {
                uint8_t vel = 100;
                if (v == 2 || v == 3) vel = 70;
                else if (v >= 4) vel = 85;
                sound_comm_schedule_drum(step, LOOPER_STEPS,
                                          looper_drum_notes[v], vel, tag++);
                if (tag >= 64) return;  /* AMY sequencer limit */
            }
        }
    }
}

static void clear_sequencer(void)
{
    sound_comm_sequencer_clear();
}

/* ═══════════════════════════════════════════════
 *  Beat Sync (Board C → Board A)
 * ═══════════════════════════════════════════════ */

/* Debug: 60 x 100 ms trace of the discs and the step the looper follows. */
void looper_debug_trace(void)
{
    ESP_LOGI(TAG, "TRACE begin mode=%d playing=%d step=%u",
             (int)s_mode, (int)s_playing, (unsigned)s_cur_step);
    for (int i = 0; i < 60; i++) {
        float a0 = 0.0f, a1 = 0.0f;
        motor_comm_get_angle_f(0, &a0);
        motor_comm_get_angle_f(1, &a1);
        ESP_LOGI(TAG, "T%02d step=%2u m0=%7.2f n0=%d m1=%7.2f n1=%d %s",
                 i, (unsigned)s_cur_step, (double)a0, s_last_m0,
                 (double)a1, s_last_m1, s_playing ? "PLAY" : "PAUSE");
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    ESP_LOGI(TAG, "TRACE end");
}

/* Board B reports the M0 grip from its UART RX task — never talk to Board C
 * from there, just record the request and let looper_poll() (app task) do it. */
void looper_on_m0_hold(bool held)
{
    s_m0_hold_want = held;
    s_m0_hold_us   = esp_timer_get_time();   /* a start edge only counts if fresh */
}

void looper_on_beat_pulse(uint8_t step, uint8_t total_steps)
{
    s_last_pulse_us = esp_timer_get_time();
    if (s_mode != LOOPER_MODE_PLAY) return;

    /* The motor always tries to advance one notch per beat — even while
     * the user grabs the disc.  The ENCODER is the only step authority:
     * steps fire in looper_update_notches when the notch actually moves. */
    uint8_t vel = (step % 4 == 0) ? 100 : 40;
    motor_comm_send_beat_pulse(step, vel);

    sequencer_request_refresh();
}

