/*
 * mode_chord.c — Chord mode handler (2026-09 redesign, rev 2)
 *
 * A latched chord machine driven by a 12-detent quality wheel + one
 * spring wheel:
 *
 *   Keys C..B         → lock the chromatic root (press only; one chord hit
 *                       at the LOW octave that stops by itself).
 *   C_HIGH            → open/close the octave-range window: M0 picks the
 *                       MIN octave, M1 picks the MAX octave (both wheels
 *                       become 5-detent knobs while it is open); C_HIGH
 *                       again closes it and the wheels revert.
 *   M0 (12 clicks)    → chord-quality selector: a 12-detent wheel, NO
 *                       spring return.  Detents in order: MAJOR, MINOR,
 *                       DIM, AUG, 7TH, MIN7, MAJ7, M7B5, DIM7, SUS4,
 *                       POWER, ADD9.  The detent under the wheel IS the
 *                       quality; entering the mode snaps it onto MAJOR.
 *                       Range = SPREAD (fixed octaves 4-5): chord root
 *                       sits at the LOW octave and the chord's top tone
 *                       reaches the HIGH octave; the arp/strum only play
 *                       notes inside that span.
 *   M1 (spring wheel) → slide LEFT  : arpeggiator, depth ∝ deflection;
 *                       pool = the spread notes, deeper = more of them
 *                       cycle.  Spring-return: release = stop.
 *                       slide RIGHT : strum — DETENTED, ONE-SHOT: the number
 *                       of detents equals the number of notes in the range;
 *                       each detent plays ONLY its own note of the range
 *                       (6/6 = the 6th note alone), one pluck per detent
 *                       change — nothing loops.  The wheel STAYS where left
 *                       (the motor spring-holds the detent); turning back
 *                       to centre stops/releases the hold.
 *   AUX1              → short: BPM +20 (60..240 wrap)
 *                       long : arp mode UP → DOWN → UP-DN → RND
 *   AUX2              → SFX browser (handled in synthesizer_app.c)
 *   AUX3              → toggle auto-strum (M1 motor sweeps through the
 *                       detents, plucking each note once; press again to exit)
 *
 * All UI lives in ui/ui_chord_mode.c — nothing shared with Free Play.
 */
#include "modes/mode_chord.h"
#include "modes/mode_freeplay.h"   /* shared patch state (SFX browser) */
#include "modes/mode_sfx.h"
#include "core/cmd_protocol.h"
#include "comm/motor_comm.h"
#include "comm/sound_comm.h"
#include "input/piano_keyboard.h"
#include "ui/ui_chord_mode.h"
#include "ui/ui_mode_nav.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_random.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static const char *TAG = "CHORD";

/* ── Tuning constants ─────────────────────────── */
#define CH_TYPE_COUNT       12          /* quality list — MUST match the M0
                                         * detent count in motor_table.h! */
#define CH_HIT_MS           700         /* key-press chord hit lifetime */
#define CH_DEADBAND_DEG     14.0f       /* M1 wheel centre deadband */
#define CH_M1_FULL_DEG      150.0f      /* deflection for full arp depth */
#define CH_OCT_DEFAULT_LOW  4           /* default range: root octave */
#define CH_OCT_DEFAULT_HIGH 5           /* default range: top-tone octave */
#define CH_OCT_MIN          2           /* lowest selectable octave */
#define CH_OCT_MAX          6           /* highest selectable octave */
#define CH_RNG_DETENTS      (CH_OCT_MAX - CH_OCT_MIN + 1)   /* 5 = each knob */
#define CH_QUAL_SETTLE_US   1200000     /* ignore M0 notches while the wheel
                                         * snaps onto its entry detent */
#define CH_RNG_SETTLE_US    1000000     /* range window: ignore notches while
                                         * both wheels drive to their octaves */
#define CH_RNG_RESTORE_US   1200000     /* ignore quality notches while M0
                                         * returns to the 12-detent wheel */
#define CH_RNG_RESEND_US    250000      /* wheel-drive re-send cadence */
#define CH_SPREAD_MAX       12          /* max notes in the spread voicing */
#define CH_STRUM_NOTE_MS    500         /* each plucked note rings 500 ms */
#define CH_HOLD_RESEND_US   150000      /* re-send the strum detent hold */
#define CH_ARP_MAX_POOL     CH_SPREAD_MAX
#define CH_AUTO_STEP_US     450000      /* auto sweep: one note per step */
#define AUX1_LONG_US        500000

/* Button state owned by synthesizer_app.c */
extern bool s_btn_aux1_pressed;

/* ── Chord quality table — M0 detent order (index 0..11) ── */
typedef enum {
    CH_MAJOR = 0, CH_MINOR, CH_DIM, CH_AUG, CH_DOM7, CH_MIN7,
    CH_MAJ7, CH_M7B5, CH_DIM7, CH_SUS4, CH_POWER, CH_ADD9
} ch_type_t;

static const char *s_type_names[CH_TYPE_COUNT] = {
    "MAJOR", "MINOR", "DIM", "AUG", "7TH", "MIN7",
    "MAJ7", "M7B5", "DIM7", "SUS4", "POWER", "ADD9"
};
static const char *s_type_suffix[CH_TYPE_COUNT] = {
    "", "m", "dim", "aug", "7", "m7",
    "maj7", "m7b5", "dim7", "sus4", "5", "add9"
};

