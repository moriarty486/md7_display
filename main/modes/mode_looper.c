/*
 * mode_looper.c — Drum Sequencer (16-step × 7-voice, 3-mode)
 *
 * M0/M1 cascade: M0=sub-zone(4 det), M1=zone(4 det)
 * Combined step = M1×4 + M0 → 0..15
 * M0 wrap-around (3→0) advances M1 by 1 notch.
 */
#include "mode_looper.h"
#include "comm/motor_comm.h"
#include "comm/sound_comm.h"
#include "ui/ui_sequencer.h"
#include "esp_log.h"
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

/* Current voice assignments (indices into voice bank) */
uint8_t looper_drum_notes[LOOPER_VOICES] = {35, 38, 42, 46, 48, 45, 39};
const char *looper_drum_names[LOOPER_VOICES] = {"Kick","Snare","CHH","OHH","HiTom","LoTom","Clap"};
static uint8_t s_voice_bank_idx[LOOPER_VOICES] = {0, 1, 2, 3, 4, 5, 6};

/* ── Pattern state ─────────────────────────── */
static uint8_t  s_pattern[LOOPER_STEPS];   /* bitmask per step, bits 0-6 */
static uint8_t  s_cur_step   = 0;
static uint8_t  s_cur_voice  = 0;           /* 0-6, selected by keyboard */
static looper_mode_t s_mode  = LOOPER_MODE_EDIT;
static bool     s_playing    = false;

/* ── Motor cascade state ───────────────────── */
static int s_last_m0 = -1;
static int s_last_m1 = -1;
static int s_m0_wrap_count = 0;  /* how many times M0 wrapped, for M1 advance */

/* ── Transport ─────────────────────────────── */
static uint16_t s_bpm = 120;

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
    s_mode      = LOOPER_MODE_EDIT;
    s_playing   = false;
    s_last_m0   = -1;
    s_last_m1   = -1;
    s_m0_wrap_count = 0;

    /* Both motors: 4 detents */
    motor_comm_set_detents(0, 4);
    motor_comm_set_detents(1, 4);
    motor_comm_set_mode(0, MOTOR_MODE_DETENT);
    motor_comm_set_mode(1, MOTOR_MODE_DETENT);

    sound_comm_set_bpm(s_bpm);
    ESP_LOGI(TAG, "Looper 16×7 entered | mode=EDIT | BPM=%d", s_bpm);
}

void looper_mode_exit(void)
{
    clear_sequencer();
    s_playing = false;
    ESP_LOGI(TAG, "Looper mode exit");
}

/* ═══════════════════════════════════════════════
 *  Getters
 * ═══════════════════════════════════════════════ */

bool looper_is_playing(void)    { return s_playing; }
uint16_t looper_get_bpm(void)   { return s_bpm; }
uint8_t looper_get_cur_step(void)  { return s_cur_step; }
uint8_t looper_get_cur_voice(void) { return s_cur_voice; }
looper_mode_t looper_get_mode(void) { return s_mode; }

uint8_t looper_get_step(uint8_t step)
{
    if (step < LOOPER_STEPS) return s_pattern[step];
    return 0;
}

/* ═══════════════════════════════════════════════
 *  Motor Cascade (M0 sub-zone, M1 zone)
 * ═══════════════════════════════════════════════ */

