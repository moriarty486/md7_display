/*
 * mode_sequencer.c — Sequencer mode logic (1-bar core)
 *
 * Pattern model (one 16-step bar, tick resolution = PPQ 48 → 12 ticks/step):
 *   • NOTE layer — up to 13 events per step, each with SUB-STEP timing:
 *     press offset within the step (0..11 ticks) and held duration in
 *     ticks.  Recording reproduces the press/release sequence — fast
 *     figures inside one step and long held notes both survive; playback
 *     schedules offsets/releases on a 500 µs micro-timer.
 *   • DRUM layer — 8 kit voices per step (bits 0-7; C-HIGH = CRASH),
 *     step-quantized one-shots.
 *
 * Controls:  AUX1 tap = switch M0 role (OCTAVE→SAMPLE→DRUM)
 *            AUX2 tap = play/stop · hold = BPM +20
 *            AUX3 tap = REC — arms the recorder; the transport does NOT
 *                       run until the first note is pressed (then it
 *                       starts at the NEXT beat pulse) · tap again = stop
 *                       the take · hold = clear
 *            C-HIGH   = 13th playable key (note in OCTAVE/SAMPLE,
 *                       CRASH in DRUM) — steps are fired live from the
 *                       beat pulse (see fire_step_sounds).
 */
#include "mode_sequencer.h"
#include "comm/motor_comm.h"
#include "comm/sound_comm.h"
#include "ui/ui_mode_nav.h"
#include "ui/ui_sequencer_mode.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include <string.h>
#include <stdio.h>

static const char *TAG = "SEQ";

/* ── Drum kit (mirrors the looper's default voice bank) ──
 * 7 white keys + C-HIGH (note 72) = 8th voice (CRASH). */
#define SEQ_DRUMS       8
#define SEQ_DRUM_KEYS   7
static const uint8_t s_drum_notes[SEQ_DRUMS] = {35, 38, 42, 46, 48, 45, 39, 49};
static const char   *s_drum_names[SEQ_DRUMS] = {"KICK","SNARE","CHH","OHH","HITOM","LOTOM","CLAP","CRASH"};
static const uint8_t s_white_keys[SEQ_DRUM_KEYS] = {60, 62, 64, 65, 67, 69, 71};

static const char *s_note_names[12] = {
    "C","C#","D","D#","E","F","F#","G","G#","A","A#","B"
};

/* ── Pattern (volatile: rebuilt from the poll/kb tasks, read by RX) ──
 * The loop can be 16/32/48/64 steps (1–4 bars of 16ths).  s_len is the
 * ACTIVE length; arrays are sized for the 64-step maximum and data beyond
 * the current length is KEPT (it returns when the loop grows again). */
#define SEQ_NOTE_SLOTS     13         /* all playable keys can stack per step */
#define SEQ_TICKS_PER_STEP 12         /* PPQ 48 → 16th note = 12 ticks      */
#define SEQ_STEPS_MAX      64         /* 4 bars of 16 sixteenths            */
#define SEQ_MAX_DUR_TICKS  (SEQ_STEPS_MAX * SEQ_TICKS_PER_STEP)  /* whole loop */
static uint8_t  s_note_midi[SEQ_STEPS_MAX][SEQ_NOTE_SLOTS];  /* 0 = empty */
static uint8_t  s_note_tick[SEQ_STEPS_MAX][SEQ_NOTE_SLOTS];  /* on-offset ticks 0..11 */
static uint16_t s_note_dur [SEQ_STEPS_MAX][SEQ_NOTE_SLOTS];  /* held duration in ticks */
static uint8_t  s_drum_bits[SEQ_STEPS_MAX];                  /* bits 0..6 */

/* ── Transport ── */
static volatile bool s_playing;       /* rolling; written & read across tasks */
static volatile bool s_play_pending;  /* armed — waiting for the on-grid pulse */
static bool    s_rec;             /* recording (overdub) */
static bool    s_rec_armed;       /* REC on + stopped: wait for first note */
static uint8_t s_step;            /* playhead 0..s_len-1 */
static uint8_t s_cursor;          /* stopped position / start anchor */
static uint8_t s_len = SEQ_STEPS; /* active loop length: 16..64 steps    */
static uint16_t s_bpm = 120;

/* ── M0 role state ── */
static seq_role_t s_role = SEQ_ROLE_OCTAVE;
static bool       s_role_applied;      /* re-applied after motor-table setup */
static int16_t    s_octave = 4;        /* 2..6 */
static uint16_t   s_sample_slot = 258; /* 258..359 */

/* ── Sample-slot arming (debounced) ── */
#define SEQ_SAMPLE_FIRST  258
#define SEQ_SAMPLE_COUNT  102
static uint16_t s_arm_pending_slot;
static int64_t  s_arm_pending_us;
static bool     s_arm_waiting_ack;
static int64_t  s_arm_sent_us;

/* ── Key tracking for recording (notes 60..72: C4..B4 + C-HIGH) ── */
static uint8_t s_key_midi[13];
static int8_t  s_key_start[13];    /* step where capture began; -1 = none */
static int8_t  s_key_slot[13];     /* pattern slot at capture              */
static uint8_t s_key_off_t[13];    /* captured on-offset (ticks)           */
static int64_t s_key_press_us[13]; /* press timestamp (for held duration)  */
static int64_t s_rec_first_us;     /* first press of an armed take         */

/* ── Take-start staging ──
 * While the transport is ARMED (waiting for the next beat pulse), captured
 * notes are staged on the cursor step; when the start pulse arrives they
 * are relocated to the take's actual first step — the take then starts
 * with at most ONE step of delay (never a full-cycle wait) and the
 * opening figure keeps its internal timing. */
#define SEQ_PEND_MAX 13
static uint8_t  s_pend_slot[SEQ_PEND_MAX];   /* staged pattern slots */
static volatile int s_pend_count;
static portMUX_TYPE s_pend_mux = portMUX_INITIALIZER_UNLOCKED;

