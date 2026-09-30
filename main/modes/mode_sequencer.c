/*
 * mode_sequencer.c — Sequencer mode logic (1-bar core)
 *
 * Pattern model (one 16-step bar):
 *   • NOTE layer — up to 4 notes per step, absolute MIDI note + length
 *     in steps (quantized to the 16th grid, length = steps held).
 *   • DRUM layer — 7 GM kit voices per step (bits 0-6).
 * Legacy-compatible with the Button drum layout (notes 35,38,42,46,48,45,39).
 *
 * Playback goes through Board C's AMY sequencer: every edit rebuilds the
 * event list (SEQUENCER_CLEAR + full reschedule) — the same approach as
 * the Looper's schedule_full_pattern(), but with melodic notes carrying
 * a note-off event (dur_steps) and a target synth (drums / melodic /
 * WAV patch sampler).
 */
#include "mode_sequencer.h"
#include "comm/motor_comm.h"
#include "comm/sound_comm.h"
#include "ui/ui_mode_nav.h"
#include "ui/ui_sequencer_mode.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <string.h>
#include <stdio.h>

static const char *TAG = "SEQ";

/* ── Drum kit (mirrors the looper's default voice bank) ── */
#define SEQ_DRUMS   7
static const uint8_t s_drum_notes[SEQ_DRUMS] = {35, 38, 42, 46, 48, 45, 39};
static const char   *s_drum_names[SEQ_DRUMS] = {"KICK","SNARE","CHH","OHH","HITOM","LOTOM","CLAP"};
static const uint8_t s_white_keys[SEQ_DRUMS] = {60, 62, 64, 65, 67, 69, 71};

static const char *s_note_names[12] = {
    "C","C#","D","D#","E","F","F#","G","G#","A","A#","B"
};

/* ── Pattern (volatile: rebuilt from the poll/kb tasks, read by RX) ── */
#define SEQ_NOTE_SLOTS 4
static uint8_t s_note_midi[SEQ_STEPS][SEQ_NOTE_SLOTS];  /* 0 = empty */
static uint8_t s_note_len [SEQ_STEPS][SEQ_NOTE_SLOTS];  /* steps, 1..16 */
static uint8_t s_drum_bits[SEQ_STEPS];                  /* bits 0..6 */

/* ── Transport ── */
static volatile bool s_playing;       /* rolling; written & read across tasks */
static volatile bool s_play_pending;  /* armed — waiting for the on-grid pulse */
static bool    s_rec;             /* recording (overdub) */
static uint8_t s_step;            /* playhead 0..15 */
static uint8_t s_cursor;          /* stopped position / start anchor */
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

/* ── Key tracking for recording (keys C4..B4 = notes 60..71) ── */
static uint8_t s_key_midi[12];
static int8_t  s_key_start[12];   /* step where capture began; -1 = none */
static int8_t  s_key_slot[12];    /* pattern slot at capture              */

/* ── AUX tap/hold tracking ── */
static bool    s_aux1_wait, s_aux1_hold_fired;
static int64_t s_aux1_press_us;
static bool    s_aux3_wait, s_aux3_hold_fired;
static int64_t s_aux3_press_us;

/* Global button state owned by synthesizer_app.c */
extern bool s_btn_aux1_pressed;
extern bool s_btn_aux3_pressed;

/* ═══════════════════════════════════════════════
 *  Helpers
 * ═══════════════════════════════════════════════ */