typedef enum { ARP_UP = 0, ARP_DOWN, ARP_UPDOWN, ARP_RANDOM } arp_mode_t;
static const char *s_arp_mode_names[4] = { "UP", "DOWN", "UP-DN", "RND" };

static const char *s_root_names[12] = {
    "C","C#","D","D#","E","F","F#","G","G#","A","A#","B"
};

/* ── State ────────────────────────────────────── */
static bool     s_active;

/* tone */
static uint8_t  s_type  = CH_MAJOR;
static int8_t   s_root  = 0;                /* pitch class 0..11 (locked) */
static bool     s_root_locked;
static uint8_t  s_velocity = 100;
static uint8_t  s_low_oct  = CH_OCT_DEFAULT_LOW;   /* root octave (fixed) */
static uint8_t  s_high_oct = CH_OCT_DEFAULT_HIGH;  /* top-tone octave (fixed) */

/* M0 quality wheel: notch frames are ignored while the wheel snaps onto
 * its entry detent (motor-table snap_on_enter). */
static int64_t  s_qual_settle_until_us;

/* octave-range window (C_HIGH): M0 = MIN octave, M1 = MAX octave.  Both
 * wheels become 5-detent knobs while it is open; notch frames are
 * ignored per-wheel until each drive has settled. */
static bool     s_range_mode;
static int64_t  s_rng_settle_m0_us;
static int64_t  s_rng_settle_m1_us;
static int64_t  s_rng_resend_m0_us;
static int64_t  s_rng_resend_m1_us;
static bool     s_rng_restore_pending;      /* an overlay stole the window */
static int64_t  s_rng_restore_at_us;
static int64_t  s_qual_drive_until_us;      /* re-send M0 back to quality */
static int64_t  s_qual_drive_next_us;

static int8_t   s_iv[6];                    /* close intervals (for the hit) */
static uint8_t  s_iv_count;
static uint8_t  s_base;                     /* root note at the LOW octave */
static uint8_t  s_top_note;                 /* top tone at the HIGH octave */
static uint8_t  s_spread[CH_SPREAD_MAX];    /* spread voicing = arp/strum pool */
static uint8_t  s_spread_n;

/* one-shot chord hit (close voicing at the LOW octave) */
static bool     s_hit_on;
static int64_t  s_hit_off_us;
static uint8_t  s_hit_notes[6];
static uint8_t  s_hit_count;

/* arpeggiator */
static bool     s_arp_on;
static float    s_arp_depth;                /* 0..1 */
static uint16_t s_arp_bpm = 120;
static uint8_t  s_arp_mode = ARP_UP;
static int64_t  s_arp_next_us;
static int64_t  s_arp_off_us;
static bool     s_arp_note_on;
static uint8_t  s_arp_note;
static uint8_t  s_arp_idx;
static int8_t   s_arp_dir = 1;

/* strum (detented note picker — each detent plays ONLY its own note) */
static bool     s_strum_on;
static uint8_t  s_strum_k;                  /* note index shown (1..N) */
static uint8_t  s_strum_detent;             /* 0-based detent index */
static uint8_t  s_strum_notes[CH_SPREAD_MAX];
static int64_t  s_strum_off_us[CH_SPREAD_MAX];

/* strum detent motor hold (right side stays where left) */
static bool     s_hold_active;
static int64_t  s_hold_next_us;
static uint16_t s_hold_angle_cdeg;

/* auto-strum (AUX3) — sweeps the detents, plucking each note once */
static bool     s_auto_on;
static int64_t  s_auto_next_us;
static uint8_t  s_auto_detent;
static int8_t   s_auto_dir = 1;

/* M1 arming (ignore the wheel until it has parked at centre once) */
static bool     s_m1_armed;

/* AUX1 short/long tracking */
static int64_t  s_aux1_press_us;
static bool     s_aux1_long_fired;

/* patch push + UI */
static int16_t  s_last_sent_patch = -1;
static bool     s_ui_dirty;

/* ── Helpers ──────────────────────────────────── */

static float chord_signed_deg(float deg)
{
    if (deg > 180.0f) deg -= 360.0f;
    return deg;
}

/* Centideg angle of detent `idx` on a wheel with `detents` stops. */
static uint16_t chord_detent_cdeg(uint8_t idx, uint8_t detents)
{
    return (uint16_t)((uint32_t)idx * (36000U / detents));
}

/* Centideg target for the 12-detent M0 quality wheel. */
static uint16_t chord_quality_cdeg(void)
{
    return chord_detent_cdeg(s_type, CH_TYPE_COUNT);
}

/* Centideg target for an octave on the 5-detent range knobs. */
static uint16_t chord_rng_cdeg(uint8_t oct)
{
    return chord_detent_cdeg((uint8_t)(oct - CH_OCT_MIN), CH_RNG_DETENTS);
}

/* Drive a wheel onto an octave detent (range window). */
static void chord_rng_drive(uint8_t motor, uint8_t oct)
{
    motor_comm_set_angle(motor, chord_rng_cdeg(oct));
}