/* ── AUX tap/hold tracking ── */
static bool    s_aux1_wait, s_aux1_hold_fired;
static int64_t s_aux1_press_us;
static bool    s_aux2_wait, s_aux2_hold_fired;
static int64_t s_aux2_press_us;
static bool    s_aux3_wait, s_aux3_hold_fired;
static int64_t s_aux3_press_us;

/* ── Pulse-health watchdog ──
 * Board C's tick clock can fall silent (e.g. after a transport stop did
 * not fully re-arm it).  Track the last pulse and, if the grid stalls
 * while ARMED or PLAYING, push the clock-arm sequence again. */
static volatile int64_t s_last_pulse_us;
static int64_t s_last_resync_us;
static uint8_t s_resync_attempts;
static volatile uint8_t s_pulse_log_left;   /* >0: log each pulse (sim) */

/* Global button state owned by synthesizer_app.c */
extern bool s_btn_aux1_pressed;
extern bool s_btn_aux2_pressed;
extern bool s_btn_aux3_pressed;

/* ═══════════════════════════════════════════════
 *  Helpers
 * ═══════════════════════════════════════════════ */

static void clear_key_tracking(void)
{
    for (int i = 0; i < 13; i++) {
        s_key_midi[i]  = 0;
        s_key_start[i] = -1;
        s_key_slot[i]  = -1;
        s_key_off_t[i] = 0;
    }
}

/* M1 (playhead) angle for a step — one full turn = the whole 64-step
 * maximum timeline, so one click always advances exactly one step. */
static uint16_t seq_step_angle(uint8_t step)
{
    return (uint16_t)((uint32_t)step * 36000u / SEQ_STEPS_MAX);
}

/* M1 drive-gate: whenever the firmware itself moves the disc (playhead
 * display, pattern clear, cursor clamp), Board B reports the disc's
 * PHYSICAL position along the way — those frames must not be mistaken
 * for a user turn (the disc can travel past far-away notches en route).
 * Frames are ignored for a settle window after our last drive command. */
#define SEQ_M1_SETTLE_US 600000
static int64_t s_m1_drive_us = 0;

static void m1_drive_to(uint8_t step)
{
    s_m1_drive_us = esp_timer_get_time();
    motor_comm_set_angle(1, seq_step_angle(step));
}

/* ── Live step playback ────────────────────────────────
 * The pattern is played by firing each step's drum hits and note-ons
 * DIRECTLY from seq_on_beat_pulse() — i.e. in the sound RX task, the
 * moment the pulse frame arrives.  The fast TX path is a bare
 * uart_write_bytes (no locks), so it is safe in that context, and this
 * removes the old 10 ms poll-task quantisation: remaining jitter is the
 * UART hop (~0.2 ms) plus AMY's 256-frame audio block (≤5.3 ms).
 * AMY's internal event table is deliberately NOT used for playback —
 * its scheduling-time voice resolution never re-triggered melodic notes
 * reliably (see repo memory).
 * Offset-0 notes fire immediately; later offsets and all releases go
 * through the micro-scheduler below. */
/* ── Sub-step micro-scheduler ────────────────────────
 * Step pulses fire offset-0 notes directly from the RX task (tightest
 * path).  Everything else — later offsets and ALL note releases — is
 * queued with an absolute esp_timer target and fired by a 500 µs
 * periodic timer, so notes reproduce exactly where the performer
 * pressed/released them (tick resolution) instead of snapping to step
 * boundaries.  A release can land anywhere, including across the bar. */
#define SEQ_MICRO_MAX 512

typedef struct {
    int64_t target_us;
    uint8_t midi;
    uint8_t on;
} seq_micro_t;

static seq_micro_t s_micro[SEQ_MICRO_MAX];
static volatile int s_micro_count;
static portMUX_TYPE s_micro_mux = portMUX_INITIALIZER_UNLOCKED;
static esp_timer_handle_t s_micro_timer;
static bool s_micro_ready;
static volatile uint8_t s_micro_log_left;   /* >0: log each fired event (sim) */

static uint32_t seq_us_per_tick(void)
{
    uint32_t bpm = s_bpm ? s_bpm : 120;
    return 60000000u / (bpm * 48u);        /* PPQ 48 */
}

static void micro_push(int64_t target_us, uint8_t midi, uint8_t on)
{
    portENTER_CRITICAL(&s_micro_mux);
    if (s_micro_count < SEQ_MICRO_MAX) {
        s_micro[s_micro_count].target_us = target_us;
        s_micro[s_micro_count].midi      = midi;
        s_micro[s_micro_count].on        = on;
        s_micro_count++;
    }
    portEXIT_CRITICAL(&s_micro_mux);
}

static void micro_clear(void)
{
    portENTER_CRITICAL(&s_micro_mux);
    s_micro_count = 0;
    portEXIT_CRITICAL(&s_micro_mux);
}

/* Drop pending releases for a midi note — a fresh note-on of the same
 * note must not be cut by the previous event's queued release. */
static void micro_cancel_offs(uint8_t midi)
{
    portENTER_CRITICAL(&s_micro_mux);
    for (int i = 0; i < s_micro_count; ) {
        if (s_micro[i].midi == midi && !s_micro[i].on) {
            s_micro[i] = s_micro[--s_micro_count];
        } else {
            i++;
        }
    }
    portEXIT_CRITICAL(&s_micro_mux);
}

