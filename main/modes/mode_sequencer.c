/*
 * mode_sequencer.c — 4-track sequencer core (redesign)
 *
 * Musical model
 * -------------
 *   step      = one sixteenth note at the master BPM (125 ms at 120 BPM,
 *               8 steps/s).  A bar is `numerator × 16 / denominator`
 *               steps (4/4 → 16, 3/4 → 12, 9/8 → 18, 6/4 → 24).
 *   loop      = per-track length in bars (1..99); steps wrap at
 *               bars × steps per bar.
 *   M1 dial   = one detent per step of the selected track, so the detent
 *               number IS the step number and one revolution walks the
 *               whole loop.  Loops longer than SEQ_M1_DETENT_MAX (255
 *               steps, the byte-wide notch range) spread over that many
 *               detents.  The dial shows that track's head and wraps at
 *               its loop; inside a popup it becomes a value knob.
 *   audition  = while stopped, turning the dial to another step plays that
 *               step of every track (what the four heads now point at), so a
 *               pattern can be checked position by position without running.
 *   heads     = one position for the whole sequencer.  All four rewind to
 *               step one on play/rec, on stop and on mode entry, advance
 *               together one step per 16th-note pulse while playing, and a
 *               dial nudge shifts every track by the same number of steps
 *               (each wrapping at its own loop), so the loops never drift
 *               apart in time and never start mid-pattern.
 *   M0 dial   = two grids split at 180°: the left half clicks once per
 *               track, the right half twice per FX parameter (unchanged).
 *               The half the knob stands in selects the detent count.
 *   grid      = each step holds up to SEQ_EVTS_PER_STEP key events with
 *               sub-step timing (PPQ 48 ticks).  Quantized capture snaps
 *               to the step; Free capture keeps the exact press offset
 *               and release length.
 *
 * Playback
 * --------
 *   Board C's AMY sequencer emits 16th-note pulses at the master BPM
 *   (12 ticks at PPQ 48).  One pulse is one step: every pulse advances the
 *   four heads and fires their events through the per-track sound channels
 *   (CMD_SEQ_TRK_NOTE).  Sub-step events and releases go through a 500 µs
 *   micro-timer so free recordings keep their feel.
 */
#include "mode_sequencer.h"
#include "mode_sfx.h"                 /* sfx_get_patch_name */
#include "mode_beat_sampler.h"        /* beat_sampler_slot_name_ro */
#include "comm/motor_comm.h"
#include "comm/sound_comm.h"
#include "ui/ui_mode_nav.h"
#include "ui/ui_sequencer_mode.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "modes/midi_clock.h"
#include "freertos/FreeRTOS.h"
#include <string.h>
#include <stdio.h>

static const char *TAG = "SEQ";

/* ── Model constants ─────────────────────────── */
#define SEQ_STEPS_PER_BAR_MAX 24              /* 6/4 or 3/2 = 24 16ths  */
#define SEQ_BPM_MIN         50
#define SEQ_BPM_MAX        180
#define SEQ_STEPS_MAX  (SEQ_BARS_MAX * SEQ_STEPS_PER_BAR_MAX)  /* 2376  */
/* One slot per sequencer key: a step must be able to hold a full 13-key
 * chord.  Memory is the only cost — 2376 steps x 13 slots x 6 B ~ 185 KB per
 * track, from PSRAM. */
#define SEQ_EVTS_PER_STEP     SEQ_KEYS
#define SEQ_TICKS_PER_QUARTER 48              /* PPQ 48                 */
#define SEQ_TICKS_PER_STEP    12              /* a sixteenth note       */

typedef struct __attribute__((packed)) {
    uint8_t  key;    /* 0..12, 0xFF = slot free                         */
    uint8_t  tick;   /* press offset within the step, PPQ 48 ticks      */
    uint16_t dur;    /* held length in ticks                            */
    uint8_t  vel;    /* captured velocity                               */
    uint8_t  flags;  /* bit0: quantized capture                          */
} seq_evt_t;

typedef struct {
    uint8_t  kind;   /* SEQ_KIT_NONE / SEQ_KIT_WAV / SEQ_KIT_DRUM      */
    uint16_t val;    /* user WAV slot (258-359) or GM drum note         */
    uint8_t  bank;   /* loaded WAV bank (SEQ_KIT_WAV)                   */
} seq_kit_t;

typedef struct {
    uint8_t   type;                    /* SEQ_TRACK_NOTES / SAMPLER  */
    uint8_t   bars;                    /* 1..99                      */
    int8_t    octave;                  /* NOTES: -2..+2              */
    uint16_t  patch;                   /* NOTES: 0..257              */
    uint8_t   fx[SEQ_FX_COUNT];        /* ATK,LPF,HPF,PITCH,REL,PAN  */
    bool      fx_touched[SEQ_FX_COUNT];
    uint8_t   volume;                  /* 0..127, 127 = full         */
    bool      muted;                   /* track bus held at zero     */
    seq_kit_t kit[SEQ_KEYS];
    volatile uint16_t head;            /* step position within loop  */
    seq_evt_t *ev;                     /* steps × SEQ_EVTS_PER_STEP  */
} seq_track_t;

static seq_track_t s_tracks[SEQ_TRACKS];

/* Time signatures: 1-3/2, 1-6/4, 1-9/8 (4/4 default = index 6). */
typedef struct { uint8_t num, den; } seq_ts_t;
static const seq_ts_t s_ts[SEQ_TS_COUNT] = {
    {1,2},{2,2},{3,2},
    {1,4},{2,4},{3,4},{4,4},{5,4},{6,4},
    {1,8},{2,8},{3,8},{4,8},{5,8},{6,8},{7,8},{8,8},{9,8},
};
static uint8_t s_ts_idx = 6;   /* 4/4 */

static uint16_t s_bpm = 120;   /* 50..180 */
static bool     s_free_mode;   /* false = quantized, true = free play */

/* ── Transport / selection / popups ──────────── */
static volatile seq_transport_t s_transport = SEQ_TRANSPORT_STOP;
/** REC has been pressed but is waiting for the first key to start rolling. */
static volatile bool s_rec_armed = false;
static uint8_t  s_sel_track;
static uint8_t  s_sel_fx;
static bool     s_m0_fx_zone;
static seq_popup_t s_popup = SEQ_POPUP_NONE;
static uint8_t  s_popup_item;
/* Pad the KEYS row is editing.  Always a real pad (0 = C4): the row then
 * shows that pad's sound straight away and M1 works on the first detent,
 * instead of waiting for a key press the popup never asked for. */
static int8_t   s_assign_key;

/* ── Storage ─────────────────────────────────── */
static uint16_t s_steps_cap;            /* allocated steps per track   */
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

/* ── Beat clock ──────────────────────────────── */
static volatile int64_t s_last_pulse_us;
static volatile int64_t s_step_us;      /* timestamp of last step fire */
static volatile uint8_t s_pulse_log_left;
static uint8_t s_notch_log_left;
static uint8_t s_evt_log_left;          /* "ev" trace: note fires + setups */
static bool     s_start_pending;        /* fire heads at next boundary */
static int64_t  s_last_resync_us;
static uint8_t  s_resync_attempts;
static bool     s_c_last_alive;           /* Board C heartbeat edge   */

/* ── M1 dial (track head) ────────────────────── */
/* M1 is geared to the selected track: one detent = one step, so the detent
 * number IS the step number and one revolution walks exactly one loop.
 * Board B reports the notch in a single byte, so 255 detents is the hard
 * ceiling; counts at or above 80 use its fine-spacing haptics (soft spring +
 * hysteresis), which is what keeps the disc from hunting at these
 * resolutions.  Longer loops spread over the ceiling instead of stretching.
 * While a popup owns the dial it becomes a value knob and wants a finer,
 * fixed resolution, so it is given SEQ_M1_KNOB_DETENTS instead.  That count
 * must stay in Board B's fine-spacing range (>= 80): the stiff coarse spring
 * rings on this disc, measured as a 5 deg / 15 Hz buzz at 60 detents, and the
 * soft spring + hysteresis model is what holds it still. */
#define SEQ_M1_DETENT_MAX     255
#define SEQ_M1_KNOB_DETENTS   101
#define SEQ_M1_JUMP_SETTLE_US 700000    /* guard after a wide move       */
#define SEQ_M1_SETTLE_US      300000    /* guard after a small move      */
static uint16_t s_m1_detents = SEQ_M1_KNOB_DETENTS;
static int32_t  s_dial_pos;             /* continuous position, steps  */
static uint8_t  s_dial_notch = 0xFF;    /* last reported notch         */
static uint8_t  s_drive_notch = 0xFF;   /* notch of the last drive     */
static int64_t  s_drive_us;
static bool     s_drive_active;
static int64_t  s_drive_settle_us = SEQ_M1_SETTLE_US;
static bool     s_m1_hold;              /* B is spring-holding M1      */

/* ── M0 (track / FX selector) ────────────────── */
/* M0 runs two grids, split at 180°.  The left half is the track grid: the
 * four tracks sit at 0/45/90/135° and one click moves to the next track.
 * The right half keeps the old FX grid as it was — SEQ_M0_DETENTS clicks
 * per turn, 15° apart, two per parameter, ATK at 180° … PAN at 345°.  Board
 * A reprograms Board B's detent count as the knob crosses, so each half
 * keeps its own click spacing. */
#define SEQ_M0_DETENTS        24        /* FX half: 15°/click, 2 per param  */
#define SEQ_M0_TRACK_DETENTS   8        /* track half: 45°/click, 1/track   */
#define SEQ_M0_TRACK_CLICKS    4        /* = SEQ_TRACKS, notches 0..3       */
#define SEQ_M0_FX_FIRST       12        /* first FX notch in the FX grid    */
#define SEQ_M0_HAND_CD     17500        /* track hands the knob over here   */
#define SEQ_M0_RELEASE_CD  15600        /* FX lets go of the knob here      */
#define SEQ_M0_EDGE_CD      1000        /* last 10° before 0° read as T1    */
#define SEQ_M0_SETTLE_US  500000        /* own-drive transit guard          */
#define SEQ_M0_BASE_MIN_US 200000       /* debounce for grid switches       */
static uint16_t s_m0_detents = SEQ_M0_DETENTS;   /* grid M0 runs right now */
static int64_t  s_m0_base_us;
static uint8_t  s_m0_notch_last = 0xFF;
static bool     s_m0_applied;
static uint8_t  s_m0_drive_notch = 0xFF;
static bool     s_m0_drive_active;
static int64_t  s_m0_drive_us;

/* ── Key tracking ────────────────────────────── */
static uint8_t  s_key_midi[SEQ_KEYS];   /* midi sent for live preview  */
/* Live recording bookkeeping per key */
static bool     s_rec_key_active[SEQ_KEYS];
static uint8_t  s_rec_key_track[SEQ_KEYS];
static uint16_t s_rec_key_step[SEQ_KEYS];
static uint8_t  s_rec_key_slot[SEQ_KEYS];
static int64_t  s_rec_key_us[SEQ_KEYS];

/* ── Micro scheduler (sub-step events + releases) ── */
#define SEQ_MICRO_MAX 512
typedef struct {
    int64_t target_us;
    uint8_t track;
    uint8_t midi;
    uint8_t on;
} seq_micro_t;
static seq_micro_t s_micro[SEQ_MICRO_MAX];
static volatile int s_micro_count;
static portMUX_TYPE s_micro_mux = portMUX_INITIALIZER_UNLOCKED;
static esp_timer_handle_t s_micro_timer;

/* ── WAV bank pool for sampler kits (slots 258..359) ── */
#define SEQ_SLOT_FIRST 258
#define SEQ_SLOT_COUNT 102
#define SEQ_BANK_FIRST 2
#define SEQ_BANK_LAST  14
static uint8_t  s_slot_bank[SEQ_SLOT_COUNT];       /* 0xFF = not loaded */
static bool     s_slot_bank_ok[SEQ_SLOT_COUNT];
static uint8_t  s_slot_fails[SEQ_SLOT_COUNT];
static bool     s_bank_load_pending;
static int64_t  s_bank_load_us;
static uint16_t s_bank_load_slot;

/* Debounced sends to Board C */
static bool     s_setup_dirty[SEQ_TRACKS];
static int64_t  s_setup_us[SEQ_TRACKS];
static bool     s_kit_dirty[SEQ_TRACKS];
static int64_t  s_kit_us[SEQ_TRACKS];
static bool     s_fx_dirty[SEQ_TRACKS];
static bool     s_vol_dirty[SEQ_TRACKS];
static int64_t  s_vol_us[SEQ_TRACKS];
static int64_t  s_fx_us[SEQ_TRACKS];
static bool     s_bpm_dirty;

/* ── AUX tap/hold state machines ─────────────── */
#define SEQ_AUX_DOUBLE_MS 300
#define SEQ_AUX_HOLD_MS   600
typedef struct {
    uint8_t state;          /* 0 idle, 1 pressed, 2 await double      */
    bool    second;         /* next release is the 2nd tap            */
    bool    hold_fired;
    int64_t t_press;
    int64_t t_release;
} seq_aux_t;
static seq_aux_t s_aux[3];

/* Global button state owned by synthesizer_app.c */
extern bool s_btn_aux1_pressed;
extern bool s_btn_aux2_pressed;
extern bool s_btn_aux3_pressed;

/* ═══════════════════════════════════════════════
 *  Helpers
 * ═══════════════════════════════════════════════ */

static uint8_t ts_num(void) { return s_ts[s_ts_idx].num; }
static uint8_t ts_den(void) { return s_ts[s_ts_idx].den; }

/** Sixteenth-note steps in one bar (4/4 → 16, 3/4 → 12, 9/8 → 18). */
static uint16_t steps_per_bar(void)
{
    return (uint16_t)((uint32_t)ts_num() * 16u / ts_den());
}

/** PPQ-48 ticks per step: one sixteenth note. */
static uint32_t ticks_per_step(void)
{
    return (uint32_t)SEQ_TICKS_PER_STEP;
}

static uint32_t seq_us_per_tick(void)
{
    uint32_t bpm = s_bpm ? s_bpm : 120;
    return 60000000u / (bpm * SEQ_TICKS_PER_QUARTER);
}

static uint16_t track_loop(uint8_t t)
{
    uint32_t steps = (uint32_t)s_tracks[t].bars * steps_per_bar();
    if (steps > s_steps_cap) steps = s_steps_cap;
    if (steps < 1) steps = 1;
    return (uint16_t)steps;
}

static seq_evt_t *evt_at(uint8_t t, uint16_t step, uint8_t slot)
{
    if (!s_tracks[t].ev) return NULL;
    if (step >= s_steps_cap || slot >= SEQ_EVTS_PER_STEP) return NULL;
    return &s_tracks[t].ev[(uint32_t)step * SEQ_EVTS_PER_STEP + slot];
}

static int16_t fx_pitch_semi(uint8_t t)
{
    int v = (int)s_tracks[t].fx[SEQ_FX_PITCH] - 64;
    int semi = v / 2;                 /* 2 units = 1 semitone       */
    if (semi > 12)  semi = 12;
    if (semi < -12) semi = -12;
    return (int16_t)semi;
}