static void chord_build_intervals(void)
{
    switch (s_type) {
    case CH_MINOR: s_iv[0]=0; s_iv[1]=3; s_iv[2]=7;              s_iv_count=3; break;
    case CH_DIM:   s_iv[0]=0; s_iv[1]=3; s_iv[2]=6;              s_iv_count=3; break;
    case CH_AUG:   s_iv[0]=0; s_iv[1]=4; s_iv[2]=8;              s_iv_count=3; break;
    case CH_DOM7:  s_iv[0]=0; s_iv[1]=4; s_iv[2]=7; s_iv[3]=10;  s_iv_count=4; break;
    case CH_MIN7:  s_iv[0]=0; s_iv[1]=3; s_iv[2]=7; s_iv[3]=10;  s_iv_count=4; break;
    case CH_MAJ7:  s_iv[0]=0; s_iv[1]=4; s_iv[2]=7; s_iv[3]=11;  s_iv_count=4; break;
    case CH_M7B5:  s_iv[0]=0; s_iv[1]=3; s_iv[2]=6; s_iv[3]=10;  s_iv_count=4; break;
    case CH_DIM7:  s_iv[0]=0; s_iv[1]=3; s_iv[2]=6; s_iv[3]=9;   s_iv_count=4; break;
    case CH_SUS4:  s_iv[0]=0; s_iv[1]=5; s_iv[2]=7;              s_iv_count=3; break;
    case CH_POWER: s_iv[0]=0; s_iv[1]=7; s_iv[2]=12;             s_iv_count=3; break;
    case CH_ADD9:  s_iv[0]=0; s_iv[1]=4; s_iv[2]=7; s_iv[3]=14;  s_iv_count=4; break;
    default:       s_iv[0]=0; s_iv[1]=4; s_iv[2]=7;              /* MAJOR */
                   s_iv_count=3; break;
    }
}

/* Root at the LOW octave (scientific octave numbering: C4 = 60). */
static void chord_compute_base(void)
{
    int base = 12 * ((int)s_low_oct + 1) + (int)s_root;
    if (base > 115) base = 115;
    if (base < 12) base = 12;
    s_base = (uint8_t)base;
}

/* Spread voicing: ascending chord tones from the root at the LOW octave up
 * to the chord's top tone placed in the HIGH octave.  This list is the
 * arp pool and the strum's note source — nothing outside the range plays. */
static void chord_build_spread(void)
{
    int top_iv  = s_iv[s_iv_count - 1];
    int top_sum = (int)s_root + top_iv;
    int top_oct = (int)s_high_oct + (top_sum >= 12 ? 1 : 0);
    int top_note = 12 * (top_oct + 1) + (top_sum % 12);
    if (top_note < (int)s_base) top_note += 12;
    if (top_note > 127) top_note = 127;
    s_top_note = (uint8_t)top_note;

    uint8_t n = 0;
    bool done = false;
    for (int j = 0; j < 6 && !done; j++) {
        for (uint8_t i = 0; i < s_iv_count; i++) {
            int note = (int)s_base + (int)s_iv[i] + 12 * j;
            if (note > (int)s_top_note || n >= CH_SPREAD_MAX) { done = true; break; }
            s_spread[n++] = (uint8_t)note;
        }
    }
    s_spread_n = n;

    /* The strum selector can never offer more notes than the range holds. */
    if (s_strum_k > s_spread_n) s_strum_k = s_spread_n;
    if (s_strum_detent >= s_spread_n)
        s_strum_detent = s_spread_n ? (uint8_t)(s_spread_n - 1) : 0;
}

/* Notes currently active in the arp cycle (rises with M1 depth). */
static uint8_t chord_arp_used(void)
{
    if (s_spread_n == 0) return 0;
    int used = 2 + (int)lroundf(s_arp_depth * (float)(s_spread_n - 2));
    if (used > s_spread_n) used = s_spread_n;
    if (used < 1) used = 1;
    return (uint8_t)used;
}

static void chord_build_name(char *buf, size_t len)
{
    snprintf(buf, len, "%s%s", s_root_names[s_root], s_type_suffix[s_type]);
}

static void chord_range_text(char *buf, size_t len)
{
    int lo_oct = (int)s_base / 12 - 1;
    int hi_oct = (int)s_top_note / 12 - 1;
    snprintf(buf, len, "%s%d-%s%d", s_root_names[s_root], lo_oct,
             s_root_names[s_top_note % 12], hi_oct);
}

static void chord_refresh_ui(void)
{
    char name[16];
    char range[24];
    chord_build_name(name, sizeof(name));
    chord_range_text(range, sizeof(range));

    chord_view_t view = {
        .chord_name  = name,
        .root_name   = s_root_names[s_root],
        .type_name   = s_type_names[s_type],
        .range_text  = range,
        .root_locked = s_root_locked,
        .arp_on      = s_arp_on,
        .arp_bpm     = s_arp_bpm,
        .arp_mode    = s_arp_mode_names[s_arp_mode],
        .arp_notes   = chord_arp_used(),
        .strum_on    = s_strum_on || s_auto_on,
        .strum_notes = s_strum_k,
        .strum_max   = s_spread_n,
        .auto_on     = s_auto_on,
        .rng_open    = s_range_mode,
        .rng_min     = s_low_oct,
        .rng_max     = s_high_oct,
        .rng_lo      = CH_OCT_MIN,
        .rng_hi      = CH_OCT_MAX,
    };
    chord_ui_update(&view);
    s_ui_dirty = false;
}