static void seq_micro_timer_cb(void *arg)
{
    (void)arg;
    int64_t now = esp_timer_get_time();
    int64_t tgt[16];
    uint8_t midi[16];
    uint8_t on[16];
    int n = 0;

    /* Collect everything due (400 µs slack ≈ the timer period) */
    portENTER_CRITICAL(&s_micro_mux);
    for (int i = 0; i < s_micro_count; ) {
        if (s_micro[i].target_us <= now + 400 && n < 16) {
            tgt[n]  = s_micro[i].target_us;
            midi[n] = s_micro[i].midi;
            on[n]   = s_micro[i].on;
            n++;
            s_micro[i] = s_micro[--s_micro_count];
        } else {
            i++;
        }
    }
    portEXIT_CRITICAL(&s_micro_mux);

    for (int i = 0; i < n; i++) {
        if (s_micro_log_left > 0) {
            s_micro_log_left--;
            ESP_LOGI(TAG, "MICRO %s n=%u late=%lldus", on[i] ? "ON" : "OFF",
                     midi[i], (long long)(now - tgt[i]));
        }
        if (on[i] == 1) {
            micro_cancel_offs(midi[i]);
            /* A matching off in this same batch is superseded too. */
            for (int j = i + 1; j < n; j++) {
                if (on[j] == 0 && midi[j] == midi[i]) on[j] = 2;
            }
            sound_comm_send_note(CMD_NOTE_ON, midi[i], 100);
        } else if (on[i] == 0) {
            sound_comm_send_note(CMD_NOTE_OFF, midi[i], 0);
        }
    }
}

static void micro_init_once(void)
{
    if (s_micro_ready) return;
    s_micro_ready = true;
    const esp_timer_create_args_t args = {
        .callback = seq_micro_timer_cb,
        .name     = "seq_micro",
    };
    if (esp_timer_create(&args, &s_micro_timer) == ESP_OK) {
        esp_timer_start_periodic(s_micro_timer, 500);
    }
}

static void fire_step_sounds(uint8_t step)
{
    if (step >= s_len) return;

    /* 1) Drum layer — live one-shots (step-quantized) */
    uint8_t bits = s_drum_bits[step];
    for (int d = 0; d < SEQ_DRUMS; d++) {
        if (bits & (1u << d)) {
            sound_comm_drum_note(s_drum_notes[d], 100);
        }
    }

    /* 2) Note layer — reproduced at the recorded sub-step times */
    int64_t pulse_us = esp_timer_get_time();
    uint32_t tpt = seq_us_per_tick();
    for (int n = 0; n < SEQ_NOTE_SLOTS; n++) {
        if (!s_note_midi[step][n]) continue;
        uint8_t midi = s_note_midi[step][n];
        uint8_t off  = s_note_tick[step][n];
        uint16_t dur = s_note_dur [step][n];
        if (off > SEQ_TICKS_PER_STEP - 1) off = SEQ_TICKS_PER_STEP - 1;
        if (dur == 0) dur = 1;

        /* If this slot's note is still under a HELD key (live recording),
         * its final duration isn't known yet — don't queue the placeholder
         * cut; the live key release ends it and updates the duration. */
        bool held = false;
        portENTER_CRITICAL(&s_pend_mux);
        for (int k = 0; k < 13; k++) {
            if (s_key_start[k] == (int8_t)step &&
                s_key_slot[k] == (int8_t)n) { held = true; break; }
        }
        portEXIT_CRITICAL(&s_pend_mux);

        if (off == 0) {
            micro_cancel_offs(midi);   /* stale release must not cut the new hit */
            sound_comm_send_note(CMD_NOTE_ON, midi, 100);
        } else {
            micro_push(pulse_us + (int64_t)off * tpt, midi, 1);
        }
        if (!held) {
            micro_push(pulse_us + (int64_t)(off + dur) * tpt, midi, 0);
        }
    }
}

/* M0 configuration for the current role.
 *
 * Sound routing follows the role: only SAMPLE keeps a WAV sample armed
 * (note-ons route to the patch sampler).  Leaving SAMPLE releases it —
 * and cancels any queued arm — so OCTAVE/DRUM note playback returns to
 * the selected FX patch instead of the last sample. */
static void apply_role(void)
{
    if (s_role == SEQ_ROLE_OCTAVE) {
        s_arm_pending_slot = 0;                             /* cancel queued arm */
        sound_comm_set_sampler_mode(false, 0, false);       /* back to AMY patches */
        motor_comm_set_mode(0, MOTOR_MODE_DETENT);
        motor_comm_set_detents(0, 5);
        motor_comm_set_angle(0, (uint16_t)((s_octave - 2) * 7200));
    } else if (s_role == SEQ_ROLE_SAMPLE) {
        motor_comm_set_mode(0, MOTOR_MODE_DETENT);
        motor_comm_set_detents(0, SEQ_SAMPLE_COUNT);
        uint16_t idx = (uint16_t)(s_sample_slot - SEQ_SAMPLE_FIRST);
        motor_comm_set_angle(0, (uint16_t)((uint32_t)idx * 36000u / SEQ_SAMPLE_COUNT));
        /* Arm whatever slot is selected right away */
        s_arm_pending_slot = s_sample_slot;
        s_arm_pending_us   = esp_timer_get_time();
    } else {
        /* DRUM: keys are the kit; the melodic note layer also returns to
         * the FX patch (a leftover sample must not hijack it). */
        s_arm_pending_slot = 0;
        sound_comm_set_sampler_mode(false, 0, false);
        motor_comm_set_mode(0, MOTOR_MODE_FREE_SPIN);
    }

    /* Instrument changed — live playback uses the new routing at once.
     * (No rescheduling needed: firing is step-by-step.) */
    seq_page_request_refresh();
    ESP_LOGI(TAG, "M0 role -> %s", s_role == SEQ_ROLE_OCTAVE ? "OCTAVE" :
             (s_role == SEQ_ROLE_SAMPLE ? "SAMPLE" : "DRUM"));
}

/* ═══════════════════════════════════════════════
 *  Lifecycle
 * ═══════════════════════════════════════════════ */

