/*
 * mode_looper.c — Drum Sequencer (8-step × 4-voice grid)
 */
#include "mode_looper.h"
#include "comm/motor_comm.h"
#include "comm/sound_comm.h"
#include "esp_log.h"

static const char *TAG = "LOOPER";

/* ── Drum voice definitions ──────────────────── */
const uint8_t looper_drum_notes[LOOPER_VOICES] = { 35, 38, 42, 46 };
const char *looper_drum_names[LOOPER_VOICES]   = { "Kick","Snare","CHH","OHH" };

/* ── Pattern state ───────────────────────────── */
static uint8_t s_pattern[LOOPER_STEPS];  /* bitmask: bit 0=Kick, 1=Snare, 2=CHH, 3=OHH */
static uint8_t s_cur_step   = 0;
static uint8_t s_cur_voice  = 0;
static bool    s_playing    = false;
static int     s_last_m0    = -1;
static int     s_last_m1    = -1;

/* ── Transport ───────────────────────────────── */
static uint16_t s_bpm = 120;

void looper_mode_enter(void)
{
    /* Default: kick on steps 0,4; snare on 2,6; HH on all */
    for (int i = 0; i < LOOPER_STEPS; i++) s_pattern[i] = 0;
    s_pattern[0] |= 0x01;  /* Kick on 1 */
    s_pattern[2] |= 0x02;  /* Snare on 3 */
    s_pattern[4] |= 0x01;  /* Kick on 5 */
    s_pattern[6] |= 0x02;  /* Snare on 7 */
    for (int i = 0; i < LOOPER_STEPS; i++) s_pattern[i] |= 0x04;  /* CHH all */

    s_cur_step  = 0;
    s_cur_voice = 0;
    s_playing   = false;
    s_last_m0   = -1;
    s_last_m1   = -1;

    /* M0 = step select (8 detents), M1 = voice select (4 detents) */
    motor_comm_set_detents(0, LOOPER_STEPS);
    motor_comm_set_detents(1, LOOPER_VOICES);
    motor_comm_set_mode(0, MOTOR_MODE_DETENT);
    motor_comm_set_mode(1, MOTOR_MODE_DETENT);

    /* Send initial BPM to Board C */
    sound_comm_set_bpm(s_bpm);

    ESP_LOGI(TAG, "Looper mode entered (BPM=%d)", s_bpm);
}

void looper_mode_exit(void)
{
    if (s_playing) {
        sound_comm_sequencer_run(false);
        sound_comm_sequencer_clear();
        s_playing = false;
    }
    ESP_LOGI(TAG, "Looper mode exit");
}

bool looper_is_playing(void)  { return s_playing; }
uint16_t looper_get_bpm(void) { return s_bpm; }

uint8_t looper_get_step(uint8_t step)
{
    if (step < LOOPER_STEPS) return s_pattern[step];
    return 0;
}

void looper_update_notches(uint8_t m0_notch, uint8_t m1_notch)
{
    if (m0_notch >= LOOPER_STEPS) m0_notch = LOOPER_STEPS - 1;
    if (m1_notch >= LOOPER_VOICES) m1_notch = LOOPER_VOICES - 1;

    bool changed = false;
    if (m0_notch != s_last_m0) {
        s_last_m0  = m0_notch;
        s_cur_step = m0_notch;
        changed = true;
    }
    if (m1_notch != s_last_m1) {
        s_last_m1   = m1_notch;
        s_cur_voice = m1_notch;
        changed = true;
    }
    /* UI refresh handled by caller */
    (void)changed;
}

void looper_handle_aux1(void)
{
    /* Toggle current voice on current step */
    uint8_t mask = (1U << s_cur_voice);
    if (s_pattern[s_cur_step] & mask) {
        s_pattern[s_cur_step] &= ~mask;
        /* Remove from sequencer — send with vel=0 */
        sound_comm_schedule_drum(s_cur_step, LOOPER_STEPS,
                                  looper_drum_notes[s_cur_voice], 0,
                                  s_cur_step * LOOPER_VOICES + s_cur_voice);
    } else {
        s_pattern[s_cur_step] |= mask;
        /* Schedule in sequencer */
        uint8_t vel = 100;
        if (s_cur_voice >= 2) vel = 70;  /* HH softer */
        sound_comm_schedule_drum(s_cur_step, LOOPER_STEPS,
                                  looper_drum_notes[s_cur_voice], vel,
                                  s_cur_step * LOOPER_VOICES + s_cur_voice);
    }
    ESP_LOGI(TAG, "Step %d voice %d (%s) → %s",
             s_cur_step, s_cur_voice,
             looper_drum_names[s_cur_voice],
             (s_pattern[s_cur_step] & mask) ? "ON" : "OFF");
}

void looper_handle_aux3(void)
{
    s_playing = !s_playing;
    if (s_playing) {
        /* Send all active steps to sequencer, then start */
        for (int step = 0; step < LOOPER_STEPS; step++) {
            for (int v = 0; v < LOOPER_VOICES; v++) {
                if (s_pattern[step] & (1U << v)) {
                    uint8_t vel = (v >= 2) ? 70 : 100;
                    sound_comm_schedule_drum(step, LOOPER_STEPS,
                                              looper_drum_notes[v], vel,
                                              step * LOOPER_VOICES + v);
                }
            }
        }
        sound_comm_set_bpm(s_bpm);
        sound_comm_sequencer_run(true);
    } else {
        sound_comm_sequencer_run(false);
        sound_comm_drums_off();  /* silence ringing drum voices */
        sound_comm_sequencer_clear();
    }
    ESP_LOGI(TAG, "Transport: %s", s_playing ? "PLAY" : "STOP");
}