void looper_update_notches(uint8_t m0_notch, uint8_t m1_notch)
{
    if (m0_notch >= 4) m0_notch = 3;
    if (m1_notch >= 4) m1_notch = 3;

    /* Detect M0 wrap-around (3→0 transition = forward one revolution) */
    if (s_last_m0 >= 0) {
        if (s_last_m0 == 3 && m0_notch == 0) {
            s_m0_wrap_count++;
        } else if (s_last_m0 == 0 && m0_notch == 3) {
            s_m0_wrap_count--;  /* reverse */
        }
    }

    bool m0_changed = (m0_notch != s_last_m0);
    bool m1_changed = (m1_notch != s_last_m1);

    if (m0_changed || m1_changed) {
        /* Compute combined step.
         * M1 holds zone (0-3). Each M1 zone = 4 M0 positions.
         * When M0 wraps forward, we effectively want to bump M1's zone.
         * The physical M1 detent represents the "coarse" zone.
         *
         * Combined: zone = (M1_notch + M0_wraps) mod 4
         *           step = zone * 4 + M0_notch
         *
         * But M1 also moves physically — so M1_notch IS the zone.
         * The cascade means M0 wraps drive M1 forward, which means
         * M1_notch already accounts for the cumulative wraps.
         *
         * Simplest interpretation:
         *   step = (M1 * 4 + M0) % 16
         * M0 wraps are reflected in the physical M1 position (Board B
         * handles that cascade). Here we just read both notches.
         */
        uint8_t new_step = (uint8_t)((m1_notch * 4 + m0_notch) % 16);

        if (new_step != s_cur_step) {
            uint8_t prev = s_cur_step;
            s_cur_step = new_step;

            ESP_LOGI(TAG, "Jog M0=%d M1=%d → step %d (was %d)",
                     m0_notch, m1_notch, new_step, prev);

            /* In EDIT mode: fire notes at new step (DJ jog style) */
            if (s_mode == LOOPER_MODE_EDIT) {
                jog_fire_step(new_step);
            }

            sequencer_page_refresh();
        }
    }

    s_last_m0 = m0_notch;
    s_last_m1 = m1_notch;
}

/* ── Fire all active notes at a given step (jog) ── */
static void jog_fire_step(uint8_t step)
{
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
    sequencer_page_refresh();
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
    /* Cycle mode: EDIT → PLAY → PAUSE → EDIT */
    s_mode = (looper_mode_t)(((int)s_mode + 1) % 3);

    if (s_mode == LOOPER_MODE_PLAY && !s_playing) {
        /* Auto-start when entering PLAY */
        schedule_full_pattern();
        sound_comm_set_bpm(s_bpm);
        sound_comm_sequencer_run(true);
        s_playing = true;
    } else if (s_mode == LOOPER_MODE_PAUSE && s_playing) {
        sound_comm_sequencer_run(false);
        sound_comm_drums_off();
        s_playing = false;
    } else if (s_mode == LOOPER_MODE_EDIT && s_playing) {
        sound_comm_sequencer_run(false);
        sound_comm_drums_off();
        clear_sequencer();
        s_playing = false;
    }

    ESP_LOGI(TAG, "Mode → %s  playing=%d",
             s_mode == LOOPER_MODE_EDIT  ? "EDIT" :
             s_mode == LOOPER_MODE_PLAY  ? "PLAY" : "PAUSE",
             s_playing);
    sequencer_page_refresh();
}

void looper_handle_aux3(void)
{
    if (s_mode == LOOPER_MODE_PLAY) {
        /* Stop → PAUSE */
        s_mode = LOOPER_MODE_PAUSE;
        sound_comm_sequencer_run(false);
        sound_comm_drums_off();
        s_playing = false;
    } else {
        /* EDIT or PAUSE → start PLAY */
        s_mode = LOOPER_MODE_PLAY;
        schedule_full_pattern();
        sound_comm_set_bpm(s_bpm);
        sound_comm_sequencer_run(true);
        s_playing = true;
    }
    ESP_LOGI(TAG, "Transport: %s  mode=%d", s_playing ? "PLAY" : "STOP", s_mode);
    sequencer_page_refresh();
}

/* ── Schedule all active steps to Board C sequencer ── */
static void schedule_full_pattern(void)
{
    for (int step = 0; step < LOOPER_STEPS; step++) {
        for (int v = 0; v < LOOPER_VOICES; v++) {
            if (s_pattern[step] & (1U << v)) {
                uint8_t vel = 100;
                if (v == 2 || v == 3) vel = 70;
                else if (v >= 4) vel = 85;
                sound_comm_schedule_drum(step, LOOPER_STEPS,
                                          looper_drum_notes[v], vel,
                                          (uint8_t)(step * LOOPER_VOICES + v));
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

void looper_on_beat_pulse(uint8_t step, uint8_t total_steps)
{
    if (s_mode != LOOPER_MODE_PLAY) return;
    if (step >= LOOPER_STEPS) step = LOOPER_STEPS - 1;
    s_cur_step = step;

    /* Haptic: stronger on downbeats */
    uint8_t vel = (step % 4 == 0) ? 100 : 40;
    motor_comm_send_beat_pulse(step, vel);

    ESP_LOGI(TAG, "[SYNC] Beat step=%d/%d vel=%d → Board B", step, total_steps, vel);
    sequencer_page_refresh();
}