void seq_mode_enter(void)
{
    s_playing      = false;
    s_play_pending = false;
    s_rec          = false;
    s_rec_armed    = false;
    s_step         = s_cursor;
    s_aux2_wait    = s_aux3_wait = false;
    s_aux2_hold_fired = s_aux3_hold_fired = false;
    s_arm_pending_slot = 0;
    s_arm_waiting_ack  = false;
    s_role_applied = false;   /* re-apply M0 role after motor table runs */
    clear_key_tracking();
    s_pend_count = 0;
    micro_init_once();
    micro_clear();

    /* M1 playhead onto the cursor position (1 click = 1 step) */
    m1_drive_to(s_cursor);
    apply_role();
    /* Leave the resync flag DOWN: set_mode() applies the mode's motor
     * table right after this call, which would override the role's M0
     * config — seq_poll() re-applies it once on its first iteration. */
    s_role_applied = false;

    /* Board C is the master clock: restore the drum kit, sync tempo +
     * pattern length, and run so beat pulses drive the playhead. */
    sound_comm_drums_on();
    sound_comm_set_bpm(s_bpm);
    sound_comm_set_pattern_len(s_len);
    sound_comm_sequencer_run(true);
    sound_comm_sequencer_clear();   /* nothing scheduled until PLAY */

    ESP_LOGI(TAG, "Entered | role=%d oct=%d bpm=%d cursor=%u",
             (int)s_role, (int)s_octave, (int)s_bpm, s_cursor);
    seq_page_request_refresh();
}

void seq_mode_exit(void)
{
    s_playing      = false;
    s_play_pending = false;
    s_rec          = false;
    s_rec_armed    = false;
    s_aux2_wait    = s_aux3_wait = false;
    s_pend_count   = 0;
    micro_clear();

    sound_comm_sequencer_clear();
    sound_comm_send(CMD_ALL_NOTES_OFF, NULL, 0);   /* no ringing leftovers */
    sound_comm_drums_off();
    sound_comm_set_sampler_mode(false, 0, false);  /* release any WAV sample */
    sound_comm_sequencer_run(false);
    ESP_LOGI(TAG, "Exit | pattern kept");
}

/* ═══════════════════════════════════════════════
 *  M0 / M1 notches
 * ═══════════════════════════════════════════════ */

/* M1 timeline scrub: notch = absolute step 0..63 (one full turn = the
 * 64-step maximum timeline — 1 click = 1 step).  Winding past the
 * current pattern end EXTENDS the loop to the next 16-step boundary
 * (16→32→48→64); AUX1-hold shrinks it again. */
static void seq_m1_scrub(uint8_t notch)
{
    if (s_playing || s_play_pending) return;
    /* Ignore position reports caused by our own drive (playhead echo,
     * clear/clamp travels) — only genuine user turns scrub the cursor. */
    if ((esp_timer_get_time() - s_m1_drive_us) < SEQ_M1_SETTLE_US) return;
    uint8_t cur = (notch >= SEQ_STEPS_MAX) ? (SEQ_STEPS_MAX - 1) : notch;
    if (cur >= s_len) {
        uint8_t nl = (uint8_t)(((cur / SEQ_STEPS) + 1) * SEQ_STEPS);
        if (nl > SEQ_STEPS_MAX) nl = SEQ_STEPS_MAX;
        if (nl != s_len) {
            s_len = nl;
            sound_comm_set_pattern_len(s_len);
            ESP_LOGI(TAG, "Pattern length -> %u steps (wound M1)",
                     (unsigned)s_len);
        }
    }
    if (cur != s_cursor) {
        s_cursor = cur;
        s_step   = cur;
        seq_page_request_refresh();
    }
}

void seq_update_notches(uint8_t m0_notch, uint8_t m1_notch)
{
    /* ── M0 by role ── */
    if (s_role == SEQ_ROLE_OCTAVE) {
        uint8_t oct = (uint8_t)(2 + (m0_notch % 5));
        if (oct != (uint8_t)s_octave) {
            s_octave = (int16_t)oct;
            ESP_LOGI(TAG, "Octave -> %d", (int)s_octave);
            seq_page_request_refresh();
        }
    } else if (s_role == SEQ_ROLE_SAMPLE) {
        uint16_t slot = (uint16_t)(SEQ_SAMPLE_FIRST + (m0_notch % SEQ_SAMPLE_COUNT));
        if (slot != s_sample_slot) {
            s_sample_slot = slot;
            s_arm_pending_slot = slot;                 /* debounced arm */
            s_arm_pending_us   = esp_timer_get_time();
            ESP_LOGI(TAG, "Sample slot -> %u", (unsigned)slot);
            seq_page_request_refresh();
        }
    }
    /* SEQ_ROLE_DRUM: M0 free-spins, nothing to do */

    /* ── M1 = timeline scrub / loop extension ── */
    seq_m1_scrub(m1_notch);
}

/* ═══════════════════════════════════════════════
 *  Beat pulse (Board C → A) — drives the playhead
 * ═══════════════════════════════════════════════ */