/* ── Note plumbing ────────────────────────────── */

static void chord_note_on(uint8_t note, uint8_t vel)
{
    if (note > 127) return;
    sound_comm_send_note(CMD_NOTE_ON, note, vel);
}

static void chord_note_off(uint8_t note)
{
    if (note > 127) return;
    sound_comm_send_note(CMD_NOTE_OFF, note, 0);
}

static void chord_stop_hit(void)
{
    for (uint8_t i = 0; i < s_hit_count; i++) chord_note_off(s_hit_notes[i]);
    s_hit_count = 0;
    s_hit_on = false;
}

static void chord_play_hit(void)
{
    chord_stop_hit();
    for (uint8_t i = 0; i < s_iv_count; i++) {
        uint8_t note = (uint8_t)((int)s_base + (int)s_iv[i]);
        if (note > 127) break;
        chord_note_on(note, s_velocity);
        s_hit_notes[s_hit_count++] = note;
    }
    s_hit_on = true;
    s_hit_off_us = esp_timer_get_time() + (int64_t)CH_HIT_MS * 1000;
}

static void chord_arp_end(void)
{
    if (s_arp_note_on) chord_note_off(s_arp_note);
    s_arp_note_on = false;
    s_arp_on = false;
}

static void chord_arp_begin(void)
{
    chord_arp_end();
    chord_stop_hit();
    s_arp_idx = 0;
    s_arp_dir = 1;
    s_arp_on = true;
    s_arp_next_us = esp_timer_get_time();   /* first note immediately */
}

static void chord_strum_stop_notes(void)
{
    for (uint8_t i = 0; i < CH_SPREAD_MAX; i++) {
        if (s_strum_off_us[i] != 0) {
            chord_note_off(s_strum_notes[i]);
            s_strum_off_us[i] = 0;
        }
    }
}

static void chord_strum_end(void)
{
    chord_strum_stop_notes();
    s_strum_on = false;
}

/* Pluck ONE note: the note sitting under the current detent.  Each detent
 * of the strum wheel plays only its own note of the range — nothing else. */
static void chord_strum_pluck(void)
{
    if (!s_root_locked || s_spread_n == 0) return;
    if (s_strum_detent >= s_spread_n) s_strum_detent = s_spread_n - 1;

    chord_arp_end();
    chord_stop_hit();
    chord_strum_stop_notes();

    uint8_t note = s_spread[s_strum_detent];
    int64_t now = esp_timer_get_time();
    chord_note_on(note, s_velocity);
    for (uint8_t i = 0; i < CH_SPREAD_MAX; i++) {
        if (s_strum_off_us[i] == 0) {
            s_strum_notes[i]  = note;
            s_strum_off_us[i] = now + (int64_t)CH_STRUM_NOTE_MS * 1000;
            break;
        }
    }
    s_strum_k = (uint8_t)(s_strum_detent + 1);
}

/* ── Re-voice on tone / root / range change ───── */

static void chord_on_tone_change(void)
{
    chord_compute_base();
    chord_build_intervals();
    chord_build_spread();

    if (s_arp_on) {
        s_arp_idx = 0;
        s_arp_dir = 1;   /* pool changed — restart the walk */
    }
    /* A ringing one-shot hit morphs into the new voicing */
    if (s_hit_on && s_root_locked) chord_play_hit();

    ESP_LOGI(TAG, "Tone: %s %s oct %u-%u root=%s base=%d top=%d spread=%u",
             s_type_names[s_type], "RANGE",
             (unsigned)s_low_oct, (unsigned)s_high_oct,
             s_root_names[s_root], (int)s_base, (int)s_top_note,
             (unsigned)s_spread_n);
    s_ui_dirty = true;
}

/* ── Public API ───────────────────────────────── */