/** MIDI note an event key plays on a track (octave + pitch FX on NOTES). */
static uint8_t event_midi(uint8_t t, uint8_t key)
{
    int midi = 60 + (int)key;
    if (s_tracks[t].type == SEQ_TRACK_NOTES) {
        midi += (int)s_tracks[t].octave * 12 + fx_pitch_semi(t);
    }
    if (midi < 0)   midi = 0;
    if (midi > 127) midi = 127;
    return (uint8_t)midi;
}

static bool step_has_events(uint8_t t, uint16_t step)
{
    for (uint8_t s = 0; s < SEQ_EVTS_PER_STEP; s++) {
        seq_evt_t *e = evt_at(t, step, s);
        if (e && e->key != 0xFF) return true;
    }
    return false;
}

/* ═══════════════════════════════════════════════
 *  Micro scheduler
 * ═══════════════════════════════════════════════ */

static void micro_push(int64_t target_us, uint8_t track, uint8_t midi,
                       uint8_t on)
{
    portENTER_CRITICAL(&s_micro_mux);
    if (s_micro_count < SEQ_MICRO_MAX) {
        s_micro[s_micro_count].target_us = target_us;
        s_micro[s_micro_count].track     = track;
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

/* Drop pending releases for one track+note — a fresh note-on must not
 * be cut by the previous event's queued release. */
static void micro_cancel_offs(uint8_t track, uint8_t midi)
{
    portENTER_CRITICAL(&s_micro_mux);
    for (int i = 0; i < s_micro_count; ) {
        if (s_micro[i].track == track && s_micro[i].midi == midi &&
            !s_micro[i].on) {
            s_micro[i] = s_micro[--s_micro_count];
        } else {
            i++;
        }
    }
    portEXIT_CRITICAL(&s_micro_mux);
}

static void micro_timer_cb(void *arg)
{
    (void)arg;
    int64_t now = esp_timer_get_time();
    uint8_t track[16], midi[16], on[16];
    int n = 0;

    portENTER_CRITICAL(&s_micro_mux);
    for (int i = 0; i < s_micro_count; ) {
        if (s_micro[i].target_us <= now + 400 && n < 16) {
            track[n] = s_micro[i].track;
            midi[n]  = s_micro[i].midi;
            on[n]    = s_micro[i].on;
            n++;
            s_micro[i] = s_micro[--s_micro_count];
        } else {
            i++;
        }
    }
    portEXIT_CRITICAL(&s_micro_mux);

    for (int i = 0; i < n; i++) {
        if (on[i] == 1) {
            micro_cancel_offs(track[i], midi[i]);
            for (int j = i + 1; j < n; j++) {
                if (on[j] == 0 && midi[j] == midi[i] &&
                    track[j] == track[i]) on[j] = 2;
            }
            sound_comm_seq_track_note(track[i], true, midi[i], 100);
        } else if (on[i] == 0) {
            sound_comm_seq_track_note(track[i], false, midi[i], 0);
        }
    }
}

static void micro_init_once(void)
{
    static bool ready;
    if (ready) return;
    ready = true;
    const esp_timer_create_args_t args = {
        .callback = micro_timer_cb,
        .name     = "seq_micro",
    };
    if (esp_timer_create(&args, &s_micro_timer) == ESP_OK) {
        esp_timer_start_periodic(s_micro_timer, 500);
    }
}

/* ═══════════════════════════════════════════════
 *  Board C sends (debounced where needed)
 * ═══════════════════════════════════════════════ */

static void send_track_setup(uint8_t t)
{
    sound_comm_seq_track_setup(t, s_tracks[t].type, s_tracks[t].patch);
    if (s_evt_log_left) {
        s_evt_log_left--;
        ESP_LOGI(TAG, "EVT setup T%u type=%u patch=%u", (unsigned)(t + 1),
                 (unsigned)s_tracks[t].type, (unsigned)s_tracks[t].patch);
    }
}

static void send_track_kit(uint8_t t)
{
    sound_comm_seq_kit_t kit[SEQ_KEYS];
    for (int i = 0; i < SEQ_KEYS; i++) {
        kit[i].kind = s_tracks[t].kit[i].kind;
        kit[i].val  = s_tracks[t].kit[i].val;
        kit[i].bank = s_tracks[t].kit[i].bank;
        /* A WAV key whose slot has no loaded bank yet is sent as NONE so
         * Board C can never fall back to an unrelated bank. */
        if (kit[i].kind == SEQ_KIT_WAV && kit[i].bank == 0xFF)
            kit[i].kind = SEQ_KIT_NONE;
    }
    sound_comm_seq_track_kit(t, kit);
}

static void send_track_fx(uint8_t t)
{
    for (uint8_t fx = 0; fx < SEQ_FX_COUNT; fx++) {
        if (fx == SEQ_FX_PITCH) continue;    /* applied by Board A */
        if (!s_tracks[t].fx_touched[fx]) continue;
        sound_comm_seq_track_param(t, fx, s_tracks[t].fx[fx]);
    }
}

static void mark_setup_dirty(uint8_t t)
{
    s_setup_dirty[t] = true;
    s_setup_us[t] = esp_timer_get_time();
}

static void mark_kit_dirty(uint8_t t)
{
    s_kit_dirty[t] = true;
    s_kit_us[t] = esp_timer_get_time();
}

static void mark_fx_dirty(uint8_t t)
{
    s_fx_dirty[t] = true;
    s_fx_us[t] = esp_timer_get_time();
}

/** The track fader as Board C must see it: a muted track's mixer bus is held
 *  at zero gain.  Doing the mute there (rather than dropping note-ons) also
 *  cuts a note that is already ringing, and it covers every voice the track
 *  owns — synth, WAV stabs and, for SAMPLER tracks, its own drum kit. */
static void send_track_volume(uint8_t t)
{
    sound_comm_seq_track_param(t, SEQ_TRK_PARAM_VOL,
                               s_tracks[t].muted ? 0 : s_tracks[t].volume);
}

static void mark_vol_dirty(uint8_t t)
{
    s_vol_dirty[t] = true;
    s_vol_us[t] = esp_timer_get_time();
}

/* ═══════════════════════════════════════════════
 *  WAV bank pool
 * ═══════════════════════════════════════════════ */

static bool slot_is_user(uint16_t slot)
{
    return slot >= SEQ_SLOT_FIRST && slot < SEQ_SLOT_FIRST + SEQ_SLOT_COUNT;
}

static int slot_idx(uint16_t slot) { return (int)slot - SEQ_SLOT_FIRST; }

static uint8_t bank_find_free(void)
{
    for (uint8_t b = SEQ_BANK_FIRST; b <= SEQ_BANK_LAST; b++) {
        bool used = false;
        for (int i = 0; i < SEQ_SLOT_COUNT; i++) {
            if (s_slot_bank[i] == b) { used = true; break; }
        }
        if (!used) return b;
    }
    return 0xFF;
}

/** Kick off a bank load for a slot (no-op when loaded/pending/failed). */
static void ensure_slot_bank(uint16_t slot)
{
    if (!slot_is_user(slot)) return;
    int idx = slot_idx(slot);
    /* `ok`, not the bank number: these tables start zero-filled, and 0 is a
     * real bank — testing the bank alone made every slot look loaded. */
    if (s_slot_bank_ok[idx]) return;
    if (s_slot_fails[idx] >= 3) return;
    if (s_bank_load_pending) return;
    uint8_t bank = bank_find_free();
    if (bank == 0xFF) {
        ESP_LOGW(TAG, "bank pool full — slot %u stays silent", (unsigned)slot);
        return;
    }
    ESP_LOGI(TAG, "load slot %u → bank %u", (unsigned)slot, (unsigned)bank);
    sound_comm_slot_bank_load(slot, bank);
    s_bank_load_pending = true;
    s_bank_load_slot    = slot;
    s_bank_load_us      = esp_timer_get_time();
}

/** Update every kit key that references `slot` with its bank and re-send. */
static void kit_apply_bank(uint16_t slot, uint8_t bank, bool ok)
{
    for (uint8_t t = 0; t < SEQ_TRACKS; t++) {
        bool changed = false;
        for (int k = 0; k < SEQ_KEYS; k++) {
            if (s_tracks[t].kit[k].kind == SEQ_KIT_WAV &&
                s_tracks[t].kit[k].val == slot) {
                if (ok) s_tracks[t].kit[k].bank = bank;
                changed = true;
            }
        }
        if (changed && ok) mark_kit_dirty(t);
    }
}

static void bank_poll(void)
{
    uint16_t slot = 0;
    uint8_t  bank = 0;
    bool     ok = false;
    if (sound_comm_poll_slot_bank_load(&slot, &bank, &ok)) {
        s_bank_load_pending = false;
        if (slot_is_user(slot)) {
            int idx = slot_idx(slot);
            if (ok) {
                s_slot_bank[idx]    = bank;
                s_slot_bank_ok[idx] = true;
                ESP_LOGI(TAG, "slot %u loaded in bank %u", (unsigned)slot,
                         (unsigned)bank);
                kit_apply_bank(slot, bank, true);
            } else {
                if (s_slot_fails[idx] < 3) s_slot_fails[idx]++;
                ESP_LOGW(TAG, "slot %u load FAILED (try %u)", (unsigned)slot,
                         (unsigned)s_slot_fails[idx]);
            }
            seq_page_request_refresh();
        }
    }
    /* Retry pass: assigned WAV keys with no bank yet. */
    if (!s_bank_load_pending) {
        static int64_t s_retry_us;
        int64_t now = esp_timer_get_time();
        if (now - s_retry_us > 3000000) {
            s_retry_us = now;
            for (uint8_t t = 0; t < SEQ_TRACKS && !s_bank_load_pending; t++) {
                for (int k = 0; k < SEQ_KEYS; k++) {
                    if (s_tracks[t].kit[k].kind == SEQ_KIT_WAV)
                        ensure_slot_bank(s_tracks[t].kit[k].val);
                }
            }
        }
    }
    if (s_bank_load_pending &&
        (esp_timer_get_time() - s_bank_load_us) > 3000000) {
        if (slot_is_user(s_bank_load_slot)) {
            int idx = slot_idx(s_bank_load_slot);
            if (s_slot_fails[idx] < 3) s_slot_fails[idx]++;
        }
        ESP_LOGW(TAG, "bank load timeout (slot %u)",
                 (unsigned)s_bank_load_slot);
        s_bank_load_pending = false;
    }
}

/* ═══════════════════════════════════════════════
 *  Sound helpers
 * ═══════════════════════════════════════════════ */

static const char *s_drum_names[12] = {
    "KICK","SNARE","CHH","OHH","HITOM","LOTOM",
    "CLAP","CRASH","RIDE","COWBELL","CONGA","CABASA"
};
static const uint8_t s_drum_notes[12] = {
    35, 38, 42, 46, 48, 45, 39, 49, 51, 56, 62, 69
};

static const char *s_note_names[12] = {
    "C","C#","D","D#","E","F","F#","G","G#","A","A#","B"
};

/** Sound-list index → kit entry (0 = NONE, 1..12 drums, 13+ WAV). */
#define SEQ_SOUND_COUNT (1 + 12 + SEQ_SLOT_COUNT)
static void sound_idx_to_kit(int idx, seq_kit_t *out)
{
    out->bank = 0xFF;
    if (idx <= 0) {
        out->kind = SEQ_KIT_NONE; out->val = 0;
    } else if (idx <= 12) {
        out->kind = SEQ_KIT_DRUM; out->val = s_drum_notes[idx - 1];
    } else {
        out->kind = SEQ_KIT_WAV;
        out->val  = (uint16_t)(SEQ_SLOT_FIRST + (idx - 13));
    }
}

static int kit_to_sound_idx(const seq_kit_t *k)
{
    if (k->kind == SEQ_KIT_DRUM) {
        for (int i = 0; i < 12; i++)
            if (s_drum_notes[i] == k->val) return 1 + i;
        return 0;
    }
    if (k->kind == SEQ_KIT_WAV && slot_is_user(k->val))
        return 13 + slot_idx(k->val);
    return 0;
}

void seq_get_key_sound_name(uint8_t track, uint8_t key, char *buf, size_t n)
{
    if (!buf || n == 0) return;
    buf[0] = '\0';
    if (track >= SEQ_TRACKS || key >= SEQ_KEYS) return;
    const seq_kit_t *k = &s_tracks[track].kit[key];
    switch (k->kind) {
    case SEQ_KIT_DRUM:
        for (int i = 0; i < 12; i++)
            if (s_drum_notes[i] == k->val) {
                snprintf(buf, n, "%s", s_drum_names[i]);
                return;
            }
        snprintf(buf, n, "DRUM %u", (unsigned)k->val);
        break;
    case SEQ_KIT_WAV:
        /* "#270", not "WAV 270": user slots 258..359 continue the patch
         * numbering, so they are written the same way a patch is. */
        snprintf(buf, n, "#%u", (unsigned)k->val);
        break;
    default:
        snprintf(buf, n, "NONE");
        break;
    }
}

/** Same assignment with its number *and* its name, for the settings popup
 *  where there is room to read it: "DRUM 35 KICK", "#270 bd_808".  Slot
 *  names come from Board C's SD manifest, the single source of truth. */
void seq_get_key_sound_desc(uint8_t track, uint8_t key, char *buf, size_t n)
{
    if (!buf || n == 0) return;
    buf[0] = '\0';
    if (track >= SEQ_TRACKS || key >= SEQ_KEYS) return;
    const seq_kit_t *k = &s_tracks[track].kit[key];
    switch (k->kind) {
    case SEQ_KIT_DRUM:
        for (int i = 0; i < 12; i++)
            if (s_drum_notes[i] == k->val) {
                snprintf(buf, n, "DRUM %u %s", (unsigned)k->val, s_drum_names[i]);
                return;
            }
        snprintf(buf, n, "DRUM %u", (unsigned)k->val);
        break;
    case SEQ_KIT_WAV: {
        /* Board C's load_info.json names the file in that slot; an empty
         * cache (or empty slot) simply leaves the number standing alone. */
        const char *nm = beat_sampler_slot_name_ro(k->val);
        if (nm[0]) snprintf(buf, n, "#%u %s", (unsigned)k->val, nm);
        else       snprintf(buf, n, "#%u", (unsigned)k->val);
        break;
    }
    default:
        snprintf(buf, n, "NONE");
        break;
    }
}

/** Live note on/off on a track channel (key index → MIDI note). */
static void track_key_sound(uint8_t t, bool on, uint8_t key, uint8_t vel)
{
    uint8_t midi = event_midi(t, key);   /* sampler: key + 60 */
    sound_comm_seq_track_note(t, on, midi, on ? (vel ? vel : 100) : 0);
    s_key_midi[key] = midi;
}

/* ═══════════════════════════════════════════════
 *  Step firing
 * ═══════════════════════════════════════════════ */

static void fire_step(uint8_t t, uint16_t step)
{
    if (step >= track_loop(t)) return;
    int64_t now = esp_timer_get_time();
    uint32_t tpt = seq_us_per_tick();

    for (uint8_t s = 0; s < SEQ_EVTS_PER_STEP; s++) {
        seq_evt_t *e = evt_at(t, step, s);
        if (!e || e->key == 0xFF) continue;
        uint8_t midi = event_midi(t, e->key);
        uint16_t dur = e->dur ? e->dur : 1;

        bool held = false;
        portENTER_CRITICAL(&s_mux);
        for (int k = 0; k < SEQ_KEYS; k++) {
            if (s_rec_key_active[k] && s_rec_key_track[k] == t &&
                s_rec_key_step[k] == step && s_rec_key_slot[k] == s) {
                held = true;
                break;
            }
        }
        portEXIT_CRITICAL(&s_mux);

        if (e->tick == 0) {
            micro_cancel_offs(t, midi);
            sound_comm_seq_track_note(t, true, midi, e->vel ? e->vel : 100);
            if (s_evt_log_left) {
                s_evt_log_left--;
                ESP_LOGI(TAG, "EVT note T%u step %u key %u midi %u vel %u",
                         (unsigned)(t + 1), (unsigned)step, (unsigned)e->key,
                         (unsigned)midi, (unsigned)(e->vel ? e->vel : 100));
            }
        } else {
            micro_push(now + (int64_t)e->tick * tpt, t, midi, 1);
        }
        if (!held) {
            micro_push(now + (int64_t)(e->tick + dur) * tpt, t, midi, 0);
        }
    }
}

/* ═══════════════════════════════════════════════
 *  M1 dial / track head
 * ═══════════════════════════════════════════════ */

/** Track loop length mapped onto M1's detent circle.  One detent per step
 *  unless the loop is longer than the stable detent ceiling, in which case
 *  the loop is spread over SEQ_M1_DETENT_MAX detents. */
static uint16_t m1_detents_for(uint8_t t, bool knob)
{
    if (knob) return SEQ_M1_KNOB_DETENTS;
    uint16_t loop = track_loop(t);
    if (loop < 1) loop = 1;
    return (loop > SEQ_M1_DETENT_MAX) ? SEQ_M1_DETENT_MAX : loop;
}

/** (Re)program M1's detent count.  Changing the count renumbers every
 *  notch, so the old position is dropped — the next frame re-learns the
 *  dial instead of being read as a big hand turn.  `force` re-sends an
 *  unchanged count, needed after another screen took M1 over. */
static void m1_detents_apply(bool knob, bool force)
{
    uint16_t want = m1_detents_for(s_sel_track, knob);
    if (want == s_m1_detents && !force) return;
    s_m1_detents = want;
    s_dial_notch = 0xFF;
    if (force) {
        /* Another screen may have taken M1 over with its own role. */
        motor_comm_set_mode(1, MOTOR_MODE_DETENT);
    }
    motor_comm_set_detents(1, want);
    if (!knob) s_m1_hold = false;   /* detent feel, no spring-hold left */
    ESP_LOGI(TAG, "M1 detents -> %u (T%u %u-step loop%s)", (unsigned)want,
             (unsigned)(s_sel_track + 1), (unsigned)track_loop(s_sel_track),
             knob ? ", knob" : "");
}

/** Step index -> dial detent (the identity while detents == loop steps). */
static uint16_t m1_step_to_detent(uint16_t step)
{
    uint16_t loop = track_loop(s_sel_track);
    if (loop < 1) loop = 1;
    uint16_t det = s_m1_detents ? s_m1_detents : 1;
    if (step >= loop) step %= loop;
    return (uint16_t)(((uint32_t)step * det) / loop);
}

/** Detents turned by hand -> steps moved.  A turn never rounds away: on a
 *  scaled (very long) loop it advances at least one step per detent. */
static int m1_detents_to_steps(int detents)
{
    uint16_t loop = track_loop(s_sel_track);
    if (loop < 1) loop = 1;
    uint16_t det = s_m1_detents ? s_m1_detents : 1;
    int32_t steps = ((int32_t)detents * loop) / det;
    if (steps == 0 && detents != 0) steps = (detents > 0) ? 1 : -1;
    return (int)steps;
}

/** Shortest signed distance between two detent positions, wrap aware. */
static int m1_notch_delta(int from_det, int to_det, uint16_t det)
{
    if (det < 1) det = 1;
    if (from_det == (int)det - 1 && to_det == 0) return 1;
    if (from_det == 0 && to_det == (int)det - 1) return -1;
    int d = to_det - from_det;
    if (d >  (int)det / 2) d -= det;
    if (d < -(int)det / 2) d += det;
    return d;
}

static void dial_drive_to_head(void)
{
    uint16_t det = m1_step_to_detent(s_tracks[s_sel_track].head);
    s_dial_pos     = s_tracks[s_sel_track].head;
    s_drive_notch  = (uint8_t)det;
    s_drive_us     = esp_timer_get_time();
    s_drive_active = true;
    int travel = 0;                      /* detents to cross */
    if (s_dial_notch != 0xFF) {
        travel = m1_notch_delta((int)s_dial_notch, (int)det, s_m1_detents);
    } else {
        float cur_deg = 0.0f;
        int32_t det_cd = (int32_t)((uint32_t)det * 36000u /
                                   (s_m1_detents ? s_m1_detents : 1));
        if (motor_comm_get_angle_f(1, &cur_deg) == ESP_OK) {
            int32_t cur_cd = (int32_t)(cur_deg * 100.0f + 0.5f);
            int diff = (int)det_cd - (int)cur_cd;
            if (diff >  18000) diff -= 36000;
            if (diff < -18000) diff += 36000;
            travel = (diff < 0 ? -diff : diff) *
                     (s_m1_detents ? s_m1_detents : 1) / 36000;
        }
    }
    if (travel < 0) travel = -travel;
    /* A hop of one or two detents — a playhead step, at any spacing — is
     * reported back within ~110 ms.  Only a long jump (track switch, popup
     * close) makes the disc ring, so it gets the wide guard.  A short guard
     * leaves more of the beat free for hand nudges. */
    s_drive_settle_us = (travel <= 2) ? SEQ_M1_SETTLE_US : SEQ_M1_JUMP_SETTLE_US;
    s_m1_hold = true;
    motor_comm_set_angle(1, (uint16_t)((uint32_t)det * 36000u /
                                       (s_m1_detents ? s_m1_detents : 1)));
}

/** Board B holds M1 under a spring at the last commanded angle (its position
 *  control has no release time, and the "user grabbed the knob" escape hatch
 *  only exists for M0).  That makes the disc feel stuck once we stop following
 *  the playhead, so hand it back to the free detent feel as soon as the move
 *  has settled — the same idiom Board B uses for its own beat advance. */
static void dial_release_when_idle(void)
{
    if (!s_m1_hold) return;
    if ((esp_timer_get_time() - s_drive_us) < s_drive_settle_us) return;
    s_m1_hold      = false;
    s_drive_active = false;
    motor_comm_set_mode(1, MOTOR_MODE_DETENT);
}

/** Sync the physical dial to the head.  Inside a popup M1 is the value knob,
 *  so the firmware must keep its hands off — driving it there would yank the
 *  disc back to the playhead under the user's fingers. */
static void dial_sync_to_head(void)
{
    s_dial_pos = s_tracks[s_sel_track].head;
    if (s_popup == SEQ_POPUP_NONE) dial_drive_to_head();
}

static void head_set(uint8_t t, uint16_t head)
{
    uint16_t loop = track_loop(t);
    if (head >= loop) head %= loop;
    s_tracks[t].head = head;
}

/** Put every track back on its first step.  Each loop keeps its own index, so
 *  without this the four patterns sit at different places and a start would
 *  catch some of them mid-pattern — the notes would then be a bar or more
 *  apart for good.  Called on every transport edge (start and stop) and on
 *  mode entry, so "stopped" always means "every track on step one". */
static void heads_rewind(void)
{
    for (uint8_t t = 0; t < SEQ_TRACKS; t++) s_tracks[t].head = 0;
    s_dial_pos = 0;
}

/** Move every track's head by the same step delta.  A step is the same
 *  sixteenth note on every track (the loop is always whole bars), so the
 *  four heads have to move together: shifting only the selected track would
 *  leave its notes a step — or more — away from the other three for good.
 *  Each head wraps at its own loop, which keeps the bar phase intact. */
static void heads_shift(int delta)
{
    if (delta == 0) return;
    for (uint8_t t = 0; t < SEQ_TRACKS; t++) {
        uint16_t loop = track_loop(t);
        int32_t p = (int32_t)s_tracks[t].head + delta;
        while (p < 0) p += loop;
        while (p >= loop) p -= loop;
        s_tracks[t].head = (uint16_t)p;
    }
}

static void dial_apply_delta(int delta)
{
    heads_shift(delta);
    s_dial_pos = s_tracks[s_sel_track].head;
    seq_page_request_refresh();
}

/* ═══════════════════════════════════════════════
 *  Popups
 * ═══════════════════════════════════════════════ */

static uint8_t popup_item_count(void)
{
    switch (s_popup) {
    case SEQ_POPUP_FX:     return SEQ_FX_COUNT;
    case SEQ_POPUP_MASTER: return 3;
    case SEQ_POPUP_TRACK:
        /* TYPE · LOOP BARS · (PATCH · OCTAVE | KEYS) · VOLUME */
        return (s_tracks[s_sel_track].type == SEQ_TRACK_NOTES) ? 5 : 4;
    default: return 0;
    }
}

static void popup_set(seq_popup_t p)
{
    if (s_popup == p) {
        p = SEQ_POPUP_NONE;     /* double-tap toggles closed */
    }
    s_popup = p;
    /* The FX popup opens on the FX type the M0 zone is already pointing at. */
    s_popup_item = (p == SEQ_POPUP_FX) ? s_sel_fx : 0;
    /* s_assign_key is kept: reopening the settings shows the pad you were
     * last editing rather than an empty "press a key" placeholder. */
    if (p == SEQ_POPUP_NONE) {
        m1_detents_apply(false, false);   /* back to one detent per step */
        dial_sync_to_head();    /* M1 is the head again: snap the disc to it */
    } else {
        m1_detents_apply(true, false);    /* M1 is now a value knob */
    }
    ESP_LOGI(TAG, "popup -> %d", (int)s_popup);
    seq_page_request_refresh();
}

static void popup_item_move(int delta)
{
    uint8_t count = popup_item_count();
    if (count == 0) return;
    int item = (int)s_popup_item + delta;
    while (item < 0) item += count;
    s_popup_item = (uint8_t)(item % count);
    if (s_popup == SEQ_POPUP_FX) {
        s_sel_fx     = s_popup_item;
        s_m0_fx_zone = true;
    }
    seq_page_request_refresh();
}

/** Apply an M1 delta to the popup's selected item. */
static void popup_adjust(int delta)
{
    if (delta == 0) return;
    uint8_t t = s_sel_track;
    switch (s_popup) {
    case SEQ_POPUP_FX: {
        uint8_t fx = s_popup_item;
        int v = s_tracks[t].fx[fx] + delta;
        if (fx == SEQ_FX_PITCH) {
            if (v < 40) v = 40;
            if (v > 88) v = 88;
        } else {
            if (v < 0)   v = 0;
            if (v > 127) v = 127;
        }
        if (v != (int)s_tracks[t].fx[fx]) {
            s_tracks[t].fx[fx] = (uint8_t)v;
            s_tracks[t].fx_touched[fx] = true;
            if (fx != SEQ_FX_PITCH) mark_fx_dirty(t);
        }
        break;
    }
    case SEQ_POPUP_TRACK: {
        bool notes = (s_tracks[t].type == SEQ_TRACK_NOTES);
        uint8_t item = s_popup_item;
        if (item == 0) {                          /* TYPE */
            uint8_t want = (delta > 0) ? SEQ_TRACK_SAMPLER : SEQ_TRACK_NOTES;
            if (want != s_tracks[t].type) {
                s_tracks[t].type = want;
                s_assign_key = 0;         /* a fresh kit starts at C4 */
                if (want == SEQ_TRACK_NOTES) {
                    mark_setup_dirty(t);
                } else {
                    mark_setup_dirty(t);          /* release notes synth */
                    mark_kit_dirty(t);
                }
            }
        } else if (item == 1) {                   /* BARS */
            int bars = (int)s_tracks[t].bars + delta;
            if (bars < 1) bars = 1;
            if (bars > SEQ_BARS_MAX) bars = SEQ_BARS_MAX;
            s_tracks[t].bars = (uint8_t)bars;
            head_set(t, s_tracks[t].head);
            if (t == s_sel_track) s_dial_pos = s_tracks[t].head;
        } else if (notes && item == 2) {          /* PATCH */
            int patch = (int)s_tracks[t].patch + delta;
            while (patch < 0) patch += 258;
            while (patch > 257) patch -= 258;
            s_tracks[t].patch = (uint16_t)patch;
            mark_setup_dirty(t);
        } else if (notes && item == 3) {          /* OCTAVE */
            int oct = (int)s_tracks[t].octave + delta;
            if (oct < -2) oct = -2;
            if (oct > 2)  oct = 2;
            s_tracks[t].octave = (int8_t)oct;
        } else if (item == (uint8_t)(notes ? 4 : 3)) {   /* VOLUME */
            int vol = (int)s_tracks[t].volume + delta * 2;
            if (vol < 0)   vol = 0;
            if (vol > 127) vol = 127;
            if ((uint8_t)vol != s_tracks[t].volume) {
                s_tracks[t].volume = (uint8_t)vol;
                mark_vol_dirty(t);
            }
        } else if (!notes && item == 2) {         /* KEYS assignment */
            /* Clamped, not skipped: the row always names a pad, so turning
             * M1 must always edit one. */
            uint8_t pad = (s_assign_key >= 0 && s_assign_key < SEQ_KEYS)
                          ? (uint8_t)s_assign_key : 0;
            int idx = kit_to_sound_idx(&s_tracks[t].kit[pad]);
            idx += delta;
            while (idx < 0) idx += SEQ_SOUND_COUNT;
            while (idx >= SEQ_SOUND_COUNT) idx -= SEQ_SOUND_COUNT;
            seq_kit_t nk;
            sound_idx_to_kit(idx, &nk);
            s_tracks[t].kit[pad].kind = nk.kind;
            s_tracks[t].kit[pad].val  = nk.val;
            s_tracks[t].kit[pad].bank = 0xFF;
            mark_kit_dirty(t);
            /* One-shot preview of the new sound (WAV keys preview once
             * the bank load settles — see the kit send path). */
            if (nk.kind == SEQ_KIT_DRUM) {
                sound_comm_drum_note((uint8_t)nk.val, 100);
            }
        }
        break;
    }
    case SEQ_POPUP_MASTER: {
        if (s_popup_item == 0) {                  /* BPM */
            int bpm = (int)s_bpm + delta;
            if (bpm < SEQ_BPM_MIN) bpm = SEQ_BPM_MIN;
            if (bpm > SEQ_BPM_MAX) bpm = SEQ_BPM_MAX;
            if ((uint16_t)bpm != s_bpm) {
                s_bpm = (uint16_t)bpm;
                s_bpm_dirty = true;
            }
        } else if (s_popup_item == 1) {           /* TIME SIGNATURE */
            int idx = (int)s_ts_idx + delta;
            while (idx < 0) idx += SEQ_TS_COUNT;
            while (idx >= SEQ_TS_COUNT) idx -= SEQ_TS_COUNT;
            if (idx != s_ts_idx) {
                s_ts_idx = (uint8_t)idx;
                for (uint8_t t = 0; t < SEQ_TRACKS; t++) {
                    head_set(t, s_tracks[t].head);
                }
                s_dial_pos = s_tracks[s_sel_track].head;
                ESP_LOGI(TAG, "Time signature -> %u/%u", ts_num(), ts_den());
            }
        } else {                                  /* SAMPLING MODE */
            s_free_mode = (delta > 0);
        }
        break;
    }
    default:
        break;
    }
    /* A type switch can shrink the item list — keep the cursor in range. */
    if (s_popup != SEQ_POPUP_NONE && s_popup_item >= popup_item_count())
        s_popup_item = (uint8_t)(popup_item_count() - 1);
    seq_page_request_refresh();
}

/* ═══════════════════════════════════════════════
 *  Recording / editing
 * ═══════════════════════════════════════════════ */

static int evt_find_key(uint8_t t, uint16_t step, uint8_t key)
{
    for (int s = 0; s < SEQ_EVTS_PER_STEP; s++) {
        seq_evt_t *e = evt_at(t, step, (uint8_t)s);
        if (e && e->key == key) return s;
    }
    return -1;
}

static int evt_find_free(uint8_t t, uint16_t step)
{
    for (int s = 0; s < SEQ_EVTS_PER_STEP; s++) {
        seq_evt_t *e = evt_at(t, step, (uint8_t)s);
        if (e && e->key == 0xFF) return s;
    }
    return -1;
}

/** STOP-mode edit: toggle the key's event at the cursor step. */
static void edit_toggle(uint8_t t, uint8_t key, uint8_t vel)
{
    uint16_t step = s_tracks[t].head;
    int outcome = -1;   /* -1 = slots full, 0 = removed, 1 = added */

    portENTER_CRITICAL(&s_mux);
    int idx = evt_find_key(t, step, key);
    if (idx >= 0) {
        /* Remove every event of this key at the step. */
        for (int s = 0; s < SEQ_EVTS_PER_STEP; s++) {
            seq_evt_t *e = evt_at(t, step, (uint8_t)s);
            if (e && e->key == key) {
                e->key   = 0xFF;
                e->tick  = 0;
                e->dur   = 0;
                e->flags = 0;
            }
        }
        outcome = 0;
    } else {
        int slot = evt_find_free(t, step);
        if (slot >= 0) {
            seq_evt_t *e = evt_at(t, step, (uint8_t)slot);
            e->key   = key;
            e->tick  = 0;
            e->dur   = (uint16_t)ticks_per_step();
            e->vel   = vel ? vel : 100;
            e->flags = 1;
            outcome = 1;
        }
    }
    portEXIT_CRITICAL(&s_mux);

    /* Logging must stay outside the critical section (it takes locks). */
    if (outcome == 0)
        ESP_LOGI(TAG, "T%u S%u: remove key %u", (unsigned)(t + 1),
                 (unsigned)step, (unsigned)key);
    else if (outcome == 1)
        ESP_LOGI(TAG, "T%u S%u: add key %u", (unsigned)(t + 1),
                 (unsigned)step, (unsigned)key);
    else
        ESP_LOGW(TAG, "T%u S%u: event slots full", (unsigned)(t + 1),
                 (unsigned)step);
    seq_page_request_refresh();
}

/** REC capture on note-on.  A key that already sits on this step is taken
 *  back out instead of being stored twice, so a rolling take erases as well
 *  as writes — press the wrong key and press it again to undo it. */
static void record_key_on(uint8_t t, uint8_t key, uint8_t vel)
{
    uint16_t step = s_tracks[t].head;
    uint32_t tps  = ticks_per_step();
    uint8_t  tick = 0;

    if (s_free_mode) {
        int64_t base = s_step_us;
        int64_t off  = (esp_timer_get_time() - base + (int64_t)(seq_us_per_tick() / 2))
                       / (int64_t)seq_us_per_tick();
        if (off < 0) off = 0;
        if (off > (int64_t)(tps - 1)) off = (int64_t)(tps - 1);
        tick = (uint8_t)off;
    }

    bool ok = false, erased = false;
    portENTER_CRITICAL(&s_mux);
    if (evt_find_key(t, step, key) >= 0) {
        for (int s = 0; s < SEQ_EVTS_PER_STEP; s++) {
            seq_evt_t *e = evt_at(t, step, (uint8_t)s);
            if (e && e->key == key) {
                e->key   = 0xFF;
                e->tick  = 0;
                e->dur   = 0;
                e->flags = 0;
            }
        }
        s_rec_key_active[key] = false;
        erased = true;
    } else {
        int slot = evt_find_free(t, step);
        if (slot >= 0) {
            seq_evt_t *e = evt_at(t, step, (uint8_t)slot);
            e->key   = key;
            e->tick  = tick;
            e->dur   = (uint16_t)(s_free_mode ? 1 : tps);
            e->vel   = vel ? vel : 100;
            e->flags = s_free_mode ? 0 : 1;
            s_rec_key_active[key] = true;
            s_rec_key_track[key]  = t;
            s_rec_key_step[key]   = step;
            s_rec_key_slot[key]   = (uint8_t)slot;
            s_rec_key_us[key]     = esp_timer_get_time();
            ok = true;
        }
    }
    portEXIT_CRITICAL(&s_mux);
    if (erased)
        ESP_LOGI(TAG, "T%u S%u: cancel key %u (REC)", (unsigned)(t + 1),
                 (unsigned)step, (unsigned)key);
    else if (!ok)
        ESP_LOGW(TAG, "T%u S%u: event slots full (REC)", (unsigned)(t + 1),
                 (unsigned)step);
    seq_page_request_refresh();
}

/** REC capture on note-off — finalize the held duration. */
static void record_key_off(uint8_t key)
{
    if (!s_rec_key_active[key]) return;
    uint8_t  t    = s_rec_key_track[key];
    uint16_t step = s_rec_key_step[key];
    uint8_t  slot = s_rec_key_slot[key];
    int64_t  held = esp_timer_get_time() - s_rec_key_us[key];

    uint32_t dur;
    if (s_free_mode) {
        uint32_t tpt = seq_us_per_tick();
        dur = (uint32_t)((held + (int64_t)tpt / 2) / (int64_t)tpt);
        if (dur < 1) dur = 1;
    } else {
        /* Quantized: duration snaps to whole steps, minimum one step. */
        uint32_t tps = ticks_per_step();
        uint32_t step_us = (uint32_t)((uint64_t)tps * seq_us_per_tick());
        uint32_t steps = (uint32_t)((held + step_us / 2) / step_us);
        if (steps < 1) steps = 1;
        dur = steps * tps;
    }
    if (dur > 65535u) dur = 65535u;

    portENTER_CRITICAL(&s_mux);
    seq_evt_t *e = evt_at(t, step, slot);
    if (e && e->key == key) e->dur = (uint16_t)dur;
    s_rec_key_active[key] = false;
    portEXIT_CRITICAL(&s_mux);
    seq_page_request_refresh();
}

/* ═══════════════════════════════════════════════
 *  Transport
 * ═══════════════════════════════════════════════ */

static void transport_stop(void)
{
    midi_clock_out_stop();
    s_transport = SEQ_TRANSPORT_STOP;
    s_rec_armed = false;
    s_start_pending = false;
    micro_clear();
    sound_comm_send(CMD_ALL_NOTES_OFF, NULL, 0);
    for (int k = 0; k < SEQ_KEYS; k++) {
        if (s_rec_key_active[k]) record_key_off((uint8_t)k);
    }
    /* Stopped means rewound: the heads sit on step one again, so the next
     * start (and the grid the user sees) is aligned. */
    heads_rewind();
    dial_sync_to_head();
    seq_page_request_refresh();
    ESP_LOGI(TAG, "STOP @ T%u S%u", (unsigned)(s_sel_track + 1),
             (unsigned)s_tracks[s_sel_track].head);
}

static void transport_start(seq_transport_t t)
{
    /* The first step lands on the next 16th-note pulse: tell Board C which
     * tick that is, for a host to follow. */
    midi_clock_out_start((uint8_t)ticks_per_step());
    s_transport = t;
    s_rec_armed = false;
    s_start_pending = true;
    s_step_us = esp_timer_get_time();
    micro_clear();
    /* A step audition may still be sounding; its note-off lived in the queue
     * that micro_clear() just dropped, so release it here instead. */
    sound_comm_send(CMD_ALL_NOTES_OFF, NULL, 0);
    /* Start all four patterns from their first step, together. */
    heads_rewind();
    dial_sync_to_head();
    ESP_LOGI(TAG, "%s — armed for next beat", t == SEQ_TRANSPORT_REC ? "REC" : "PLAY");
    seq_page_request_refresh();
}

static void transport_toggle(void)
{
    if (s_transport == SEQ_TRANSPORT_STOP) {
        transport_start(SEQ_TRANSPORT_PLAY);
    } else {
        transport_stop();
    }
}

void seq_midi_transport(mclk_act_t act)
{
    if (mode_nav_is_active()) return;
    switch (act) {
    case MCLK_START:
        transport_start(SEQ_TRANSPORT_PLAY);      /* from the top, on the grid */
        break;
    case MCLK_CONTINUE:
        /* Where the heads are: the next step pulse moves them on. */
        s_transport = SEQ_TRANSPORT_PLAY;
        s_rec_armed = false;
        s_start_pending = false;
        seq_page_request_refresh();
        break;
    case MCLK_STOP:
        transport_stop();
        break;
    case MCLK_NONE:
        break;
    }
}

/** REC from a standstill does not roll straight away: it waits on the first
 *  key press, which starts the take on the beat.  The heads are parked at
 *  step one so that key lands at the top of the pattern. */
static void rec_arm(void)
{
    s_rec_armed = true;
    s_start_pending = false;
    micro_clear();
    sound_comm_send(CMD_ALL_NOTES_OFF, NULL, 0);
    heads_rewind();
    dial_sync_to_head();
    ESP_LOGI(TAG, "REC ARMED — first key starts the take");
    seq_page_request_refresh();
}

static void rec_toggle(void)
{
    if (s_transport == SEQ_TRANSPORT_REC) {
        transport_stop();                    /* REC again: stop, not play */
    } else if (s_transport == SEQ_TRANSPORT_PLAY) {
        s_transport = SEQ_TRANSPORT_REC;     /* dub over playback */
        ESP_LOGI(TAG, "REC ON (dub over playback)");
        seq_page_request_refresh();
    } else if (s_rec_armed) {
        s_rec_armed = false;                 /* second tap disarms */
        ESP_LOGI(TAG, "REC OFF — disarmed");
        seq_page_request_refresh();
    } else {
        rec_arm();
    }
}

/* ═══════════════════════════════════════════════
 *  Clearing
 * ═══════════════════════════════════════════════ */

static void clear_track(uint8_t t)
{
    portENTER_CRITICAL(&s_mux);
    uint32_t total = (uint32_t)s_steps_cap * SEQ_EVTS_PER_STEP;
    for (uint32_t i = 0; i < total; i++) {
        s_tracks[t].ev[i].key   = 0xFF;
        s_tracks[t].ev[i].tick  = 0;
        s_tracks[t].ev[i].dur   = 0;
        s_tracks[t].ev[i].flags = 0;
    }
    portEXIT_CRITICAL(&s_mux);
    /* The head stays where it is: clearing the notes of one track must not
     * knock that track out of step with the other three. */
    micro_clear();
    sound_comm_send(CMD_ALL_NOTES_OFF, NULL, 0);
    ESP_LOGI(TAG, "Track %u cleared", (unsigned)(t + 1));
    seq_page_request_refresh();
}

static void clear_all(void)
{
    for (uint8_t t = 0; t < SEQ_TRACKS; t++) {
        portENTER_CRITICAL(&s_mux);
        uint32_t total = (uint32_t)s_steps_cap * SEQ_EVTS_PER_STEP;
        for (uint32_t i = 0; i < total; i++) {
            s_tracks[t].ev[i].key   = 0xFF;
            s_tracks[t].ev[i].tick  = 0;
            s_tracks[t].ev[i].dur   = 0;
            s_tracks[t].ev[i].flags = 0;
        }
        portEXIT_CRITICAL(&s_mux);
    }
    micro_clear();
    heads_rewind();
    dial_sync_to_head();
    sound_comm_send(CMD_ALL_NOTES_OFF, NULL, 0);
    ESP_LOGI(TAG, "All tracks cleared");
    seq_page_request_refresh();
}

/* Remote-test hook: the harness wipes the sequencer after every flash so it
 * can rebuild a known pattern from scratch. */
void seq_debug_clear_all(void)
{
    clear_all();
}

/** M0's position in centidegrees 0..35999, or -1 when unknown.  The plain
 *  getter only gives whole degrees, which is too coarse for the thresholds
 *  below. */
static int32_t m0_angle_cd(void)
{
    float deg = 0.0f;
    if (motor_comm_get_angle_f(0, &deg) != ESP_OK) return -1;
    int32_t cd = (int32_t)(deg * 100.0f + 0.5f);
    return cd % 36000;
}

/** True when an angle belongs to the track half — the half starts at 0°, but
 *  a disc resting a fraction short of it (the detent spring does not hold it
 *  exactly on centre) still points at T1, so the last few degrees before 360°
 *  count as track too.  The FX grid has no notch there: its last one, PAN, is
 *  15° further back, so nothing is taken from it. */
static bool m0_track_angle(int32_t cd)
{
    return cd < SEQ_M0_HAND_CD || cd >= (36000 - SEQ_M0_EDGE_CD);
}

/** True while the knob stands in the track half.  The halves meet at 180°,
 *  which is a detent on both grids, so the zone is a Schmitt trigger: the
 *  track half hands the knob over slightly *before* the line, while the disc
 *  is still on the way into that seam detent — that way one click right from
 *  T4 lands on the FX grid's first notch (ATK, which sits at 180°) instead of
 *  on the seam.  The FX half only takes the knob back once it is left of its
 *  own last free notch, low enough that the 45° track grid snaps it onto T4
 *  rather than back onto the seam. */
static bool m0_is_track_zone(void)
{
    bool in_track = (s_m0_detents == SEQ_M0_TRACK_DETENTS);
    int32_t a = m0_angle_cd();
    if (a < 0) return in_track;                     /* unknown: stay put */
    if (in_track) return m0_track_angle(a);
    return (a < SEQ_M0_RELEASE_CD) || (a >= (36000 - SEQ_M0_EDGE_CD));
}

/** Match M0's detent count to the half the knob is standing in.  Returns true
 *  when the count changed: every notch is renumbered then, so the caller must
 *  drop the frame it holds (it still carries the old numbering) and let the
 *  next one re-establish the position. */
static bool m0_apply_detents(void)
{
    uint16_t want = m0_is_track_zone() ? SEQ_M0_TRACK_DETENTS : SEQ_M0_DETENTS;
    if (want == s_m0_detents) return false;
    int64_t now = esp_timer_get_time();
    if ((now - s_m0_base_us) < SEQ_M0_BASE_MIN_US) return false;   /* debounce */
    s_m0_base_us    = now;
    s_m0_detents    = want;
    s_m0_notch_last = 0xFF;          /* new numbering: re-learn, never delta */
    motor_comm_set_detents(0, want);
    ESP_LOGI(TAG, "M0 detents -> %u (%s half) at %d cd", (unsigned)want,
             want == SEQ_M0_TRACK_DETENTS ? "track" : "fx",
             (int)m0_angle_cd());
    return true;
}

/* ═══════════════════════════════════════════════
 *  Notches
 * ═══════════════════════════════════════════════ */

static void m0_notch_update(uint8_t notch)
{
    if (s_notch_log_left > 0) {
        s_notch_log_left--;
        ESP_LOGI(TAG, "M0 frame %u cd=%d det=%u gate=%d tgt=%u dt=%lldms",
                 (unsigned)notch, (int)m0_angle_cd(), (unsigned)s_m0_detents,
                 (int)s_m0_drive_active, (unsigned)s_m0_drive_notch,
                 (long long)((esp_timer_get_time() - s_m0_drive_us) / 1000));
    }

    /* Frames from our own drive (mode entry / track-select snap) are echoes;
     * see the M1 path above for why the guard is time based. */
    if (s_m0_drive_active) {
        if ((esp_timer_get_time() - s_m0_drive_us) < SEQ_M0_SETTLE_US) return;
        s_m0_drive_active = false;
        /* Fall through: disc settled, treat this frame normally. */
    }

    /* The half the knob is in picks the grid; a switch renumbers every notch,
     * so this frame (old numbering) only drops the old position. */
    if (m0_apply_detents()) return;
    if (notch >= s_m0_detents) return;   /* stale frame from the other grid */

    bool track_half = (s_m0_detents == SEQ_M0_TRACK_DETENTS);
    uint8_t prev = s_m0_notch_last;
    s_m0_notch_last = notch;

    if (s_popup != SEQ_POPUP_NONE) {
        if (s_popup == SEQ_POPUP_FX) {
            /* M0 = track (left half) / FX type (right half), like the main
             * page: one click per track, two per FX parameter. */
            if (track_half) {
                if (notch < SEQ_M0_TRACK_CLICKS) {
                    uint8_t trk = notch;
                    if (trk != s_sel_track) {
                        s_sel_track  = trk;
                        s_m0_fx_zone = false;
                        s_assign_key = 0;
                        s_dial_pos   = s_tracks[trk].head;
                        dial_sync_to_head();
                    }
                }
            } else if (notch >= SEQ_M0_FX_FIRST) {
                uint8_t fx = (uint8_t)((notch - SEQ_M0_FX_FIRST) / 2);
                s_m0_fx_zone = true;
                s_sel_fx     = fx;
                s_popup_item = fx;
            }
        } else {
            /* TRACK/MASTER popups: M0 steps through the item list. */
            int d = 0;
            if (prev != 0xFF && notch != prev) {
                d = (int)notch - (int)prev;
                if (prev == s_m0_detents - 1 && notch == 0)      d = 1;
                else if (prev == 0 && notch == s_m0_detents - 1) d = -1;
                else if (d >  (int)s_m0_detents / 2) d -= s_m0_detents;
                else if (d < -(int)s_m0_detents / 2) d += s_m0_detents;
            }
            if (d == 0) return;   /* echo of a frame we already applied */
            popup_item_move(d);   /* refreshes the page itself */
        }
        return;
    }

    bool changed = false;
    if (track_half) {
        if (notch < SEQ_M0_TRACK_CLICKS) {
            uint8_t trk = notch;
            bool was_fx = s_m0_fx_zone;
            s_m0_fx_zone = false;
            if (trk != s_sel_track) {
                s_sel_track = trk;
                s_dial_pos  = s_tracks[trk].head;
                m1_detents_apply(false, false);  /* new track, new loop length */
                dial_sync_to_head();
                changed = true;
                ESP_LOGI(TAG, "Track select -> T%u (%u bars, %u steps, M1 %u det)",
                         (unsigned)(trk + 1), (unsigned)s_tracks[trk].bars,
                         (unsigned)track_loop(trk), (unsigned)s_m1_detents);
            } else if (was_fx) {
                changed = true;
            }
        }
    } else if (notch >= SEQ_M0_FX_FIRST) {
        uint8_t fx = (uint8_t)((notch - SEQ_M0_FX_FIRST) / 2);
        bool was_fx = s_m0_fx_zone;
        s_m0_fx_zone = true;
        if (fx != s_sel_fx) {
            ESP_LOGI(TAG, "FX select -> %s", seq_fx_name(fx));
            s_sel_fx = fx;
            changed = true;
        } else if (!was_fx) {
            changed = true;
        }
    }
    /* Motor frames arrive many times a second; repaint only when the knob
     * actually moved something (the rest is echo). */
    if (changed) seq_page_request_refresh();
}

static void m1_notch_update(uint8_t notch)
{
    uint16_t det = s_m1_detents ? s_m1_detents : 1;
    if (notch >= det) notch %= det;

    if (s_notch_log_left > 0) {
        s_notch_log_left--;
        ESP_LOGI(TAG, "M1 frame %u gate=%d tgt=%u last=%u dt=%lldms",
                 (unsigned)notch, (int)s_drive_active,
                 (unsigned)s_drive_notch, (unsigned)s_dial_notch,
                 (long long)((esp_timer_get_time() - s_drive_us) / 1000));
    }

    if (s_drive_active) {
        if ((esp_timer_get_time() - s_drive_us) < s_drive_settle_us) {
            s_dial_notch = notch;    /* still moving: track, never interpret */
            return;
        }
        /* Settled: adopt where the disc came to rest and read no turn out of
         * it.  Status frames skipped during the move, motor ringing, and the
         * soft fine-spacing spring all leave the disc a fraction of a detent
         * off the commanded spot, so a delta here would drag the head along
         * with our own motion.  A hand on the disc shows up in the frames
         * that follow. */
        s_drive_active = false;
        s_dial_notch = notch;
        return;
    }

    int delta = 0;
    if (s_dial_notch != 0xFF && notch != s_dial_notch) {
        delta = m1_notch_delta((int)s_dial_notch, (int)notch, det);
    }
    s_dial_notch = notch;

    if (delta == 0) return;

    if (s_popup != SEQ_POPUP_NONE) {
        popup_adjust(delta);     /* M1 = value knob in every popup */
        return;
    }

    uint16_t before = s_tracks[s_sel_track].head;
    dial_apply_delta(m1_detents_to_steps(delta));

    /* Stopped: audition the step the dial landed on — every track's notes at
     * the step its own head now sits on, so the whole position of the
     * pattern can be heard while editing without starting the transport.
     * Every event plays, with its own length. */
    if (s_transport == SEQ_TRANSPORT_STOP &&
        s_tracks[s_sel_track].head != before) {
        for (uint8_t t = 0; t < SEQ_TRACKS; t++) {
            fire_step(t, s_tracks[t].head);
        }
    }
}

void seq_update_notches(uint8_t m0_notch, uint8_t m1_notch)
{
    m0_notch_update(m0_notch);
    m1_notch_update(m1_notch);
}

/* ═══════════════════════════════════════════════
 *  Beat pulse
 * ═══════════════════════════════════════════════ */

/* Board C's pulse grid is 16th notes (12 ticks at PPQ 48) for both pages:
 * each pulse is one step on the sequencer page and on the drum looper. */
static void push_pattern_len(void)
{
    sound_comm_set_pattern_len(16, 12);
}

void seq_on_beat_pulse(uint8_t step, uint8_t total_steps)
{
    s_last_pulse_us = esp_timer_get_time();
    s_resync_attempts = 0;

    if (s_pulse_log_left > 0) {
        s_pulse_log_left--;
        ESP_LOGI(TAG, "PULSE %u (log %u left)", step,
                 (unsigned)s_pulse_log_left);
    }
    if (total_steps != 16) {
        push_pattern_len();   /* Board C rebooted? re-push */
        sound_comm_set_bpm(s_bpm);
    }
    if (mode_nav_is_active()) return;
    if (s_transport == SEQ_TRANSPORT_STOP) return;

    /* One pulse is one step (a 16th note). */
    s_step_us = esp_timer_get_time();

    for (uint8_t t = 0; t < SEQ_TRACKS; t++) {
        uint16_t loop = track_loop(t);
        uint16_t head = s_tracks[t].head;
        if (!s_start_pending) {
            head = (uint16_t)((head + 1) % loop);
            s_tracks[t].head = head;
        }
        fire_step(t, head);
    }
    s_start_pending = false;

    dial_sync_to_head();
    seq_page_request_refresh();
}

/* ═══════════════════════════════════════════════
 *  Keys
 * ═══════════════════════════════════════════════ */

void seq_key_event(uint8_t note, uint8_t velocity, bool on)
{
    if (note < 60 || note > 72) return;
    uint8_t key = (uint8_t)(note - 60);

    /* KEYS assignment sub-mode: a key press selects its target. */
    if (s_popup == SEQ_POPUP_TRACK &&
        s_popup_item == 2 &&
        s_tracks[s_sel_track].type == SEQ_TRACK_SAMPLER) {
        if (on) {
            s_assign_key = (int8_t)key;
            track_key_sound(s_sel_track, true, key, velocity);
            seq_page_request_refresh();
        } else {
            track_key_sound(s_sel_track, false, key, 0);
        }
        return;
    }

    uint8_t t = s_sel_track;
    if (on) {
        /* Armed take: this key starts the clock and is written at the top of
         * the pattern.  It is not auditioned — the grid fires it on the next
         * beat, and a second trigger a beat later would sound as a flam.  A
         * popup owns the keys while it is open, so it holds the trigger. */
        if (s_rec_armed && s_popup == SEQ_POPUP_NONE) {
            transport_start(SEQ_TRANSPORT_REC);
            record_key_on(t, key, velocity);
            return;
        }
        track_key_sound(t, true, key, velocity);
        if (s_popup == SEQ_POPUP_NONE) {
            if (s_transport == SEQ_TRANSPORT_REC) {
                record_key_on(t, key, velocity);
            } else if (s_transport == SEQ_TRANSPORT_STOP) {
                edit_toggle(t, key, velocity);
            }
        }
    } else {
        track_key_sound(t, false, key, 0);
        if (s_transport == SEQ_TRANSPORT_REC) record_key_off(key);
    }
}

/* ═══════════════════════════════════════════════
 *  AUX handling (double-tap / hold)
 * ═══════════════════════════════════════════════ */

static void aux_press(uint8_t i)
{
    seq_aux_t *a = &s_aux[i];
    a->second = (a->state == 2);   /* second tap landing */
    a->state  = 1;
    a->hold_fired = false;
    a->t_press = esp_timer_get_time();
    if (a->second) {
        /* Cancel the pending single-tap action. */
        a->t_release = 0;
    }
}

static void aux_action_single(uint8_t i)
{
    /* A popup owns the panel until it is dismissed, so a single tap of any
     * AUX button closes it — no double-tap needed for that.  Double-tapping
     * a different button still switches straight to that popup. */
    if (s_popup != SEQ_POPUP_NONE) {
        popup_set(SEQ_POPUP_NONE);
        return;
    }
    switch (i) {
    case 0:
        /* AUX1 tap: mute the track the wheel is on (double-tap opens the FX
         * popup, hold clears the track). */
        seq_toggle_track_mute(s_sel_track);
        break;
    case 1:
        transport_toggle();
        break;
    case 2:
        rec_toggle();
        break;
    default: break;
    }
}

static void aux_action_double(uint8_t i)
{
    switch (i) {
    case 0: popup_set(SEQ_POPUP_FX);     break;
    case 1: popup_set(SEQ_POPUP_TRACK);  break;
    case 2: popup_set(SEQ_POPUP_MASTER); break;
    default: break;
    }
}

static void aux_action_hold(uint8_t i)
{
    switch (i) {
    case 0: clear_track(s_sel_track); break;
    case 2: clear_all();              break;
    default: break;                   /* AUX2 hold: unused */
    }
}

void seq_aux1_press(void) { aux_press(0); }
void seq_aux2_press(void) { aux_press(1); }
void seq_aux3_press(void) { aux_press(2); }

static void aux_poll_one(uint8_t i, bool pressed)
{
    seq_aux_t *a = &s_aux[i];
    int64_t now = esp_timer_get_time();

    if (a->state == 1) {
        if (!pressed) {
            if (a->hold_fired) {
                a->state = 0;
            } else if (a->second) {
                a->state = 0;
                aux_action_double(i);
            } else {
                a->state = 2;
                a->t_release = now;
            }
        } else if (!a->hold_fired &&
                   (now - a->t_press) >= (int64_t)SEQ_AUX_HOLD_MS * 1000) {
            a->hold_fired = true;
            aux_action_hold(i);
        }
    } else if (a->state == 2) {
        if ((now - a->t_release) >= (int64_t)SEQ_AUX_DOUBLE_MS * 1000) {
            a->state = 0;
            aux_action_single(i);
        }
    }
}

/* ═══════════════════════════════════════════════
 *  Lifecycle
 * ═══════════════════════════════════════════════ */

/* Defaults, applied once: every track is a 1-bar NOTES track on patch 0
 * (Junos "Brass Set 1"); FX start at "untouched" values. */
static void defaults_init(void)
{
    static bool done;
    if (done) return;
    done = true;
    for (uint8_t t = 0; t < SEQ_TRACKS; t++) {
        s_tracks[t].type   = SEQ_TRACK_NOTES;
        s_tracks[t].bars   = 1;
        s_tracks[t].octave = 0;
        s_tracks[t].patch  = 0;
        s_tracks[t].volume = 127;
        s_tracks[t].muted  = false;
        s_tracks[t].fx[SEQ_FX_ATK]   = 0;
        s_tracks[t].fx[SEQ_FX_LPF]   = 127;
        s_tracks[t].fx[SEQ_FX_HPF]   = 0;
        s_tracks[t].fx[SEQ_FX_PITCH] = 64;
        s_tracks[t].fx[SEQ_FX_REL]   = 0;
        s_tracks[t].fx[SEQ_FX_PAN]   = 64;
        for (int k = 0; k < SEQ_KEYS; k++) {
            s_tracks[t].kit[k].kind = SEQ_KIT_NONE;
            s_tracks[t].kit[k].val  = 0;
            s_tracks[t].kit[k].bank = 0xFF;
        }
    }
}

/* ═══════════════════════════════════════════════
 *  Persistence — the take survives a power cycle
 * ═══════════════════════════════════════════════
 * Settings and the pattern both live in one NVS blob.  The pattern is
 * variable length (up to 2376 steps x 13 events per track), so it is written
 * into a fixed budget instead of a struct: whatever does not fit is dropped
 * and the track is flagged, because a settings-only save is better than a
 * failed write.  Saves are debounced — the wheels change state continuously
 * and NVS is flash. */
#define SEQ_NVS_KEY        "seq1"
#define SEQ_NVS_VER        2              /* v2: one step = one 16th note  */
#define SEQ_NVS_VER_BEAT   1              /* v1: one step = one beat       */
#define SEQ_NVS_MAX        10240          /* bytes of blob we will write   */
#define SEQ_SAVE_IDLE_US   1500000LL      /* write once the user settles   */
#define SEQ_SUM_PERIOD_US   250000LL      /* how often the state is hashed */

typedef struct { uint8_t *p; size_t n, cap; bool full; } seq_wr_t;
typedef struct { const uint8_t *p; size_t n, cap; bool bad; } seq_rd_t;

static void wr8(seq_wr_t *w, uint8_t v)
{
    if (w->n < w->cap) w->p[w->n++] = v; else w->full = true;
}
static void wr16(seq_wr_t *w, uint16_t v)
{
    wr8(w, (uint8_t)(v & 0xFF));
    wr8(w, (uint8_t)(v >> 8));
}
static uint8_t rd8(seq_rd_t *r)
{
    if (r->n >= r->cap) { r->bad = true; return 0; }
    return r->p[r->n++];
}
static uint16_t rd16(seq_rd_t *r)
{
    uint16_t lo = rd8(r), hi = rd8(r);
    return (uint16_t)(lo | (uint16_t)(hi << 8));
}

static bool     s_state_dirty;
static int64_t  s_state_dirty_us;
static int64_t  s_state_sum_us;
static uint32_t s_state_sum;
static bool     s_state_restored;

/** Cheap hash of everything worth saving, used to notice a change without
 *  sprinkling mark-dirty calls through every edit path. */
static uint32_t seq_state_sum(void)
{
    uint32_t h = 2166136261u;
#define MIXB(v) do { h = (h ^ (uint8_t)(v)) * 16777619u; } while (0)
    MIXB(s_sel_track);
    MIXB(s_bpm); MIXB((uint16_t)s_bpm >> 8);
    MIXB(s_ts_idx);
    MIXB(s_free_mode ? 1 : 0);
    for (uint8_t t = 0; t < SEQ_TRACKS; t++) {
        const seq_track_t *tr = &s_tracks[t];
        MIXB(tr->type); MIXB(tr->bars); MIXB(tr->octave);
        MIXB(tr->patch); MIXB((uint16_t)tr->patch >> 8);
        MIXB(tr->volume); MIXB(tr->muted ? 1 : 0);
        for (int i = 0; i < SEQ_FX_COUNT; i++) MIXB(tr->fx[i]);
        for (int k = 0; k < SEQ_KEYS; k++) {
            MIXB(tr->kit[k].kind);
            MIXB(tr->kit[k].val); MIXB((uint16_t)tr->kit[k].val >> 8);
            MIXB(tr->kit[k].bank);
        }
        uint16_t loop = track_loop(t);
        MIXB(loop); MIXB(loop >> 8);
        for (uint16_t st = 0; st < loop; st++) {
            for (int sl = 0; sl < SEQ_EVTS_PER_STEP; sl++) {
                const seq_evt_t *e = evt_at(t, st, (uint8_t)sl);
                if (!e || e->key == 0xFF) continue;
                MIXB(e->key); MIXB(e->vel); MIXB(e->tick); MIXB(e->flags);
                MIXB(e->dur); MIXB(e->dur >> 8);
            }
        }
    }
#undef MIXB
    return h;
}

/** The blob buffer is 10 KB — too much to keep in DRAM for a write that
 *  happens when the user pauses, so it is borrowed from PSRAM per call. */
static uint8_t *state_buf_get(void)
{
    uint8_t *b = heap_caps_malloc(SEQ_NVS_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!b) b = malloc(SEQ_NVS_MAX);
    return b;
}

static void seq_state_save(void)
{
    uint8_t *buf = state_buf_get();
    if (!buf) return;
    seq_wr_t w = { buf, 0, SEQ_NVS_MAX, false };

    wr8(&w, SEQ_NVS_VER);
    wr8(&w, s_sel_track);
    wr16(&w, s_bpm);
    wr8(&w, s_ts_idx);
    wr8(&w, s_free_mode ? 1 : 0);

    uint32_t steps_saved = 0;
    bool truncated = false;
    for (uint8_t t = 0; t < SEQ_TRACKS; t++) {
        const seq_track_t *tr = &s_tracks[t];
        wr8(&w, tr->type);
        wr8(&w, tr->bars);
        wr8(&w, (uint8_t)tr->octave);
        wr16(&w, tr->patch);
        wr8(&w, tr->volume);
        wr8(&w, tr->muted ? 1 : 0);
        for (int i = 0; i < SEQ_FX_COUNT; i++) wr8(&w, tr->fx[i]);
        for (int k = 0; k < SEQ_KEYS; k++) {
            wr8(&w, tr->kit[k].kind);
            wr16(&w, tr->kit[k].val);
            wr8(&w, tr->kit[k].bank);
        }
        /* Event block: the step count first, then one run of events per step.
         * A run that would not fit stops the track here and sets the flag. */
        size_t at = w.n;
        wr16(&w, 0);                       /* patched in below */
        wr8(&w, 0);
        uint16_t loop = track_loop(t);
        uint16_t done = 0;
        for (uint16_t st = 0; st < loop; st++) {
            uint8_t cnt = 0;
            for (int sl = 0; sl < SEQ_EVTS_PER_STEP; sl++) {
                const seq_evt_t *e = evt_at(t, st, (uint8_t)sl);
                if (e && e->key != 0xFF) cnt++;
            }
            if (w.n + 1u + (size_t)cnt * 6u > w.cap) { truncated = true; break; }
            wr8(&w, cnt);
            for (int sl = 0; sl < SEQ_EVTS_PER_STEP; sl++) {
                const seq_evt_t *e = evt_at(t, st, (uint8_t)sl);
                if (!e || e->key == 0xFF) continue;
                wr8(&w, e->key);
                wr8(&w, e->tick);
                wr16(&w, e->dur);
                wr8(&w, e->vel);
                wr8(&w, e->flags);
            }
            done++;
        }
        if (at + 3 <= w.cap) {
            buf[at]     = (uint8_t)(done & 0xFF);
            buf[at + 1] = (uint8_t)(done >> 8);
            buf[at + 2] = truncated ? 1 : 0;
        }
        steps_saved += done;
    }

    nvs_handle_t h;
    if (nvs_open("synth", NVS_READWRITE, &h) != ESP_OK) { free(buf); return; }
    esp_err_t err = nvs_set_blob(h, SEQ_NVS_KEY, buf, w.n);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    free(buf);
    s_state_dirty = false;
    ESP_LOGI(TAG, "state saved (%s, %u B, %u steps%s): BPM=%u TS %u/%u",
             err == ESP_OK ? "ok" : esp_err_to_name(err), (unsigned)w.n,
             (unsigned)steps_saved, truncated ? ", truncated" : "",
             (unsigned)s_bpm, ts_num(), ts_den());
}

static void seq_state_load(void)
{
    uint8_t *buf = state_buf_get();
    if (!buf) return;
    size_t sz = SEQ_NVS_MAX;
    nvs_handle_t h;
    if (nvs_open("synth", NVS_READONLY, &h) != ESP_OK) { free(buf); return; }
    esp_err_t err = nvs_get_blob(h, SEQ_NVS_KEY, buf, &sz);
    nvs_close(h);
    if (err != ESP_OK || sz < 7) { free(buf); return; }

    seq_rd_t r = { buf, 0, sz, false };
    const uint8_t ver = rd8(&r);
    /* v2 numbers its steps in 16th notes.  A v1 blob numbered them in whole
     * beats, so its events are remapped onto the finer grid below — an old
     * take then plays at exactly the same musical times. */
    if (ver != SEQ_NVS_VER && ver != SEQ_NVS_VER_BEAT) { free(buf); return; }
    const bool beat_steps = (ver == SEQ_NVS_VER_BEAT);
    uint8_t sel = rd8(&r);
    uint16_t bpm = rd16(&r);
    uint8_t ts = rd8(&r);
    uint8_t free_mode = rd8(&r);
    if (r.bad) { free(buf); return; }

    if (bpm >= SEQ_BPM_MIN && bpm <= SEQ_BPM_MAX) s_bpm = bpm;
    if (ts < SEQ_TS_COUNT) s_ts_idx = ts;
    s_free_mode = (free_mode != 0);
    if (sel < SEQ_TRACKS) s_sel_track = sel;

    uint16_t restored = 0;
    for (uint8_t t = 0; t < SEQ_TRACKS && !r.bad; t++) {
        seq_track_t *tr = &s_tracks[t];
        tr->type   = (rd8(&r) == SEQ_TRACK_SAMPLER) ? SEQ_TRACK_SAMPLER
                                                    : SEQ_TRACK_NOTES;
        uint8_t bars = rd8(&r);
        tr->octave = (int8_t)rd8(&r);
        tr->patch  = rd16(&r);
        tr->volume = rd8(&r);
        tr->muted  = (rd8(&r) != 0);
        for (int i = 0; i < SEQ_FX_COUNT; i++) tr->fx[i] = rd8(&r);
        for (int k = 0; k < SEQ_KEYS; k++) {
            tr->kit[k].kind = rd8(&r);
            tr->kit[k].val  = rd16(&r);
            tr->kit[k].bank = rd8(&r);
        }
        if (bars < 1) bars = 1;
        if (bars > SEQ_BARS_MAX) bars = SEQ_BARS_MAX;
        tr->bars = bars;
        if (tr->octave < -2) tr->octave = -2;
        if (tr->octave >  2) tr->octave =  2;
        if (tr->volume > 127) tr->volume = 127;
        if (tr->patch > 257) tr->patch = 0;
        for (int k = 0; k < SEQ_KEYS; k++) {
            if (tr->kit[k].kind > SEQ_KIT_WAV) tr->kit[k].kind = SEQ_KIT_NONE;
        }

        /* Wipe the pattern, then replay the stored runs. */
        for (uint16_t st = 0; st < s_steps_cap; st++) {
            for (int sl = 0; sl < SEQ_EVTS_PER_STEP; sl++) {
                seq_evt_t *e = evt_at(t, st, (uint8_t)sl);
                if (e) { e->key = 0xFF; e->tick = 0; e->dur = 0;
                         e->vel = 0; e->flags = 0; }
            }
        }
        uint16_t done  = rd16(&r);
        uint8_t trunc  = rd8(&r);
        uint16_t loop  = track_loop(t);
        /* Steps saved per old step: 4 in 4/4 (one beat → four 16ths). */
        const uint16_t factor = beat_steps ? (uint16_t)(16u / ts_den()) : 1u;
        if (done > loop / factor) done = (uint16_t)(loop / factor);
        for (uint16_t st = 0; st < done && !r.bad; st++) {
            uint8_t cnt = rd8(&r);
            for (uint8_t i = 0; i < cnt && !r.bad; i++) {
                uint8_t key  = rd8(&r);
                uint8_t tick = rd8(&r);
                uint16_t dur = rd16(&r);
                uint8_t vel  = rd8(&r);
                uint8_t flg  = rd8(&r);
                if (key >= SEQ_KEYS) continue;
                uint16_t nstep = st;
                uint8_t  ntick = tick;
                if (factor > 1) {
                    /* v1: split the beat-sized step's tick offset onto the
                     * 16th-note grid (a tick stays a PPQ-48 tick, so `dur`
                     * needs no change). */
                    nstep = (uint16_t)(st * factor + tick / SEQ_TICKS_PER_STEP);
                    ntick = (uint8_t)(tick % SEQ_TICKS_PER_STEP);
                }
                seq_evt_t *e = NULL;
                for (int sl = 0; sl < SEQ_EVTS_PER_STEP; sl++) {
                    seq_evt_t *c = evt_at(t, nstep, (uint8_t)sl);
                    if (c && c->key == 0xFF) { e = c; break; }
                }
                if (!e) continue;
                e->key = key; e->tick = ntick; e->dur = dur;
                e->vel = vel; e->flags = flg;
            }
        }
        restored += done;
        if (trunc) {
            ESP_LOGW(TAG, "T%u pattern was truncated when saved (%u of %u steps)",
                     (unsigned)(t + 1), (unsigned)done, (unsigned)loop);
        }
    }

    if (r.bad) {
        ESP_LOGW(TAG, "state blob malformed - keeping what was read");
    }
    free(buf);
    s_dial_pos = s_tracks[s_sel_track].head;
    ESP_LOGI(TAG, "state restored: BPM=%u TS %u/%u %s | %u steps",
             (unsigned)s_bpm, ts_num(), ts_den(),
             s_free_mode ? "FREE" : "QNT", (unsigned)restored);
    if (beat_steps) {
        /* Re-save the remapped take as v2 once the page settles; if the
         * device resets first, the next load migrates it again. */
        s_state_dirty = true;
        s_state_dirty_us = esp_timer_get_time();
        ESP_LOGI(TAG, "state blob v1 (beat steps) migrated to 16th-note steps");
    }
}

/** Debounced save + change detection, called from the 10 ms poll. */
static void seq_state_poll(int64_t now)
{
    if (now - s_state_sum_us >= SEQ_SUM_PERIOD_US) {
        s_state_sum_us = now;
        uint32_t sum = seq_state_sum();
        if (sum != s_state_sum) {
            s_state_sum = sum;
            s_state_dirty = true;
            s_state_dirty_us = now;
        }
    }
    if (s_state_dirty && now - s_state_dirty_us >= SEQ_SAVE_IDLE_US) {
        seq_state_save();
    }
}

static void storage_alloc(void)
{
    defaults_init();
    if (s_steps_cap) return;
    size_t bytes = (size_t)SEQ_STEPS_MAX * SEQ_EVTS_PER_STEP *
                   sizeof(seq_evt_t);
    bool ok = true;
    for (uint8_t t = 0; t < SEQ_TRACKS; t++) {
        s_tracks[t].ev = (seq_evt_t *)heap_caps_malloc(
            bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_tracks[t].ev) s_tracks[t].ev = malloc(bytes);
        if (!s_tracks[t].ev) ok = false;
    }
    if (ok) {
        s_steps_cap = SEQ_STEPS_MAX;
    } else {
        /* Degraded fallback: 128 steps per track in internal RAM. */
        for (uint8_t t = 0; t < SEQ_TRACKS; t++) {
            if (s_tracks[t].ev) { free(s_tracks[t].ev); s_tracks[t].ev = NULL; }
        }
        size_t small = 128u * SEQ_EVTS_PER_STEP * sizeof(seq_evt_t);
        for (uint8_t t = 0; t < SEQ_TRACKS; t++) {
            s_tracks[t].ev = malloc(small);
            if (!s_tracks[t].ev) {
                ESP_LOGE(TAG, "pattern storage allocation failed");
                s_steps_cap = 0;
                return;
            }
        }
        s_steps_cap = 128;
        ESP_LOGW(TAG, "PSRAM unavailable — loop length capped at %u steps",
                 (unsigned)s_steps_cap);
    }
    for (uint8_t t = 0; t < SEQ_TRACKS; t++) {
        uint32_t total = (uint32_t)s_steps_cap * SEQ_EVTS_PER_STEP;
        for (uint32_t i = 0; i < total; i++) s_tracks[t].ev[i].key = 0xFF;
    }
}

/** Pin M0 to one of the two grids without consulting the angle: used by mode
 *  entry (which snaps the knob itself) and by the console hooks.  The count is
 *  always pushed to Board B, even when it did not change: the mode's motor
 *  table carries a placeholder count and re-applies it on boot, on a nav round
 *  trip and on an SFX exit, so this is what puts the sequencer's grid back. */
static void m0_set_grid(bool track_half)
{
    uint16_t want = track_half ? SEQ_M0_TRACK_DETENTS : SEQ_M0_DETENTS;
    if (want == s_m0_detents) {
        motor_comm_set_detents(0, want);
        return;
    }
    s_m0_base_us    = esp_timer_get_time();
    s_m0_detents    = want;
    s_m0_notch_last = 0xFF;
    motor_comm_set_detents(0, want);
}

static void apply_m0(void)
{
    int32_t cd = m0_angle_cd();
    bool have = (cd >= 0);

    motor_comm_set_mode(0, MOTOR_MODE_DETENT);
    /* Keep the knob where it is and snap it onto the grid of its own half —
     * never teleport it across the dial.  The zone test is the same one the
     * notch path uses, so a knob parked just below the line (a resting FX
     * notch) is not yanked back into the track half.  With no position to go
     * by, fall back to the selected track's grid. */
    if (have) {
        m0_set_grid(m0_track_angle(cd));
    } else {
        m0_set_grid(true);
    }
    ESP_LOGI(TAG, "M0 %u det (%s half) at %d cd",
             (unsigned)s_m0_detents,
             m0_track_angle(cd) ? "track" : "fx", (int)cd);

    uint32_t notch;
    if (have) {
        notch = ((uint32_t)cd * s_m0_detents + 18000u) / 36000u;
    } else {
        notch = s_sel_track;         /* position unknown: park on the track */
    }
    notch %= s_m0_detents;
    /* Notches in the seam between the two grids stand for nothing; park on
     * the first real one (ATK) instead of leaving the knob on a dead spot. */
    if (s_m0_detents == SEQ_M0_DETENTS && notch < SEQ_M0_FX_FIRST) {
        notch = SEQ_M0_FX_FIRST;
    }
    s_m0_notch_last   = 0xFF;
    s_m0_drive_notch  = (uint8_t)notch;
    s_m0_drive_active = true;
    s_m0_drive_us     = esp_timer_get_time();
    motor_comm_set_angle(0, (uint16_t)(notch * 36000u / s_m0_detents));
}

/** Forget every loaded WAV bank.  The banks live in Board C's RAM, so a
 *  Board C reboot (or a reflash) drops them while our bookkeeping still says
 *  the slot is loaded — the key would then stay silent with nothing asking
 *  for a reload.  Called on mode entry; the load path re-requests each
 *  assigned key's slot. */
static void slot_banks_forget(void)
{
    for (int i = 0; i < SEQ_SLOT_COUNT; i++) {
        s_slot_bank[i]    = 0xFF;
        s_slot_bank_ok[i] = false;
        s_slot_fails[i]   = 0;
    }
    for (uint8_t t = 0; t < SEQ_TRACKS; t++) {
        for (int k = 0; k < SEQ_KEYS; k++) {
            if (s_tracks[t].kit[k].kind == SEQ_KIT_WAV)
                s_tracks[t].kit[k].bank = 0xFF;
        }
    }
}

void seq_card_changed(void)
{
    slot_banks_forget();              /* bank_poll re-loads */
    s_bank_load_pending = false;
    seq_page_request_refresh();
}

void seq_mode_enter(void)
{
    storage_alloc();
    slot_banks_forget();

    /* Restore once per boot, before anything is pushed to Board C, so the
     * synths are set up from the saved state rather than from the defaults. */
    if (!s_state_restored) {
        s_state_restored = true;
        seq_state_load();
        s_state_sum = seq_state_sum();
        s_state_sum_us = esp_timer_get_time();
    }

    s_transport = SEQ_TRANSPORT_STOP;
    s_rec_armed = false;
    s_start_pending = false;
    heads_rewind();
    micro_init_once();
    micro_clear();
    s_popup = SEQ_POPUP_NONE;
    s_assign_key = 0;
    for (int i = 0; i < 3; i++) {
        s_aux[i].state = 0;
        s_aux[i].second = false;
        s_aux[i].hold_fired = false;
    }
    for (int k = 0; k < SEQ_KEYS; k++) s_rec_key_active[k] = false;
    s_last_pulse_us = esp_timer_get_time();
    s_step_us = s_last_pulse_us;
    s_dial_notch = 0xFF;
    s_drive_active = false;
    s_m0_applied = false;   /* re-applied by the first poll tick */

    for (uint8_t t = 0; t < SEQ_TRACKS; t++) {
        send_track_setup(t);          /* NOTES: patch; SAMPLER: release */
        send_track_kit(t);
        send_track_fx(t);
        send_track_volume(t);         /* Board C may have rebooted */
    }

    sound_comm_drums_on();
    sound_comm_set_bpm(s_bpm);
    sound_comm_set_pattern_len(16, 12);
    sound_comm_sequencer_run(true);
    sound_comm_sequencer_clear();
    /* Board C's pitch bend is global, so the octave another page's knob left
     * parked would transpose every track here.  The sequencer has no octave
     * control of its own — always start from concert pitch. */
    {
        int8_t neutral = 0;
        sound_comm_send_fast(CMD_SET_OCTAVE, (const uint8_t *)&neutral, 1);
    }

    s_dial_pos = s_tracks[s_sel_track].head;
    m1_detents_apply(s_popup != SEQ_POPUP_NONE, true);   /* M1 = one detent per step */
    dial_sync_to_head();
    apply_m0();

    ESP_LOGI(TAG, "Entered | %u tracks | TS %u/%u | BPM %u | %s",
             (unsigned)SEQ_TRACKS, ts_num(), ts_den(), (unsigned)s_bpm,
             s_free_mode ? "FREE" : "QNT");
    seq_page_request_refresh();
}

void seq_mode_exit(void)
{
    midi_clock_out_stop();
    s_transport = SEQ_TRANSPORT_STOP;
    s_rec_armed = false;
    s_start_pending = false;
    micro_clear();
    for (int k = 0; k < SEQ_KEYS; k++) s_rec_key_active[k] = false;
    sound_comm_send(CMD_ALL_NOTES_OFF, NULL, 0);
    for (uint8_t t = 0; t < SEQ_TRACKS; t++) {
        sound_comm_seq_track_setup(t, SEQ_TRACK_OFF, 0);  /* free synths */
    }
    sound_comm_sequencer_run(false);
    sound_comm_drums_off();
    if (s_state_dirty) seq_state_save();      /* leaving the page flushes */
    ESP_LOGI(TAG, "Exit | patterns kept");
}

void seq_request_motor_resync(void)
{
    s_m0_applied = false;
}

/* ═══════════════════════════════════════════════
 *  Poll (app task, 10 ms)
 * ═══════════════════════════════════════════════ */

void seq_poll(void)
{
    int64_t now = esp_timer_get_time();

    seq_state_poll(now);

    /* ── Board C (re)boot watchdog ──
     * Every track's instrument lives on one of Board C's synths and Board C
     * only ever learns it from this page, so a reboot — or a long SD/WAV
     * scan that blocks its command task for seconds and eats the burst sent
     * at page entry — leaves the page playing the default patch while its
     * rows still show the stored numbers.  The beat sampler watches the same
     * flag; here it re-pushes the whole sequencer state once the link is
     * back.  Not the pattern: that lives on this board. */
    bool c_alive = sound_comm_is_alive();
    if (c_alive && !s_c_last_alive) {
        ESP_LOGW(TAG, "Board C (re)booted — re-sending track state");
        slot_banks_forget();          /* banks are gone; bank_poll re-loads */
        for (uint8_t t = 0; t < SEQ_TRACKS; t++) {
            send_track_setup(t);
            send_track_kit(t);
            send_track_fx(t);
            send_track_volume(t);     /* carries the mute state too */
        }
        sound_comm_drums_on();
        sound_comm_set_bpm(s_bpm);
        push_pattern_len();
        sound_comm_sequencer_run(true);
    }
    s_c_last_alive = c_alive;

    /* ── Board C clock watchdog while rolling ── */
    if (s_transport != SEQ_TRANSPORT_STOP) {
        if ((now - s_last_pulse_us) > 1500000 &&
            (now - s_last_resync_us) > 2000000) {
            s_last_resync_us = now;
            s_resync_attempts++;
            ESP_LOGW(TAG, "No pulses for >1.5s — re-arming C clock (try %u)",
                     (unsigned)s_resync_attempts);
            sound_comm_drums_on();
            sound_comm_set_bpm(s_bpm);
            push_pattern_len();
            sound_comm_sequencer_run(true);
            if (s_resync_attempts >= 3 && s_start_pending) {
                s_start_pending = false;      /* force start off-grid */
                s_step_us = now;
                for (uint8_t t = 0; t < SEQ_TRACKS; t++)
                    fire_step(t, s_tracks[t].head);
                ESP_LOGW(TAG, "Force-started (off-grid)");
            }
        }
    } else {
        s_last_pulse_us = now;
    }

    /* Re-claim the motors after the mode's motor table took over.  M0 needs its
     * sequencer role back (SAMPLE detents / DRUM free-spin later), and M1 its
     * one-detent-per-step count: the table only carries a placeholder count, so
     * boot, a nav round trip and an SFX exit would otherwise leave the disc
     * with the wrong number of clicks.  Deferred while an overlay which owns
     * the motors is on top — it would fight their role. */
    if (!s_m0_applied && !mode_nav_is_active() && !sfx_mode_is_active()) {
        s_m0_applied = true;
        apply_m0();
        m1_detents_apply(s_popup != SEQ_POPUP_NONE, true);
        dial_sync_to_head();
    }

    /* ── AUX buttons ── */
    aux_poll_one(0, s_btn_aux1_pressed);
    aux_poll_one(1, s_btn_aux2_pressed);
    aux_poll_one(2, s_btn_aux3_pressed);

    /* ── Free the M1 disc once we are done driving it ── */
    dial_release_when_idle();

    /* ── Debounced sends to Board C ── */
    for (uint8_t t = 0; t < SEQ_TRACKS; t++) {
        if (s_setup_dirty[t] && (now - s_setup_us[t]) > 300000) {
            s_setup_dirty[t] = false;
            send_track_setup(t);
        }
        if (s_kit_dirty[t] && (now - s_kit_us[t]) > 250000) {
            s_kit_dirty[t] = false;
            send_track_kit(t);
            /* Assignment settled: make sure its WAV slot has a bank. */
            for (int k = 0; k < SEQ_KEYS; k++) {
                if (s_tracks[t].kit[k].kind == SEQ_KIT_WAV)
                    ensure_slot_bank(s_tracks[t].kit[k].val);
            }
        }
        if (s_fx_dirty[t] && (now - s_fx_us[t]) > 80000) {
            s_fx_dirty[t] = false;
            send_track_fx(t);
        }
        if (s_vol_dirty[t] && (now - s_vol_us[t]) > 80000) {
            s_vol_dirty[t] = false;
            send_track_volume(t);
        }
    }
    if (s_bpm_dirty) {
        s_bpm_dirty = false;
        sound_comm_set_bpm(s_bpm);
        seq_page_request_refresh();
    }

    /* ── WAV bank loads for sampler kits ── */
    bank_poll();

    /* ── Deferred UI refresh (try-lock; retries next tick if busy) ── */
    seq_page_process_deferred();
}

/* ═══════════════════════════════════════════════
 *  UI getters
 * ═══════════════════════════════════════════════ */

seq_transport_t seq_get_transport(void) { return s_transport; }
bool seq_rec_is_armed(void) { return s_rec_armed; }
uint16_t seq_get_bpm(void) { return midi_clock_bpm(s_bpm); }
uint8_t  seq_get_ts_index(void) { return s_ts_idx; }
bool     seq_sampling_is_free(void) { return s_free_mode; }

void seq_get_ts_str(char *buf, size_t n)
{
    if (buf && n) snprintf(buf, n, "%u/%u", ts_num(), ts_den());
}

uint8_t seq_get_selected_track(void) { return s_sel_track; }
uint8_t seq_get_selected_fx(void) { return s_sel_fx; }
bool seq_m0_in_fx_zone(void) { return s_m0_fx_zone; }

seq_popup_t seq_get_popup(void) { return s_popup; }
uint8_t seq_get_popup_item(void) { return s_popup_item; }
int8_t seq_get_assign_key(void) { return s_assign_key; }

const char *seq_fx_name(uint8_t fx)
{
    static const char *names[SEQ_FX_COUNT] = {
        "ATK", "LPF", "HPF", "PITCH", "REL", "PAN"
    };
    return (fx < SEQ_FX_COUNT) ? names[fx] : "?";
}

uint8_t seq_get_fx_value(uint8_t track, uint8_t fx)
{
    if (track >= SEQ_TRACKS || fx >= SEQ_FX_COUNT) return 0;
    return s_tracks[track].fx[fx];
}

int8_t seq_get_fx_pitch_semi(uint8_t track)
{
    if (track >= SEQ_TRACKS) return 0;
    return (int8_t)fx_pitch_semi(track);
}

uint8_t seq_get_track_type(uint8_t track)
{
    return (track < SEQ_TRACKS) ? s_tracks[track].type : SEQ_TRACK_NOTES;
}

uint8_t seq_get_track_bars(uint8_t track)
{
    return (track < SEQ_TRACKS) ? s_tracks[track].bars : 1;
}

int8_t seq_get_track_octave(uint8_t track)
{
    return (track < SEQ_TRACKS) ? s_tracks[track].octave : 0;
}

uint16_t seq_get_track_patch(uint8_t track)
{
    return (track < SEQ_TRACKS) ? s_tracks[track].patch : 0;
}

uint8_t seq_get_track_volume(uint8_t track)
{
    return (track < SEQ_TRACKS) ? s_tracks[track].volume : 0;
}

bool seq_track_is_muted(uint8_t track)
{
    return (track < SEQ_TRACKS) ? s_tracks[track].muted : false;
}

/** Mute/unmute one track — the bus gain carries it, so a note already ringing
 *  stops with the tap and returns at the stored fader value when unmuted. */
void seq_track_set_mute(uint8_t track, bool muted)
{
    if (track >= SEQ_TRACKS || s_tracks[track].muted == muted) return;
    s_tracks[track].muted = muted;
    s_vol_dirty[track] = false;      /* sent now, not on the debounce tick */
    send_track_volume(track);
    ESP_LOGI(TAG, "T%u %s", (unsigned)(track + 1),
             muted ? "muted" : "unmuted");
    seq_page_request_refresh();
}

void seq_toggle_track_mute(uint8_t track)
{
    if (track >= SEQ_TRACKS) return;
    seq_track_set_mute(track, !s_tracks[track].muted);
}

/** How many keys of a SAMPLER track carry a sound (0..SEQ_KEYS). */
/* One hue per track number, shared by the page and the key LEDs: the Drum
 * Looper's first four voice-bank entries (see s_voice_bank_colors there). */
static const uint32_t s_trk_colour[SEQ_TRACKS] = {
    0x00FFCC,   /* T1 mint   — looper voice 1, Kick  */
    0xFF4466,   /* T2 red    — looper voice 2, Snare */
    0xFFD93D,   /* T3 yellow — looper voice 3, CHH   */
    0xFFAA00,   /* T4 amber  — looper voice 4, OHH   */
};
static const uint32_t s_trk_light[SEQ_TRACKS] = {
    0x44FFDD, 0xFF7799, 0xFFEE88, 0xFFCC55,   /* the looper's highlights */
};

uint32_t seq_get_track_colour(uint8_t track)
{
    return (track < SEQ_TRACKS) ? s_trk_colour[track] : 0xCCCCCC;
}

uint32_t seq_get_track_highlight(uint8_t track)
{
    return (track < SEQ_TRACKS) ? s_trk_light[track] : 0xFFFFFF;
}

seq_track_kind_t seq_get_track_kind(uint8_t track)
{
    if (track >= SEQ_TRACKS) return SEQ_TRACK_KIND_NOTES;
    if (s_tracks[track].type == SEQ_TRACK_NOTES) return SEQ_TRACK_KIND_NOTES;
    int wav = 0, drum = 0;
    for (int k = 0; k < SEQ_KEYS; k++) {
        uint8_t kind = s_tracks[track].kit[k].kind;
        if (kind == SEQ_KIT_WAV) wav++;
        else if (kind == SEQ_KIT_DRUM) drum++;
    }
    /* Any WAV slot makes it a sampler; only drums makes it a drum kit; an
     * empty kit is still a sampler until the first key is assigned. */
    if (wav > 0) return SEQ_TRACK_KIND_SAMPLER;
    if (drum > 0) return SEQ_TRACK_KIND_DRUM;
    return SEQ_TRACK_KIND_SAMPLER;
}

uint8_t seq_get_kit_count(uint8_t track)
{
    if (track >= SEQ_TRACKS) return 0;
    uint8_t n = 0;
    for (uint8_t k = 0; k < SEQ_KEYS; k++) {
        if (s_tracks[track].kit[k].kind != SEQ_KIT_NONE) n++;
    }
    return n;
}

uint16_t seq_get_track_head(uint8_t track)
{
    return (track < SEQ_TRACKS) ? s_tracks[track].head : 0;
}

uint16_t seq_get_track_loop_steps(uint8_t track)
{
    return (track < SEQ_TRACKS) ? track_loop(track) : 0;
}

void seq_get_track_desc(uint8_t track, char *buf, size_t n)
{
    if (!buf || n == 0) return;
    buf[0] = '\0';
    if (track >= SEQ_TRACKS) return;
    if (s_tracks[track].type == SEQ_TRACK_NOTES) {
        snprintf(buf, n, "%s", sfx_get_patch_name(s_tracks[track].patch));
    } else {
        int wav = 0, drum = 0;
        for (int k = 0; k < SEQ_KEYS; k++) {
            if (s_tracks[track].kit[k].kind == SEQ_KIT_WAV) wav++;
            else if (s_tracks[track].kit[k].kind == SEQ_KIT_DRUM) drum++;
        }
        snprintf(buf, n, "%d WAV + %d DRUM", wav, drum);
    }
}

uint8_t seq_track_step_activity(uint8_t track, uint16_t step)
{
    if (track >= SEQ_TRACKS || step >= s_steps_cap) return 0;
    int cnt = 0;
    for (uint8_t s = 0; s < SEQ_EVTS_PER_STEP; s++) {
        seq_evt_t *e = evt_at(track, step, s);
        if (e && e->key != 0xFF) cnt++;
    }
    if (cnt == 0) return 0;
    if (cnt == 1) return 1;
    if (cnt <= 3) return 2;
    return 3;
}

bool seq_track_step_red(uint8_t track, uint16_t step)
{
    if (track >= SEQ_TRACKS || track != s_sel_track) return false;
    if (s_transport != SEQ_TRANSPORT_REC) return false;
    return step_has_events(track, step);
}

/** Keys stored on the step under each track's own head, split by mute state.
 *  With `all_tracks` every track's head step is included (they play
 *  together), otherwise only the selected track's — the key LEDs follow the
 *  transport that way.  Keys of muted tracks land in `muted`: they are not
 *  sounding, so the strip greys them instead of lighting them. */
void seq_head_key_masks(bool all_tracks, uint16_t *active, uint16_t *muted)
{
    uint16_t lit = 0, grey = 0;

    for (uint8_t t = 0; t < SEQ_TRACKS; t++) {
        if (!all_tracks && t != s_sel_track) continue;
        uint16_t step = s_tracks[t].head;
        if (step >= s_steps_cap) continue;
        for (uint8_t s = 0; s < SEQ_EVTS_PER_STEP; s++) {
            seq_evt_t *e = evt_at(t, step, s);
            if (!e || e->key == 0xFF || e->key >= 16) continue;
            if (s_tracks[t].muted) grey |= (uint16_t)(1u << e->key);
            else                   lit  |= (uint16_t)(1u << e->key);
        }
    }
    if (active) *active = lit;
    if (muted)  *muted  = grey;
}

void seq_format_step_info(char *buf, size_t n)
{
    if (!buf || n == 0) return;
    buf[0] = '\0';
    uint8_t t = s_sel_track;
    uint16_t step = s_tracks[t].head;
    size_t used = 0;
    bool any = false;

    for (uint8_t s = 0; s < SEQ_EVTS_PER_STEP; s++) {
        seq_evt_t *e = evt_at(t, step, s);
        if (!e || e->key == 0xFF) continue;
        char item[24];
        if (s_tracks[t].type == SEQ_TRACK_NOTES) {
            uint8_t midi = event_midi(t, e->key);
            snprintf(item, sizeof(item), "%s%d",
                     s_note_names[midi % 12], (int)(midi / 12) - 1);
        } else {
            seq_get_key_sound_name(t, e->key, item, sizeof(item));
        }
        int w = snprintf(buf + used, n - used, "%s%s", any ? " " : "", item);
        if (w > 0) used += (size_t)w;
        any = true;
        if (used + 8 >= n) break;
    }
    if (!any) snprintf(buf, n, "EMPTY");
}

/* ═══════════════════════════════════════════════
 *  Debug helpers
 * ═══════════════════════════════════════════════ */

void seq_debug_log_pulses(uint8_t count) { s_pulse_log_left = count; }

void seq_debug_log_notches(uint8_t count) { s_notch_log_left = count; }

/** Trace the next `count` note fires and track setups. */
void seq_debug_log_events(uint8_t count) { s_evt_log_left = count; }

/** Inject raw Board-B style notch frames (same path as real reports).
 *  Negative values are relative to the last reported position. */
void seq_debug_inject_m1(int m1_notch)
{
    int base = (s_dial_notch == 0xFF) ? 0 : (int)s_dial_notch;
    int n = (m1_notch >= 0) ? m1_notch : base + m1_notch + s_m1_detents;
    n %= s_m1_detents;
    m1_notch_update((uint8_t)n);
}

void seq_debug_inject_m0(int m0_notch)
{
    /* Absolute notches name a grid (0..3 tracks, 12..23 FX); relative ones
     * stay in the grid the knob is already on. */
    if (m0_notch >= 0) m0_set_grid(m0_notch < SEQ_M0_TRACK_CLICKS);
    int base = (s_m0_notch_last == 0xFF) ? 0 : (int)s_m0_notch_last;
    int n = (m0_notch >= 0) ? m0_notch : base + m0_notch + s_m0_detents;
    n %= s_m0_detents;
    m0_notch_update((uint8_t)n);
}

/** Notch simulators for USB-console testing.
 *  value >= 0, relative == false : absolute detent position.
 *  relative == true             : move value detents (negative = CCW). */
void seq_debug_notch(int value, bool relative)
{
    int base = (s_dial_notch == 0xFF) ? 0 : (int)s_dial_notch;
    int n = relative ? base + value : value;
    n %= s_m1_detents;
    if (n < 0) n += s_m1_detents;
    s_drive_active = false;              /* simulate a real user turn */
    m1_notch_update((uint8_t)n);
    /* Move the physical disc too (echo frames of that move are ignored). */
    s_drive_notch     = (uint8_t)n;
    s_drive_active    = true;
    s_drive_us        = esp_timer_get_time();
    s_drive_settle_us = SEQ_M1_JUMP_SETTLE_US;
    s_m1_hold         = true;
    motor_comm_set_angle(1, (uint16_t)((uint32_t)n * 36000u / s_m1_detents));
}

void seq_debug_m0_notch(int value, bool relative)
{
    /* Notch numbers are grid-relative: notches below SEQ_M0_FX_FIRST are the
     * track half (0..3 tracks, 4..7 the seam), 12..23 the FX parameters. */
    if (!relative) m0_set_grid(value < SEQ_M0_FX_FIRST);
    int base = (s_m0_notch_last == 0xFF) ? 0 : (int)s_m0_notch_last;
    int n = relative ? base + value : value;
    n %= s_m0_detents;
    if (n < 0) n += s_m0_detents;
    /* A turn of the hand moves the disc, it does not re-grid it: aim at the
     * notch in the grid the knob is on before the frame is interpreted. */
    uint16_t target = (uint16_t)((uint32_t)n * 36000u / s_m0_detents);
    s_m0_drive_active = false;           /* simulate a real user turn */
    m0_notch_update((uint8_t)n);
    /* Move the physical disc too (echo frames of that move are ignored). */
    s_m0_drive_notch  = (uint8_t)n;
    s_m0_drive_active = true;
    s_m0_drive_us     = esp_timer_get_time();
    motor_comm_set_angle(0, target);
}

/** Set the selected track's loop length (1..SEQ_BARS_MAX bars). */
void seq_debug_set_bars(int bars)
{
    if (bars < 1) bars = 1;
    if (bars > SEQ_BARS_MAX) bars = SEQ_BARS_MAX;
    uint8_t t = s_sel_track;
    s_tracks[t].bars = (uint8_t)bars;
    head_set(t, s_tracks[t].head);
    s_dial_pos = s_tracks[t].head;
    m1_detents_apply(s_popup != SEQ_POPUP_NONE, false);
    if (s_popup == SEQ_POPUP_NONE) dial_sync_to_head();
    ESP_LOGI(TAG, "T%u loop -> %u bars (%u steps, M1 %u det)", (unsigned)(t + 1),
             (unsigned)bars, (unsigned)track_loop(t), (unsigned)s_m1_detents);
    seq_page_request_refresh();
}

/** Set a track's volume from the console — same path as the popup row. */
void seq_debug_set_volume(uint8_t track, uint8_t volume)
{
    if (track >= SEQ_TRACKS) return;
    if (volume > 127) volume = 127;
    s_tracks[track].volume = volume;
    mark_vol_dirty(track);
    ESP_LOGI(TAG, "T%u volume -> %u%s", (unsigned)(track + 1),
             (unsigned)volume, s_tracks[track].muted ? " (muted)" : "");
    seq_page_request_refresh();
}

void seq_debug_cycle_bars(void)
{
    uint8_t t = s_sel_track;
    uint8_t bars = s_tracks[t].bars;
    bars = (bars >= 4) ? 1 : (uint8_t)(bars * 2);
    if (bars > SEQ_BARS_MAX) bars = SEQ_BARS_MAX;
    s_tracks[t].bars = bars;
    head_set(t, s_tracks[t].head);
    s_dial_pos = s_tracks[t].head;
    m1_detents_apply(s_popup != SEQ_POPUP_NONE, false);
    if (s_popup == SEQ_POPUP_NONE) dial_sync_to_head();
    ESP_LOGI(TAG, "T%u loop -> %u bars (%u steps, M1 %u det)", (unsigned)(t + 1),
             (unsigned)bars, (unsigned)track_loop(t), (unsigned)s_m1_detents);
    seq_page_request_refresh();
}

void seq_debug_set_key(uint8_t key_idx)
{
    if (key_idx < SEQ_KEYS) s_assign_key = (int8_t)key_idx;
}

void seq_debug_open_popup(uint8_t which)
{
    switch (which) {
    case 1:  popup_set(SEQ_POPUP_FX);     break;
    case 2:  popup_set(SEQ_POPUP_TRACK);  break;
    case 3:  popup_set(SEQ_POPUP_MASTER); break;
    default: popup_set(SEQ_POPUP_NONE);   break;
    }
}

/** One-line-per-track state dump (type, loop, pitch/kit, FX values). */
void seq_debug_dump_tracks(void)
{
    ESP_LOGI(TAG, "TRK bpm=%u ts=%u/%u free=%d sel=%u popup=%d item=%u m1det=%u",
             (unsigned)s_bpm, ts_num(), ts_den(), (int)s_free_mode,
             (unsigned)(s_sel_track + 1), (int)s_popup, (unsigned)s_popup_item,
             (unsigned)s_m1_detents);
    ESP_LOGI(TAG, "TRK m0det=%u m0notch=%d zone=%s fx=%s",
             (unsigned)s_m0_detents,
             (s_m0_notch_last == 0xFF) ? -1 : (int)s_m0_notch_last,
             s_m0_fx_zone ? "FX" : "TRK", seq_fx_name(s_sel_fx));
    for (uint8_t t = 0; t < SEQ_TRACKS; t++) {
        if (s_tracks[t].type == SEQ_TRACK_NOTES) {
            ESP_LOGI(TAG, "TRK T%u NOTES bars=%u loop=%u patch=%u oct=%d "
                          "fx=%u/%u/%u/%u/%u/%u vol=%u mute=%d head=%u",
                     (unsigned)(t + 1), (unsigned)s_tracks[t].bars,
                     (unsigned)track_loop(t), (unsigned)s_tracks[t].patch,
                     (int)s_tracks[t].octave,
                     s_tracks[t].fx[0], s_tracks[t].fx[1], s_tracks[t].fx[2],
                     s_tracks[t].fx[3], s_tracks[t].fx[4], s_tracks[t].fx[5],
                     (unsigned)s_tracks[t].volume, (int)s_tracks[t].muted,
                     (unsigned)s_tracks[t].head);
        } else {
            uint8_t assigned = 0;
            char buf[192];
            size_t used = 0;
            buf[0] = '\0';
            for (uint8_t k = 0; k < SEQ_KEYS; k++) {
                if (s_tracks[t].kit[k].kind == SEQ_KIT_NONE) continue;
                assigned++;
                int w = snprintf(buf + used, sizeof(buf) - used, "%sk%u=%u:%u:%u",
                                 used ? " " : "", (unsigned)k,
                                 (unsigned)s_tracks[t].kit[k].kind,
                                 (unsigned)s_tracks[t].kit[k].val,
                                 (unsigned)s_tracks[t].kit[k].bank);
                if (w > 0) used += (size_t)w;
            }
            ESP_LOGI(TAG, "TRK T%u SAMPLER bars=%u loop=%u keys=%u vol=%u mute=%d [%s] head=%u",
                     (unsigned)(t + 1), (unsigned)s_tracks[t].bars,
                     (unsigned)track_loop(t), (unsigned)assigned,
                     (unsigned)s_tracks[t].volume, (int)s_tracks[t].muted, buf,
                     (unsigned)s_tracks[t].head);
            /* The names the settings popup shows next to those numbers. */
            used = 0;
            buf[0] = '\0';
            for (uint8_t k = 0; k < SEQ_KEYS; k++) {
                char desc[48];
                if (s_tracks[t].kit[k].kind == SEQ_KIT_NONE) continue;
                seq_get_key_sound_desc(t, k, desc, sizeof(desc));
                int w = snprintf(buf + used, sizeof(buf) - used, "%s%s",
                                 used ? " | " : "", desc);
                if (w > 0) used += (size_t)w;
                if (used + 16 >= sizeof(buf)) break;
            }
            ESP_LOGI(TAG, "TRK T%u SOUND DESCRIPTIONS [%s]", (unsigned)(t + 1),
                     buf);
        }
    }
}

void seq_debug_dump_pattern(void)
{
    for (uint8_t t = 0; t < SEQ_TRACKS; t++) {
        bool any = false;
        for (uint16_t st = 0; st < track_loop(t); st++) {
            if (!step_has_events(t, st)) continue;
            any = true;
            char buf[160];
            size_t used = 0;
            buf[0] = '\0';
            for (uint8_t s = 0; s < SEQ_EVTS_PER_STEP; s++) {
                seq_evt_t *e = evt_at(t, st, s);
                if (!e || e->key == 0xFF) continue;
                int w = snprintf(buf + used, sizeof(buf) - used,
                                 "%sk%u@%u+%u", used ? " " : "",
                                 (unsigned)e->key, (unsigned)e->tick,
                                 (unsigned)e->dur);
                if (w > 0) used += (size_t)w;
            }
            ESP_LOGI(TAG, "PAT T%u %3u: %s", (unsigned)(t + 1),
                     (unsigned)st, buf);
        }
        if (!any) ESP_LOGI(TAG, "PAT T%u: (empty)", (unsigned)(t + 1));
    }
}