void seq_on_beat_pulse(uint8_t step, uint8_t total_steps)
{
    s_last_pulse_us = esp_timer_get_time();
    s_resync_attempts = 0;

    /* Board C may have rebooted: its pattern length is back to the default
     * (8), which shortens the pulse cycle and desyncs the step map.  Re-push
     * our grid config from the pulse itself (fast TX path — RX-task safe). */
    if (total_steps != s_len) {
        sound_comm_set_pattern_len(s_len);
        sound_comm_set_bpm(s_bpm);
    }

    if (s_pulse_log_left > 0) {
        s_pulse_log_left--;
        ESP_LOGI(TAG, "PULSE %u (log %u left)", step, (unsigned)s_pulse_log_left);
    }

    /* Fn navigation pauses the page — playhead and motor hold until the
     * nav closes, then the next pulse resyncs everything. */
    if (mode_nav_is_active()) return;

    if (s_play_pending) {
        /* Start on the NEXT pulse: the delay from arming to rolling is at
         * most one step (125 ms @120 BPM) — never a full-cycle wait for a
         * specific anchor step.  Notes captured while waiting were staged
         * on the cursor step; relocate them to the take's actual first
         * step so the opening figure keeps its timing. */
        uint8_t start = (uint8_t)(step % s_len);

        portENTER_CRITICAL(&s_pend_mux);
        if (start != s_cursor) {
            for (int i = 0; i < s_pend_count; i++) {
                uint8_t src = s_pend_slot[i];
                if (src >= SEQ_NOTE_SLOTS) continue;
                uint8_t midi = s_note_midi[s_cursor][src];
                if (!midi) continue;
                int dst = -1;
                for (int n = 0; n < SEQ_NOTE_SLOTS; n++) {
                    if (!s_note_midi[start][n]) { dst = n; break; }
                }
                if (dst >= 0) {
                    s_note_midi[start][dst] = midi;
                    s_note_tick[start][dst] = s_note_tick[s_cursor][src];
                    s_note_dur [start][dst] = s_note_dur [s_cursor][src];
                }
                /* Clear the staged entry (moved — or dropped if no room) */
                s_note_midi[s_cursor][src] = 0;
                s_note_tick[s_cursor][src] = 0;
                s_note_dur [s_cursor][src] = 0;
                /* Re-point keys still held so their release lands right */
                for (int k = 0; k < 13; k++) {
                    if (s_key_start[k] == (int8_t)s_cursor &&
                        s_key_slot[k] == (int8_t)src) {
                        if (dst >= 0) {
                            s_key_start[k] = (int8_t)start;
                            s_key_slot[k]  = (int8_t)dst;
                        } else {
                            s_key_start[k] = -1;
                        }
                    }
                }
            }
        }
        s_pend_count   = 0;
        s_play_pending = false;
        s_playing      = true;
        s_step         = start;
        portEXIT_CRITICAL(&s_pend_mux);

        m1_drive_to(s_step);
        fire_step_sounds(s_step);     /* play the first step at once */
        ESP_LOGI(TAG, "PLAY @ step %u (next beat)", step);
        seq_page_request_refresh();
        return;
    }

    if (!s_playing) return;

    s_step = (uint8_t)(step % s_len);
    m1_drive_to(s_step);
    fire_step_sounds(s_step);             /* immediate — no poll wait */
    seq_page_request_refresh();
}

/* ═══════════════════════════════════════════════
 *  Keys
 * ═══════════════════════════════════════════════ */

void seq_key_event(uint8_t note, uint8_t velocity, bool on)
{
    if (note < 60 || note > 72) return;   /* C4..B4 + C-HIGH */
    uint8_t idx = (uint8_t)(note - 60);   /* 0..12 */

    /* REC armed + stopped: the FIRST recordable note starts the transport —
     * it rolls at the NEXT beat pulse (≤ one step of latency).  Opening
     * notes are staged on the cursor step; the pulse handler relocates
     * them to the take's real first step with their timing intact. */
    bool recordable = true;
    if (s_role == SEQ_ROLE_DRUM && note != 72) {
        recordable = false;
        for (int i = 0; i < SEQ_DRUM_KEYS; i++) {
            if (s_white_keys[i] == note) { recordable = true; break; }
        }
    }
    if (on && recordable && s_rec && s_rec_armed &&
        !s_playing && !s_play_pending) {
        s_rec_armed    = false;
        s_step         = s_cursor;
        s_play_pending = true;
        s_rec_first_us = esp_timer_get_time();
        ESP_LOGI(TAG, "REC trigger — ARMED @ step %u", s_cursor);
        seq_page_request_refresh();
    }

    /* ── DRUM role: white keys + C-HIGH = kit (one-shot, preview + capture) ── */
    if (s_role == SEQ_ROLE_DRUM) {
        if (!on) return;
        int d = -1;
        if (note == 72) {
            d = 7;                            /* C-HIGH = CRASH */
        } else {
            for (int i = 0; i < SEQ_DRUM_KEYS; i++) {
                if (s_white_keys[i] == note) { d = i; break; }
            }
        }
        if (d < 0) return;                    /* black keys inert */
        sound_comm_drum_note(s_drum_notes[d], 100); /* live preview */
        if (s_rec) {
            s_drum_bits[s_step] |= (uint8_t)(1u << d);
            ESP_LOGI(TAG, "REC drum %s @ step %u", s_drum_names[d], s_step);
            seq_page_request_refresh();
        }
        return;
    }

    /* ── OCTAVE / SAMPLE roles: melodic key ── */
    int midi = (int)note + ((int)s_octave - 4) * 12;
    if (midi < 0)   midi = 0;
    if (midi > 127) midi = 127;

    if (on) {
        s_key_midi[idx] = (uint8_t)midi;
        s_key_press_us[idx] = esp_timer_get_time();
        sound_comm_send_note(CMD_NOTE_ON, (uint8_t)midi,
                             velocity ? velocity : 100);
        if (s_rec) {
            /* Sub-step capture: offset = time since the step boundary —
             * or, while an armed take waits for its start pulse, since the
             * take's first press (so an opening figure keeps its timing).
             * Notes captured during the ARMED window are staged so the
             * start pulse can relocate them to the take's first step. */
            uint32_t tpt  = seq_us_per_tick();
            int64_t  base = s_play_pending ? s_rec_first_us : s_last_pulse_us;
            int off = (int)((s_key_press_us[idx] - base +
                             (int64_t)tpt / 2) / (int64_t)tpt);
            if (off < 0) off = 0;
            if (off > SEQ_TICKS_PER_STEP - 1) off = SEQ_TICKS_PER_STEP - 1;

            bool full = false;
            portENTER_CRITICAL(&s_pend_mux);
            bool    staging = s_play_pending;
            uint8_t step    = s_step;          /* consistent snapshot */
            int slot = -1;
            for (int n = 0; n < SEQ_NOTE_SLOTS; n++) {
                if (!s_note_midi[step][n]) { slot = n; break; }
            }
            if (slot >= 0) {
                s_note_midi[step][slot] = (uint8_t)midi;
                s_note_tick[step][slot] = (uint8_t)off;
                s_note_dur [step][slot] = 1;      /* until release */
                s_key_start[idx] = (int8_t)step;
                s_key_slot [idx] = (int8_t)slot;
                s_key_off_t[idx] = (uint8_t)off;
                if (staging && s_pend_count < SEQ_PEND_MAX) {
                    s_pend_slot[s_pend_count++] = (uint8_t)slot;
                }
            } else {
                full = true;
            }
            portEXIT_CRITICAL(&s_pend_mux);
            if (full) ESP_LOGW(TAG, "step %u note slots full", s_step);
        }
    } else {
        sound_comm_send_note(CMD_NOTE_OFF, s_key_midi[idx], 0);
        int done_midi = -1, done_start = 0, done_off = 0, done_dur = 0;
        portENTER_CRITICAL(&s_pend_mux);
        if (s_key_start[idx] >= 0) {
            uint8_t start = (uint8_t)s_key_start[idx];
            uint8_t slot  = (uint8_t)s_key_slot[idx];
            s_key_start[idx] = -1;
            if (s_rec && slot < SEQ_NOTE_SLOTS &&
                s_note_midi[start][slot] != 0) {
                /* Held duration measured from the real press timestamp —
                 * tick resolution, not whole steps. */
                uint32_t tpt = seq_us_per_tick();
                int64_t held = esp_timer_get_time() - s_key_press_us[idx];
                int dur = (int)((held + (int64_t)tpt / 2) / (int64_t)tpt);
                if (dur < 1) dur = 1;
                if (dur > SEQ_MAX_DUR_TICKS) dur = SEQ_MAX_DUR_TICKS;
                s_note_dur[start][slot] = (uint8_t)dur;
                done_midi  = s_note_midi[start][slot];
                done_start = start;
                done_off   = s_key_off_t[idx];
                done_dur   = dur;
            }
        }
        portEXIT_CRITICAL(&s_pend_mux);
        if (done_midi >= 0) {
            ESP_LOGI(TAG, "REC note %u @ S%u off%u dur%ut",
                     done_midi, done_start, (unsigned)done_off,
                     (unsigned)done_dur);
            seq_page_request_refresh();
        }
    }
}