void chord_update_angles(float m0_deg, float m1_deg)
{
    (void)m0_deg;   /* M0 = 12-detent quality wheel — chord_update_notches() */
    if (!s_active) return;
    float m1 = chord_signed_deg(m1_deg);

    /* ── M1: left = arp (spring), right = strum detents (motor holds) ── */
    if (fabsf(m1) < CH_DEADBAND_DEG) {
        s_m1_armed = true;
        if (!s_auto_on) {
            if (s_arp_on)   chord_arp_end();
            if (s_strum_on) chord_strum_end();
            if (s_hold_active) {
                /* Release the strum detent — wheel springs back to centre. */
                s_hold_active = false;
                motor_comm_set_mode(1, MOTOR_MODE_SPRING_RETURN);
            }
            s_ui_dirty = true;
        }
    } else if (s_m1_armed && !s_auto_on) {
        if (m1 < 0.0f) {
            /* slide left → arpeggiator, spring-return */
            float depth = (fabsf(m1) - CH_DEADBAND_DEG) /
                          (CH_M1_FULL_DEG - CH_DEADBAND_DEG);
            if (depth > 1.0f) depth = 1.0f;
            if (depth < 0.0f) depth = 0.0f;
            if (s_strum_on) chord_strum_end();
            if (s_hold_active) {
                s_hold_active = false;
                motor_comm_set_mode(1, MOTOR_MODE_SPRING_RETURN);
            }
            s_arp_depth = depth;
            if (!s_arp_on && s_root_locked) chord_arp_begin();
        } else {
            /* slide right → strum detents.  Detent count = notes in range;
             * each detent = how many notes the strum plays.  The motor
             * spring-holds the detent so the wheel stays where left. */
            uint8_t n = s_spread_n ? s_spread_n : 1;
            float frac = (m1 - CH_DEADBAND_DEG) / (180.0f - CH_DEADBAND_DEG);
            if (frac < 0.0f) frac = 0.0f;
            if (frac > 1.0f) frac = 1.0f;
            uint8_t d = (uint8_t)(frac * (float)n);
            if (d >= n) d = (uint8_t)(n - 1);
            uint8_t k = (uint8_t)(d + 1);

            if (s_arp_on) chord_arp_end();

            bool new_detent = (k != s_strum_k) || !s_hold_active;
            if (new_detent) {
                s_strum_k      = k;
                s_strum_detent = d;
                float slot_deg = CH_DEADBAND_DEG +
                    ((float)d + 0.5f) * (180.0f - CH_DEADBAND_DEG) / (float)n;
                s_hold_angle_cdeg = (uint16_t)(slot_deg * 100.0f);
                s_hold_active = true;
                s_hold_next_us = 0;         /* send the hold on the next tick */
                s_ui_dirty = true;
            }
            if (s_root_locked && (new_detent || !s_strum_on)) {
                /* One pluck per detent change — the wheel stays put,
                 * only the detent's own note sounds, nothing loops. */
                s_strum_on = true;
                chord_strum_pluck();
            }
        }
    }
}

/* ── Wheel notch frames (Board B status, ~5 ms) ── */

void chord_update_notches(uint8_t m0_notch, uint8_t m1_notch)
{
    if (!s_active) return;
    int64_t now = esp_timer_get_time();

    /* ── Octave-range window: M0 picks MIN, M1 picks MAX ── */
    if (s_range_mode) {
        if (now >= s_rng_settle_m0_us) {
            uint8_t oct = (uint8_t)(CH_OCT_MIN + (m0_notch % CH_RNG_DETENTS));
            if (oct != s_low_oct) {
                s_low_oct = oct;
                if (s_high_oct < s_low_oct) {
                    /* MIN pushed past MAX — carry MAX up, park its wheel */
                    s_high_oct = s_low_oct;
                    s_rng_settle_m1_us = now + 2 * CH_RNG_RESEND_US;
                    s_rng_resend_m1_us = 0;
                    chord_rng_drive(1, s_high_oct);
                }
                chord_on_tone_change();
                ESP_LOGI(TAG, "Range MIN → %u (range %u-%u)",
                         (unsigned)s_low_oct, (unsigned)s_low_oct,
                         (unsigned)s_high_oct);
                s_ui_dirty = true;
            }
        }
        if (now >= s_rng_settle_m1_us) {
            uint8_t oct = (uint8_t)(CH_OCT_MIN + (m1_notch % CH_RNG_DETENTS));
            if (oct < s_low_oct) oct = s_low_oct;   /* MAX never below MIN */
            if (oct != s_high_oct) {
                s_high_oct = oct;
                chord_on_tone_change();
                ESP_LOGI(TAG, "Range MAX → %u (range %u-%u)",
                         (unsigned)s_high_oct, (unsigned)s_low_oct,
                         (unsigned)s_high_oct);
                s_ui_dirty = true;
            }
        }
        return;
    }

    /* ── Quality wheel (12 detents) ── */
    if (s_rng_restore_pending) return;          /* overlay stole the window */
    if (now < s_qual_settle_until_us) return;   /* snap/restore in flight */

    uint8_t idx = (uint8_t)(m0_notch % CH_TYPE_COUNT);
    if (idx == s_type) return;

    s_type = idx;
    chord_on_tone_change();   /* re-voice: spread, arp pool, strum clamp */
    ESP_LOGI(TAG, "Quality → %s (%u/%u)",
             s_type_names[idx], (unsigned)(idx + 1), (unsigned)CH_TYPE_COUNT);
}

void chord_key_event(uint8_t note, uint8_t velocity, bool on)
{
    if (!s_active) return;
    if (note < 60 || note > 71) return;   /* C_HIGH (72) reserved (app-side) */
    if (!on) return;                      /* latched — releases ignored */

    s_root = (int8_t)(note - 60);
    s_root_locked = true;
    s_velocity = (velocity < 40) ? 100 : velocity;
    chord_on_tone_change();

    ESP_LOGI(TAG, "Root lock → %s (base %d, range %s)",
             s_root_names[s_root], (int)s_base,
             s_low_oct == s_high_oct ? "1 oct" : "spread");

    if (s_arp_on) {
        s_arp_idx = 0;
        s_arp_dir = 1;
    } else if (s_strum_on) {
        chord_strum_pluck();
    } else {
        chord_play_hit();
    }
    s_ui_dirty = true;
}