static void clear_key_tracking(void)
{
    for (int i = 0; i < 12; i++) {
        s_key_midi[i]  = 0;
        s_key_start[i] = -1;
        s_key_slot[i]  = -1;
    }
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
 * Note-offs fire when the playhead reaches step+len (release-first). */
#define SEQ_ACTIVE_MAX 32
static uint8_t s_act_note[SEQ_ACTIVE_MAX];      /* midi note to release  */
static uint8_t s_act_off[SEQ_ACTIVE_MAX];       /* step to release at    */

static void actives_clear(void)
{
    for (int i = 0; i < SEQ_ACTIVE_MAX; i++) s_act_off[i] = 0xFF;
}

static void fire_step_sounds(uint8_t step)
{
    if (step >= SEQ_STEPS) return;

    /* 1) Release notes whose length ends on this step (before new ones) */
    for (int i = 0; i < SEQ_ACTIVE_MAX; i++) {
        if (s_act_off[i] == step) {
            sound_comm_send_note(CMD_NOTE_OFF, s_act_note[i], 0);
            s_act_off[i] = 0xFF;
        }
    }

    /* 2) Drum layer — live one-shots (same call the looper uses) */
    uint8_t bits = s_drum_bits[step];
    for (int d = 0; d < SEQ_DRUMS; d++) {
        if (bits & (1u << d)) {
            sound_comm_drum_note(s_drum_notes[d], 100);
        }
    }

    /* 3) Note layer — live note-on + tracked note-off */
    for (int n = 0; n < SEQ_NOTE_SLOTS; n++) {
        if (!s_note_midi[step][n]) continue;
        uint8_t midi = s_note_midi[step][n];
        uint8_t len  = s_note_len[step][n];
        if (len == 0) len = 1;
        sound_comm_send_note(CMD_NOTE_ON, midi, 100);
        uint8_t off_step = (uint8_t)((step + len) % SEQ_STEPS);
        int slot = -1;
        for (int i = 0; i < SEQ_ACTIVE_MAX; i++) {
            if (s_act_off[i] == 0xFF) { slot = i; break; }
        }
        if (slot < 0) slot = 0;   /* overflow: overwrite first slot */
        s_act_note[slot] = midi;
        s_act_off[slot]  = off_step;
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
    s_step         = s_cursor;
    s_aux1_wait    = s_aux3_wait = false;
    s_aux1_hold_fired = s_aux3_hold_fired = false;
    s_arm_pending_slot = 0;
    s_arm_waiting_ack  = false;
    s_role_applied = false;   /* re-apply M0 role after motor table runs */
    clear_key_tracking();
    actives_clear();

    /* M1 playhead onto the cursor detent (16 × 2250 cdeg = full turn) */
    motor_comm_set_angle(1, (uint16_t)(s_cursor * 2250));
    apply_role();
    /* Leave the resync flag DOWN: set_mode() applies the mode's motor
     * table right after this call, which would override the role's M0
     * config — seq_poll() re-applies it once on its first iteration. */
    s_role_applied = false;

    /* Board C is the master clock: restore the drum kit, sync tempo +
     * 16-step pattern length, and run so beat pulses drive the playhead. */
    sound_comm_drums_on();
    sound_comm_set_bpm(s_bpm);
    sound_comm_set_pattern_len(SEQ_STEPS);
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
    s_aux1_wait    = s_aux3_wait = false;
    actives_clear();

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

    /* ── M1 = playhead ── */
    if (!s_playing && !s_play_pending) {
        uint8_t cur = (uint8_t)(m1_notch % SEQ_STEPS);
        if (cur != s_cursor) {
            s_cursor = cur;
            s_step   = cur;
            seq_page_request_refresh();
        }
    }
}

/* ═══════════════════════════════════════════════
 *  Beat pulse (Board C → A) — drives the playhead
 * ═══════════════════════════════════════════════ */

void seq_on_beat_pulse(uint8_t step, uint8_t total_steps)
{
    (void)total_steps;   /* Board C reports its own pattern length (16) */

    /* Fn navigation pauses the page — playhead and motor hold until the
     * nav closes, then the next pulse resyncs everything. */
    if (mode_nav_is_active()) return;

    if (s_play_pending) {
        /* On-grid entry: wait until the pulse lands on the anchor step. */
        if (step == s_cursor) {
            s_play_pending = false;
            s_playing      = true;
            s_step = step;
            motor_comm_set_angle(1, (uint16_t)(s_step * 2250));
            fire_step_sounds(s_step);     /* play the anchor step at once */
            ESP_LOGI(TAG, "PLAY @ step %u (on-grid)", step);
            seq_page_request_refresh();
        }
        return;
    }

    if (!s_playing) return;

    s_step = (uint8_t)(step % SEQ_STEPS);
    motor_comm_set_angle(1, (uint16_t)(s_step * 2250));
    fire_step_sounds(s_step);             /* immediate — no poll wait */
    seq_page_request_refresh();
}

/* ═══════════════════════════════════════════════
 *  Keys
 * ═══════════════════════════════════════════════ */

void seq_key_event(uint8_t note, uint8_t velocity, bool on)
{
    if (note < 60 || note > 71) return;
    uint8_t idx = (uint8_t)(note - 60);

    /* ── DRUM role: white keys = kit (one-shot, preview + capture) ── */
    if (s_role == SEQ_ROLE_DRUM) {
        if (!on) return;
        int d = -1;
        for (int i = 0; i < SEQ_DRUMS; i++) {
            if (s_white_keys[i] == note) { d = i; break; }
        }
        if (d < 0) return;                          /* black keys inert */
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
        sound_comm_send_note(CMD_NOTE_ON, (uint8_t)midi,
                             velocity ? velocity : 100);
        if (s_rec) {
            int slot = -1;
            for (int n = 0; n < SEQ_NOTE_SLOTS; n++) {
                if (!s_note_midi[s_step][n]) { slot = n; break; }
            }
            if (slot >= 0) {
                s_note_midi[s_step][slot] = (uint8_t)midi;
                s_note_len [s_step][slot] = 1;
                s_key_start[idx] = (int8_t)s_step;
                s_key_slot [idx] = (int8_t)slot;
            } else {
                ESP_LOGW(TAG, "step %u note slots full", s_step);
            }
        }
    } else {
        sound_comm_send_note(CMD_NOTE_OFF, s_key_midi[idx], 0);
        if (s_key_start[idx] >= 0) {
            uint8_t start = (uint8_t)s_key_start[idx];
            uint8_t slot  = (uint8_t)s_key_slot[idx];
            s_key_start[idx] = -1;
            if (s_rec && slot < SEQ_NOTE_SLOTS &&
                s_note_midi[start][slot] != 0) {
                int elapsed = ((int)s_step - (int)start + SEQ_STEPS) % SEQ_STEPS;
                s_note_len[start][slot] = (uint8_t)(elapsed + 1);
                ESP_LOGI(TAG, "REC note %u @ step %u len %u",
                         s_note_midi[start][slot], start,
                         s_note_len[start][slot]);
                seq_page_request_refresh();
            }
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

/* AUX1 tap = play / stop */
static void aux1_tap(void)
{
    if (s_playing || s_play_pending) {
        /* STOP: remove any schedule AND cut every sounding voice —
         * clearing the sequencer alone leaves sustained notes ringing. */
        s_playing      = false;
        s_play_pending = false;
        s_cursor       = s_step;
        actives_clear();
        sound_comm_sequencer_clear();
        sound_comm_send(CMD_ALL_NOTES_OFF, NULL, 0);
        sound_comm_drums_off();
        ESP_LOGI(TAG, "STOP @ step %u", s_cursor);
    } else {
        /* START: arm and wait for the pulse on the anchor step (on-grid) */
        s_step         = s_cursor;
        s_play_pending = true;
        ESP_LOGI(TAG, "ARMED @ step %u — waiting for grid", s_cursor);
    }
    seq_page_request_refresh();
}

/* AUX3 tap = REC toggle (starting REC while stopped also starts transport) */
static void aux3_tap(void)
{
    s_rec = !s_rec;
    ESP_LOGI(TAG, "REC %s", s_rec ? "ON" : "OFF");
    if (s_rec && !s_playing && !s_play_pending) {
        aux1_tap();   /* start the transport with the recording */
    }
    seq_page_request_refresh();
}

/* AUX3 hold = clear song */
static void clear_song(void)
{
    memset(s_note_midi, 0, sizeof(s_note_midi));
    memset(s_note_len,  0, sizeof(s_note_len));
    memset(s_drum_bits, 0, sizeof(s_drum_bits));
    clear_key_tracking();
    actives_clear();
    s_cursor = 0;
    s_step   = 0;
    sound_comm_sequencer_clear();      /* wipe any schedule (AMY S4096 reset) */
    sound_comm_send(CMD_ALL_NOTES_OFF, NULL, 0);
    sound_comm_drums_off();
    motor_comm_set_angle(1, 0);
    ESP_LOGI(TAG, "Song cleared");
    seq_page_request_refresh();
}

/* ═══════════════════════════════════════════════
 *  Poll (app task, 10 ms)
 * ═══════════════════════════════════════════════ */

void seq_poll(void)
{
    int64_t now = esp_timer_get_time();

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

    /* ── AUX1: tap = play/stop, hold (>=500 ms) = BPM +20 ── */
    if (s_aux1_wait) {
        if (!s_btn_aux1_pressed) {
            if (!s_aux1_hold_fired) aux1_tap();
            s_aux1_wait = false;
        } else if (!s_aux1_hold_fired && (now - s_aux1_press_us) >= 500000) {
            s_aux1_hold_fired = true;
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
    if (step >= SEQ_STEPS) return false;
    for (int n = 0; n < SEQ_NOTE_SLOTS; n++) {
        if (s_note_midi[step][n]) return true;
    }
    return false;
}

bool seq_step_has_drum(uint8_t step)
{
    return (step < SEQ_STEPS) && (s_drum_bits[step] != 0);
}

uint8_t seq_step_activity(uint8_t step)
{
    if (step >= SEQ_STEPS) return 0;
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