/* ═══════════════════════════════════════════════
 *  C-HIGH: cycle the M0 role
 * ═══════════════════════════════════════════════ */

void seq_cycle_role(void)
{
    s_role = (seq_role_t)(((int)s_role + 1) % SEQ_ROLE_COUNT);
    apply_role();
}

/* ═══════════════════════════════════════════════
 *  AUX handling (press edges from synthesizer_app)
 * ═══════════════════════════════════════════════ */

void seq_aux1_press(void)
{
    s_aux1_wait       = true;
    s_aux1_hold_fired = false;
    s_aux1_press_us   = esp_timer_get_time();
}

void seq_aux2_press(void)
{
    s_aux2_wait       = true;
    s_aux2_hold_fired = false;
    s_aux2_press_us   = esp_timer_get_time();
}

void seq_aux3_press(void)
{
    s_aux3_wait       = true;
    s_aux3_hold_fired = false;
    s_aux3_press_us   = esp_timer_get_time();
}

/* Called when the SFX browser (or anything else) re-applied the motor
 * table behind our back — forces a one-shot M0 role re-apply in seq_poll. */
void seq_request_motor_resync(void)
{
    s_role_applied = false;
}

/* AUX1 hold (>=600 ms) = cycle the loop length: 16 → 32 → 48 → 64 → 16.
 * Data beyond the active length is KEPT — shrinking only silences it. */
static void aux1_hold(void)
{
    uint8_t nl = (uint8_t)(s_len + SEQ_STEPS);
    if (nl > SEQ_STEPS_MAX) nl = SEQ_STEPS;
    s_len = nl;
    if (s_cursor >= s_len) {
        s_cursor = 0;
        if (!s_playing && !s_play_pending) {
            s_step = 0;
            m1_drive_to(s_cursor);      /* disc follows the clamp */
        }
    }
    sound_comm_set_pattern_len(s_len);
    ESP_LOGI(TAG, "Pattern length -> %u steps (AUX1 hold)", (unsigned)s_len);
    seq_page_request_refresh();
}

/* AUX2 tap = play / stop */
static void transport_tap(void)
{
    if (s_playing || s_play_pending) {
        /* STOP: remove any schedule AND cut every sounding voice —
         * clearing the sequencer alone leaves sustained notes ringing. */
        s_playing      = false;
        s_play_pending = false;
        s_cursor       = s_step;
        micro_clear();               /* drop any queued sub-step events */
        portENTER_CRITICAL(&s_pend_mux);
        s_pend_count = 0;            /* staged notes stay on their step */
        portEXIT_CRITICAL(&s_pend_mux);
        sound_comm_sequencer_clear();
        sound_comm_send(CMD_ALL_NOTES_OFF, NULL, 0);
        sound_comm_drums_off();
        /* Still in REC mode: re-arm so the next note starts a new take. */
        s_rec_armed    = s_rec;
        ESP_LOGI(TAG, "STOP @ step %u%s", s_cursor,
                 s_rec_armed ? " — REC armed" : "");
    } else {
        /* START: arm and wait for the pulse on the anchor step (on-grid) */
        s_rec_armed    = false;
        s_step         = s_cursor;
        s_play_pending = true;
        s_rec_first_us = esp_timer_get_time();
        micro_clear();               /* fresh slate per play */
        ESP_LOGI(TAG, "ARMED @ step %u — starts on next beat", s_cursor);
    }
    seq_page_request_refresh();
}