void chord_handle_aux1(void)
{
    if (!s_active) return;
    s_aux1_press_us  = esp_timer_get_time();
    s_aux1_long_fired = false;
}

void chord_handle_aux3(void)
{
    if (!s_active) return;
    if (s_range_mode) return;   /* M1 is the MAX-octave knob right now */

    s_auto_on = !s_auto_on;
    if (s_auto_on) {
        /* Chord holds; the motor sweeps M1 through the strum detents,
         * plucking each note in sequence — hands-free. */
        chord_strum_end();
        s_hold_active  = false;
        s_strum_on     = true;
        s_auto_detent  = 0;
        s_auto_dir     = 1;
        s_strum_detent = 0;
        s_strum_k      = 1;
        s_auto_next_us = 0;             /* first pluck on the next tick */
    } else {
        chord_strum_end();
        s_m1_armed = false;             /* re-arm after it parks */
        /* NEVER leave a bare SET_ANGLE hold on M1 — re-apply the spring. */
        motor_comm_set_mode(1, MOTOR_MODE_SPRING_RETURN);
    }
    ESP_LOGI(TAG, "Auto-strum %s", s_auto_on ? "ON" : "OFF");
    s_ui_dirty = true;
}

bool chord_auto_strum_active(void)
{
    return s_active && s_auto_on;
}

/* ── C_HIGH: octave-range window ──────────────── */
/* Back to the 12-detent quality wheel, parked on the current quality. */
static void chord_range_restore_m0(void)
{
    int64_t now = esp_timer_get_time();
    motor_comm_set_mode(0, MOTOR_MODE_DETENT);
    motor_comm_set_detents(0, CH_TYPE_COUNT);
    motor_comm_set_angle(0, chord_quality_cdeg());
    s_qual_settle_until_us = now + CH_RNG_RESTORE_US;
    s_qual_drive_until_us  = s_qual_settle_until_us;
    s_qual_drive_next_us   = now + CH_RNG_RESEND_US;
}

static void chord_range_open(void)
{
    if (s_auto_on) {
        s_auto_on = false;       /* M1 is about to be retasked */
    }
    chord_arp_end();
    chord_strum_end();
    if (s_hold_active) {
        s_hold_active = false;
        motor_comm_set_mode(1, MOTOR_MODE_SPRING_RETURN);
    }
    s_m1_armed = false;

    /* A fresh session supersedes any deferred restore. */
    s_rng_restore_pending = false;
    s_rng_restore_at_us   = 0;
    s_qual_drive_until_us = 0;
    s_range_mode = true;

    /* Both wheels become 5-detent octave knobs: M0 = MIN, M1 = MAX. */
    motor_comm_set_mode(0, MOTOR_MODE_DETENT);
    motor_comm_set_detents(0, CH_RNG_DETENTS);
    motor_comm_set_mode(1, MOTOR_MODE_DETENT);
    motor_comm_set_detents(1, CH_RNG_DETENTS);
    chord_rng_drive(0, s_low_oct);
    chord_rng_drive(1, s_high_oct);

    int64_t now = esp_timer_get_time();
    s_rng_settle_m0_us = now + CH_RNG_SETTLE_US;
    s_rng_settle_m1_us = now + CH_RNG_SETTLE_US;
    s_rng_resend_m0_us = now + CH_RNG_RESEND_US;
    s_rng_resend_m1_us = now + CH_RNG_RESEND_US;

    ESP_LOGI(TAG, "Range window OPEN (min %u, max %u)",
             (unsigned)s_low_oct, (unsigned)s_high_oct);
    s_ui_dirty = true;
}

static void chord_range_close(void)
{
    s_range_mode = false;
    chord_range_restore_m0();
    s_m1_armed = false;          /* re-arm only after M1 parks at centre */
    motor_comm_set_mode(1, MOTOR_MODE_SPRING_RETURN);
    ESP_LOGI(TAG, "Range window CLOSE (min %u, max %u)",
             (unsigned)s_low_oct, (unsigned)s_high_oct);
    s_ui_dirty = true;
}

void chord_handle_c_high(void)
{
    if (!s_active) return;
    if (s_range_mode) chord_range_close();
    else              chord_range_open();
}

/* ── Poll (10 ms) ─────────────────────────────── */

static void chord_arp_tick(int64_t now)
{
    if (!s_arp_on) return;

    if (s_arp_note_on && now >= s_arp_off_us) {
        chord_note_off(s_arp_note);
        s_arp_note_on = false;
    }
    if (now < s_arp_next_us) return;
    if (!s_root_locked || s_spread_n == 0) { chord_arp_end(); return; }

    uint8_t used = chord_arp_used();
    if (s_arp_idx >= used) s_arp_idx = 0;

    switch (s_arp_mode) {
    case ARP_DOWN:
        s_arp_idx = (uint8_t)((s_arp_idx + used - 1) % used);
        break;
    case ARP_UPDOWN:
        if (used <= 2) {
            s_arp_idx = (uint8_t)((s_arp_idx + 1) % used);
        } else {
            int idx = (int)s_arp_idx + s_arp_dir;
            if (idx >= (int)used) { idx = (int)used - 2; s_arp_dir = -1; }
            else if (idx < 0)     { idx = 1;             s_arp_dir = 1;  }
            s_arp_idx = (uint8_t)idx;
        }
        break;
    case ARP_RANDOM: {
        uint8_t n = (uint8_t)(esp_random() % used);
        if (used > 1 && n == s_arp_idx) n = (uint8_t)((n + 1) % used);
        s_arp_idx = n;
        break;
    }
    default: /* ARP_UP */
        s_arp_idx = (uint8_t)((s_arp_idx + 1) % used);
        break;
    }

    uint8_t note = s_spread[s_arp_idx];
    chord_note_on(note, s_velocity);
    s_arp_note    = note;
    s_arp_note_on = true;

    int64_t interval = 30000000 / (int64_t)s_arp_bpm;   /* 8th notes */
    s_arp_off_us  = now + interval * 55 / 100;
    s_arp_next_us = now + interval;
}