/* AUX3 tap = REC toggle.
 *  - REC off → arm: the transport does NOT run until the first note is
 *    pressed (then it starts at the next beat pulse).
 *  - REC on  → finish the take: REC turns off AND the transport STOPS
 *    (pressing the REC button a second time ends the recording, like the
 *    record button on a tape machine). */
static void aux3_tap(void)
{
    if (!s_rec) {
        s_rec = true;
        if (!s_playing && !s_play_pending) {
            s_rec_armed = true;
            ESP_LOGI(TAG, "REC ON — armed, play a note to start");
        } else {
            ESP_LOGI(TAG, "REC ON (dub over playback)");
        }
    } else {
        s_rec       = false;
        s_rec_armed = false;
        if (s_playing || s_play_pending) {
            transport_tap();           /* stop: cut notes + clear schedule */
            ESP_LOGI(TAG, "REC OFF — take stopped");
        } else {
            ESP_LOGI(TAG, "REC OFF");
        }
    }
    seq_page_request_refresh();
}

/* AUX3 hold = clear song */
static void clear_song(void)
{
    portENTER_CRITICAL(&s_pend_mux);
    memset(s_note_midi, 0, sizeof(s_note_midi));
    memset(s_note_tick, 0, sizeof(s_note_tick));
    memset(s_note_dur,  0, sizeof(s_note_dur));
    memset(s_drum_bits, 0, sizeof(s_drum_bits));
    for (int i = 0; i < 13; i++) {
        s_key_midi[i]  = 0;
        s_key_start[i] = -1;
        s_key_slot[i]  = -1;
        s_key_off_t[i] = 0;
    }
    s_pend_count = 0;
    portEXIT_CRITICAL(&s_pend_mux);
    micro_clear();
    s_cursor = 0;
    s_step   = 0;
    sound_comm_sequencer_clear();      /* wipe any schedule (AMY S4096 reset) */
    sound_comm_send(CMD_ALL_NOTES_OFF, NULL, 0);
    sound_comm_drums_off();
    m1_drive_to(0);                    /* park the playhead disc at step 0 */
    ESP_LOGI(TAG, "Song cleared");
    seq_page_request_refresh();
}

/* ═══════════════════════════════════════════════
 *  Poll (app task, 10 ms)
 * ═══════════════════════════════════════════════ */

void seq_poll(void)
{
    int64_t now = esp_timer_get_time();

    /* ── Pulse-health watchdog: if the grid stalls while ARMED or
     * PLAYING, re-push C's clock settings; after a few attempts while
     * ARMED, force-start so the transport never hangs. ── */
    if (s_playing || s_play_pending) {
        if ((now - s_last_pulse_us) > 1500000 &&
            (now - s_last_resync_us) > 2000000) {
            s_last_resync_us = now;
            s_resync_attempts++;
            ESP_LOGW(TAG, "No pulses for >1.5s — re-arming C clock (try %u)",
                     (unsigned)s_resync_attempts);
            sound_comm_drums_on();
            sound_comm_set_bpm(s_bpm);
            sound_comm_set_pattern_len(s_len);
            sound_comm_sequencer_run(true);
            sound_comm_sequencer_clear();
            if (s_play_pending && s_resync_attempts >= 3) {
                s_play_pending = false;
                s_playing      = true;
                s_pend_count   = 0;      /* staged notes stay on the start step */
                s_last_pulse_us = now;   /* grace period for the new clock */
                ESP_LOGW(TAG, "Force-start @ step %u (off-grid)", s_step);
                seq_page_request_refresh();
            }
        }
    } else {
        s_last_pulse_us = now;   /* idle: nothing to watch */
    }

    /* Re-apply the M0 role once after the mode's motor table took over */
    if (!s_role_applied) {
        s_role_applied = true;
        apply_role();
    }

    /* ── Debounced sample-slot arm + ack ── */
    if (s_arm_pending_slot && !s_arm_waiting_ack &&
        (now - s_arm_pending_us) > 300000) {
        uint16_t slot = s_arm_pending_slot;
        s_arm_pending_slot = 0;
        s_arm_waiting_ack  = true;
        s_arm_sent_us      = now;
        ESP_LOGI(TAG, "Arming sample slot %u", (unsigned)slot);
        sound_comm_slot_patch_arm(slot);
    }
    if (s_arm_waiting_ack) {
        uint16_t slot = 0;
        bool ok = false;
        if (sound_comm_poll_slot_patch_arm(&slot, &ok)) {
            s_arm_waiting_ack = false;
            ESP_LOGI(TAG, "Sample slot %u %s", (unsigned)slot,
                     ok ? "armed" : "FAILED");
            seq_page_request_refresh();
        } else if ((now - s_arm_sent_us) > 3000000) {
            s_arm_waiting_ack = false;
            ESP_LOGW(TAG, "Sample arm timeout (slot %u)", (unsigned)s_sample_slot);
        }
    }

    /* ── AUX1: tap = role cycle, hold (>=600 ms) = loop length ── */
    if (s_aux1_wait) {
        if (!s_btn_aux1_pressed) {
            if (!s_aux1_hold_fired) seq_cycle_role();
            s_aux1_wait = false;
        } else if (!s_aux1_hold_fired && (now - s_aux1_press_us) >= 600000) {
            s_aux1_hold_fired = true;
            aux1_hold();
        }
    }

    /* ── AUX2: tap = play/stop, hold (>=500 ms) = BPM +20 ── */
    if (s_aux2_wait) {
        if (!s_btn_aux2_pressed) {
            if (!s_aux2_hold_fired) transport_tap();
            s_aux2_wait = false;
        } else if (!s_aux2_hold_fired && (now - s_aux2_press_us) >= 500000) {
            s_aux2_hold_fired = true;
            s_bpm = (uint16_t)(s_bpm + 20);
            if (s_bpm > 240) s_bpm = 60;
            sound_comm_set_bpm(s_bpm);
            ESP_LOGI(TAG, "BPM -> %u", (unsigned)s_bpm);
            seq_page_request_refresh();
        }
    }

    /* ── AUX3: tap = REC toggle, hold (>=1.5 s) = clear song ── */
    if (s_aux3_wait) {
        if (!s_btn_aux3_pressed) {
            if (!s_aux3_hold_fired) aux3_tap();
            s_aux3_wait = false;
        } else if (!s_aux3_hold_fired && (now - s_aux3_press_us) >= 1500000) {
            s_aux3_hold_fired = true;
            clear_song();
        }
    }

    /* ── Deferred UI refresh (try-lock; retries next tick if busy) ── */
    seq_page_process_deferred();
}