static void chord_strum_tick(int64_t now)
{
    /* Ringing note-offs */
    for (uint8_t i = 0; i < CH_SPREAD_MAX; i++) {
        if (s_strum_off_us[i] != 0 && now >= s_strum_off_us[i]) {
            chord_note_off(s_strum_notes[i]);
            s_strum_off_us[i] = 0;
        }
    }
}

static void chord_auto_tick(int64_t now)
{
    if (!s_auto_on) return;
    if (now < s_auto_next_us) return;

    uint8_t n = s_spread_n ? s_spread_n : 1;

    /* Ping-pong through the detents — one note per step, endpoints
     * played once per pass. */
    int d = (int)s_auto_detent + s_auto_dir;
    if (d >= (int)n) { s_auto_dir = -1; d = (int)n - 2; }
    else if (d < 0)  { s_auto_dir =  1; d = 1; }
    if (n <= 1) d = 0;
    s_auto_detent  = (uint8_t)d;
    s_strum_detent = s_auto_detent;
    s_strum_k      = (uint8_t)(s_auto_detent + 1);

    /* Motor slides the wheel to that detent (visible "spin"). */
    float slot_deg = CH_DEADBAND_DEG +
        ((float)s_auto_detent + 0.5f) * (180.0f - CH_DEADBAND_DEG) / (float)n;
    motor_comm_set_angle(1, (uint16_t)(slot_deg * 100.0f));

    if (s_root_locked && s_spread_n) {
        chord_arp_end();
        chord_stop_hit();
        uint8_t note = s_spread[s_auto_detent];
        chord_note_on(note, s_velocity);
        for (uint8_t i = 0; i < CH_SPREAD_MAX; i++) {
            if (s_strum_off_us[i] == 0) {
                s_strum_notes[i]  = note;
                s_strum_off_us[i] = now + (int64_t)CH_STRUM_NOTE_MS * 1000;
                break;
            }
        }
    }
    s_auto_next_us = now + CH_AUTO_STEP_US;
    s_ui_dirty = true;
}

void chord_mode_poll(void)
{
    if (!s_active) return;
    int64_t now = esp_timer_get_time();

    /* Patch selections from the SFX browser apply to chord notes too. */
    int16_t patch = (int16_t)freeplay_get_current_patch();
    if (patch != s_last_sent_patch) {
        s_last_sent_patch = patch;
        sound_comm_set_sound_fx((uint16_t)patch);
        ESP_LOGI(TAG, "Patch → %s (#%d)", freeplay_get_patch_name(), patch);
    }

    /* Range window vs overlays: if an overlay opens while the window is
     * up, drop the window (the overlay owns the wheels now) and defer the
     * quality restore until it closes and nav's own restore has settled. */
    bool overlay = sfx_mode_is_active() || mode_nav_is_active();
    if (overlay) {
        if (s_range_mode) {
            s_range_mode = false;
            s_rng_restore_pending = true;
            s_rng_restore_at_us = 0;
            ESP_LOGI(TAG, "Range window dropped for overlay");
            s_ui_dirty = true;
        }
        chord_stop_hit();
        chord_arp_end();
        chord_strum_end();
        if (s_hold_active) {
            s_hold_active = false;
            motor_comm_set_mode(1, MOTOR_MODE_SPRING_RETURN);
        }
        s_strum_on = s_auto_on;      /* auto resumes after the overlay */
        return;
    }
    if (s_rng_restore_pending) {
        /* Wait out nav's M0 restore (~800 ms of re-sends) before landing. */
        if (s_rng_restore_at_us == 0) s_rng_restore_at_us = now + 900000;
        else if (now >= s_rng_restore_at_us) {
            s_rng_restore_pending = false;
            s_rng_restore_at_us = 0;
            chord_range_restore_m0();
            s_m1_armed = false;
            motor_comm_set_mode(1, MOTOR_MODE_SPRING_RETURN);
            ESP_LOGI(TAG, "Range window: wheels restored after overlay");
        }
    }

    /* Range window: keep both knobs parked while their drives settle. */
    if (s_range_mode) {
        if (now < s_rng_settle_m0_us && now >= s_rng_resend_m0_us) {
            s_rng_resend_m0_us = now + CH_RNG_RESEND_US;
            chord_rng_drive(0, s_low_oct);
        }
        if (now < s_rng_settle_m1_us && now >= s_rng_resend_m1_us) {
            s_rng_resend_m1_us = now + CH_RNG_RESEND_US;
            chord_rng_drive(1, s_high_oct);
        }
    }

    /* Quality-wheel restore drive (after closing the range window). */
    if (s_qual_drive_until_us != 0) {
        if (now >= s_qual_drive_until_us) {
            s_qual_drive_until_us = 0;
        } else if (now >= s_qual_drive_next_us) {
            s_qual_drive_next_us = now + CH_RNG_RESEND_US;
            motor_comm_set_angle(0, chord_quality_cdeg());
        }
    }

    /* ── AUX1: short = BPM step, long = arp mode ── */
    if (s_aux1_press_us != 0) {
        if (s_btn_aux1_pressed) {
            if (!s_aux1_long_fired &&
                now - s_aux1_press_us >= (int64_t)AUX1_LONG_US) {
                s_aux1_long_fired = true;
                s_arp_mode = (uint8_t)((s_arp_mode + 1) % 4);
                ESP_LOGI(TAG, "Arp mode → %s", s_arp_mode_names[s_arp_mode]);
                s_ui_dirty = true;
            }
        } else {
            if (!s_aux1_long_fired) {
                s_arp_bpm = (uint16_t)(s_arp_bpm + 20);
                if (s_arp_bpm > 240) s_arp_bpm = 60;
                ESP_LOGI(TAG, "Arp BPM → %u", (unsigned)s_arp_bpm);
                s_ui_dirty = true;
            }
            s_aux1_press_us = 0;
        }
    }

    /* Strum detent hold: keep the wheel parked on its detent */
    if (s_hold_active && now >= s_hold_next_us) {
        s_hold_next_us = now + CH_HOLD_RESEND_US;
        motor_comm_set_angle(1, s_hold_angle_cdeg);
    }

    if (s_hit_on && now >= s_hit_off_us) chord_stop_hit();

    chord_arp_tick(now);
    chord_strum_tick(now);
    chord_auto_tick(now);

    if (s_ui_dirty) chord_refresh_ui();
}