/* ═══════════════════════════════════════════════
 *  UI getters
 * ═══════════════════════════════════════════════ */

bool       seq_is_playing(void)   { return s_playing || s_play_pending; }
bool       seq_is_recording(void) { return s_rec; }
bool       seq_is_rec_armed(void) { return s_rec && s_rec_armed; }

int64_t seq_pulse_age_ms(void)
{
    return (esp_timer_get_time() - s_last_pulse_us) / 1000;
}

void seq_debug_log_pulses(uint8_t count)
{
    s_pulse_log_left = count;
}

void seq_debug_log_micro(uint8_t count)
{
    s_micro_log_left = count;
}

void seq_debug_notch(uint8_t m1_notch)
{
    /* Faithful sim of a real turn: the physical disc moves too, so
     * Board B's position reports agree with the scrubbed cursor (a sim
     * that only moves the cursor gets bounced back by B's next report). */
    uint8_t cur = (m1_notch >= SEQ_STEPS_MAX) ? (SEQ_STEPS_MAX - 1) : m1_notch;
    seq_m1_scrub(cur);
    m1_drive_to(cur);
}

void seq_debug_cycle_len(void)
{
    aux1_hold();
}

uint8_t    seq_get_len(void)      { return s_len; }
uint16_t   seq_get_bpm(void)      { return s_bpm; }
seq_role_t seq_get_role(void)     { return s_role; }
int16_t    seq_get_octave(void)   { return s_octave; }
uint16_t   seq_get_sample_slot(void) { return s_sample_slot; }

uint8_t seq_get_step(void)
{
    return (s_playing || s_play_pending) ? s_step : s_cursor;
}

bool seq_step_has_note(uint8_t step)
{
    if (step >= s_len) return false;
    for (int n = 0; n < SEQ_NOTE_SLOTS; n++) {
        if (s_note_midi[step][n]) return true;
    }
    return false;
}

bool seq_step_has_drum(uint8_t step)
{
    return (step < s_len) && (s_drum_bits[step] != 0);
}

uint8_t seq_step_activity(uint8_t step)
{
    if (step >= s_len) return 0;
    int cnt = 0;
    for (int n = 0; n < SEQ_NOTE_SLOTS; n++) {
        if (s_note_midi[step][n]) cnt++;
    }
    uint8_t bits = s_drum_bits[step];
    while (bits) { cnt += (bits & 1u); bits >>= 1; }
    if (cnt == 0) return 0;
    if (cnt == 1) return 1;
    if (cnt <= 3) return 2;
    return 3;
}

void seq_format_step_info(char *buf, size_t n)
{
    if (!buf || n == 0) return;
    buf[0] = '\0';

    uint8_t st = (s_playing || s_play_pending) ? s_step : s_cursor;
    size_t used = 0;
    bool   any  = false;

    for (int k = 0; k < SEQ_NOTE_SLOTS; k++) {
        if (!s_note_midi[st][k]) continue;
        int m = s_note_midi[st][k];
        if (used + 8 >= n) break;
        int w = snprintf(buf + used, n - used, "%s%s%d",
                         any ? " " : "", s_note_names[m % 12], m / 12 - 1);
        if (w > 0) used += (size_t)w;
        any = true;
    }
    for (int d = 0; d < SEQ_DRUMS; d++) {
        if (!(s_drum_bits[st] & (1u << d))) continue;
        if (used + 8 >= n) break;
        int w = snprintf(buf + used, n - used, "%s%s",
                         any ? " " : "", s_drum_names[d]);
        if (w > 0) used += (size_t)w;
        any = true;
    }
    if (!any) {
        snprintf(buf, n, "EMPTY");
    }
}

/* Remote-test helper: dump every non-empty step as "NOTE@tick+dur"
 * plus drum names, e.g. "PAT  3: E4@0+24 G4@3+8 KICK". */
void seq_debug_dump_pattern(void)
{
    bool any = false;
    for (int st = 0; st < s_len; st++) {
        if (!seq_step_has_note((uint8_t)st) &&
            !seq_step_has_drum((uint8_t)st)) continue;
        any = true;
        char buf[224];
        size_t used = 0;
        buf[0] = '\0';
        for (int n = 0; n < SEQ_NOTE_SLOTS; n++) {
            if (!s_note_midi[st][n]) continue;
            int m = s_note_midi[st][n];
            int w = snprintf(buf + used, sizeof(buf) - used, "%s%s%d@%u+%u",
                             used ? " " : "", s_note_names[m % 12],
                             m / 12 - 1, (unsigned)s_note_tick[st][n],
                             (unsigned)s_note_dur[st][n]);
            if (w > 0) used += (size_t)w;
        }
        for (int d = 0; d < SEQ_DRUMS; d++) {
            if (!(s_drum_bits[st] & (1u << d))) continue;
            int w = snprintf(buf + used, sizeof(buf) - used, "%s%s",
                             used ? " " : "", s_drum_names[d]);
            if (w > 0) used += (size_t)w;
        }
        ESP_LOGI(TAG, "PAT %2d: %s", st, buf);
    }
    if (!any) ESP_LOGI(TAG, "PAT: (empty)");
}