/* ── Mode lifecycle ───────────────────────────── */

void chord_mode_enter(void)
{
    s_active      = true;
    s_type        = CH_MAJOR;
    s_root        = 0;
    s_root_locked = false;
    s_velocity    = 100;
    s_low_oct     = CH_OCT_DEFAULT_LOW;
    s_high_oct    = CH_OCT_DEFAULT_HIGH;
    /* The motor table's snap_on_enter drives the M0 wheel onto detent 0
     * (MAJOR); ignore its in-transit notch frames until it settles. */
    s_qual_settle_until_us = esp_timer_get_time() + CH_QUAL_SETTLE_US;

    s_hit_on = false;  s_hit_count = 0;
    s_arp_on = false;  s_arp_note_on = false;
    s_strum_on = false;
    s_strum_k = 1; s_strum_detent = 0;
    memset(s_strum_off_us, 0, sizeof(s_strum_off_us));
    s_hold_active = false;
    s_auto_on = false;
    s_auto_detent = 0;
    s_auto_dir = 1;

    s_m1_armed = false;
    s_range_mode = false;
    s_rng_settle_m0_us = 0;  s_rng_settle_m1_us = 0;
    s_rng_resend_m0_us = 0;  s_rng_resend_m1_us = 0;
    s_rng_restore_pending = false;  s_rng_restore_at_us = 0;
    s_qual_drive_until_us = 0;      s_qual_drive_next_us = 0;
    s_aux1_press_us = 0;
    s_aux1_long_fired = false;

    s_last_sent_patch = -1;
    s_ui_dirty = true;

    chord_compute_base();
    chord_build_intervals();
    chord_build_spread();

    sound_comm_send(CMD_ALL_NOTES_OFF, NULL, 0);

    /* Free Play's M1 BEND leaves Board C's global pitch bend wherever the
     * disc last set it — reset to centre (8192 = no bend) so chords in
     * this mode are never transposed by a leftover bend value. */
    sound_comm_pitch_bend(8192);

    piano_keyboard_set_bitmask_sender(NULL);
    chord_ui_enter();
    chord_refresh_ui();
    ESP_LOGI(TAG, "Mode enter (%s, wheel %u/%u, oct %u-%u)",
             s_type_names[s_type], (unsigned)s_type + 1,
             (unsigned)CH_TYPE_COUNT,
             (unsigned)s_low_oct, (unsigned)s_high_oct);
}

void chord_mode_exit(void)
{
    if (s_auto_on) {
        s_auto_on = false;
        motor_comm_set_mode(1, MOTOR_MODE_SPRING_RETURN);
    }
    if (s_hold_active) {
        s_hold_active = false;
        motor_comm_set_mode(1, MOTOR_MODE_SPRING_RETURN);
    }
    chord_stop_hit();
    chord_arp_end();
    chord_strum_end();
    sound_comm_send(CMD_ALL_NOTES_OFF, NULL, 0);

    s_range_mode = false;            /* next mode's table re-owns the wheels */
    s_rng_restore_pending = false;
    s_qual_drive_until_us = 0;
    s_active = false;
    piano_keyboard_set_bitmask_sender(sound_comm_send_keypress_bits);
    chord_ui_exit();
    ESP_LOGI(TAG, "Mode exit");
}
