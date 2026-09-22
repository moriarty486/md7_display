/*
 * mode_chord.c — Chord mode handler (2026-09 redesign, rev 2)
 *
 * A latched chord machine driven by two spring wheels:
 *
 *   Keys C..B         → lock the chromatic root (press only; one chord hit
 *                       at the LOW octave that stops by itself).
 *   C_HIGH            → LATCH the octave under the highlight: the MIN
 *                       octave while M0 is deflected up to 90° right, the
 *                       MAX octave when pushed further.  Works while
 *                       holding or after the wheel has sprung back.
 *   M0 (spring wheel) → slide LEFT  : chord type list, each ~30° of extra
 *                       deflection steps MINOR→SUS→ADD9→7TH→5TH→MAJOR (wrap)
 *                       slide RIGHT : octave selector — the highlighted
 *                       octave sweeps the whole row (2..6) with the
 *                       deflection: ≤90° = MIN octave, >90° = MAX octave.
 *                       C_HIGH latches it; nothing re-voices until then.
 *                       Range = SPREAD: chord root sits at the LOW octave
 *                       and the chord's top tone reaches the HIGH octave;
 *                       the arp/strum only play notes inside that span.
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
#define CH_TYPE_COUNT       6
#define CH_HIT_MS           700         /* key-press chord hit lifetime */
#define CH_DEADBAND_DEG     14.0f       /* wheel centre deadband */
#define CH_M0_STEP_DEG      30.0f       /* one M0 step of extra deflection */
#define CH_M0_MAXZONE_DEG   90.0f       /* deeper than this = MAX octave zone */
#define CH_M1_FULL_DEG      150.0f      /* deflection for full arp depth */
#define CH_OCT_MIN          2           /* lowest selectable octave */
#define CH_OCT_MAX          6           /* highest selectable octave */
#define CH_OCT_DEFAULT_LOW  4
#define CH_OCT_DEFAULT_HIGH 5
#define CH_SPREAD_MAX       12          /* max notes in the spread voicing */
#define CH_STRUM_NOTE_MS    500         /* each plucked note rings 500 ms */
#define CH_HOLD_RESEND_US   150000      /* re-send the strum detent hold */
#define CH_ARP_MAX_POOL     CH_SPREAD_MAX
#define CH_AUTO_STEP_US     450000      /* auto sweep: one note per step */
#define CH_RNG_FLASH_US     1500000     /* octave result flash after C_HIGH */
#define AUX1_LONG_US        500000

/* Button state owned by synthesizer_app.c */
extern bool s_btn_aux1_pressed;

/* ── Chord type table (list order used by M0 slide-left) ── */
typedef enum {
    CH_MINOR = 0, CH_SUS, CH_EXT, CH_7TH, CH_5TH, CH_MAJOR
} ch_type_t;

static const char *s_type_names[CH_TYPE_COUNT] = {
    "MINOR", "SUS", "ADD9", "7TH", "5TH", "MAJOR"
};
static const char *s_type_suffix[CH_TYPE_COUNT] = {
    "m", "sus2", "add9", "7", "5", ""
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
static uint8_t  s_low_oct  = CH_OCT_DEFAULT_LOW;   /* latched LOW octave */
static uint8_t  s_high_oct = CH_OCT_DEFAULT_HIGH;  /* latched HIGH octave */

/* octave selector (M0 → right; latched by the C_HIGH button) */
static uint8_t  s_sel_oct      = CH_OCT_DEFAULT_LOW; /* octave under highlight */
static bool     s_sel_zone_max;             /* highlight edits the MAX octave */
static bool     s_sel_shown;                /* M0 currently deflected right */
static int64_t  s_sel_flash_us;             /* result flash deadline */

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

/* M0 gesture tracking (left/type steps) */
static bool     s_m0_armed;
static bool     s_m0_gesture;
static float    s_m0_extreme;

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

/* Octave under the highlight for the current M0 deflection (positional):
 * deadband..90° maps the row (2..6) for the MIN octave, 90°..180° maps the
 * same row for the MAX octave. */
static uint8_t chord_sel_oct_from_deg(float m0)
{
    float t;
    if (m0 <= CH_M0_MAXZONE_DEG) {
        t = (m0 - CH_DEADBAND_DEG) /
            (CH_M0_MAXZONE_DEG - CH_DEADBAND_DEG);
    } else {
        t = (m0 - CH_M0_MAXZONE_DEG) / (180.0f - CH_M0_MAXZONE_DEG);
    }
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    int idx = (int)lroundf(t * (float)(CH_OCT_MAX - CH_OCT_MIN));
    return (uint8_t)(CH_OCT_MIN + idx);
}

static void chord_build_intervals(void)
{
    switch (s_type) {
    case CH_MINOR: s_iv[0]=0; s_iv[1]=3; s_iv[2]=7;                s_iv_count=3; break;
    case CH_SUS:   s_iv[0]=0; s_iv[1]=2; s_iv[2]=7;                s_iv_count=3; break;
    case CH_EXT:   s_iv[0]=0; s_iv[1]=4; s_iv[2]=7; s_iv[3]=14;    s_iv_count=4; break;
    case CH_7TH:   s_iv[0]=0; s_iv[1]=4; s_iv[2]=7; s_iv[3]=10;    s_iv_count=4; break;
    case CH_5TH:   s_iv[0]=0; s_iv[1]=7; s_iv[2]=12;               s_iv_count=3; break;
    default:       s_iv[0]=0; s_iv[1]=4; s_iv[2]=7;                s_iv_count=3; break;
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

    bool flash = (s_sel_flash_us != 0 &&
                  esp_timer_get_time() < s_sel_flash_us);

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
        .oct_low      = s_low_oct,
        .oct_high     = s_high_oct,
        .oct_sel      = s_sel_oct,
        .oct_min      = CH_OCT_MIN,
        .oct_max      = CH_OCT_MAX,
        .oct_zone_max = s_sel_zone_max,
        .oct_show     = s_sel_shown || flash,
        .oct_flash    = flash && !s_sel_shown,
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
    if (!s_active) return;
    float m0 = chord_signed_deg(m0_deg);
    float m1 = chord_signed_deg(m1_deg);

    /* ── M0 right: octave selector (positional) ──
     * The highlighted octave sweeps the whole row (2..6) with the
     * deflection: ≤90° edits the MIN octave, >90° the MAX octave.
     * Nothing re-voices until C_HIGH latches the highlighted value. */
    bool sel_show = (m0 >= CH_DEADBAND_DEG);
    if (sel_show) {
        uint8_t cand  = chord_sel_oct_from_deg(m0);
        bool zone_max = (m0 > CH_M0_MAXZONE_DEG);
        if (cand != s_sel_oct || zone_max != s_sel_zone_max) {
            s_sel_oct      = cand;
            s_sel_zone_max = zone_max;
            s_ui_dirty     = true;
        }
    }
    if (sel_show != s_sel_shown) {
        s_sel_shown = sel_show;
        s_ui_dirty  = true;
    }

    /* ── M0 left: chord type list (gesture steps, spring wheel) ──
     * Steps fire only while the deflection pushes past the gesture's
     * furthest point; the spring-back never reverses a selection. */
    if (fabsf(m0) < CH_DEADBAND_DEG) {
        s_m0_armed   = true;
        s_m0_gesture = false;
    } else if (s_m0_armed && m0 < -CH_DEADBAND_DEG) {
        if (!s_m0_gesture) {
            s_m0_gesture = true;
            s_m0_extreme = fabsf(m0);
        } else if (fabsf(m0) > s_m0_extreme + CH_M0_STEP_DEG) {
            int steps = (int)((fabsf(m0) - s_m0_extreme) / CH_M0_STEP_DEG);
            s_m0_extreme += (float)steps * CH_M0_STEP_DEG;
            /* slide left → minor → sus → ext → 7th → 5th → major */
            s_type = (uint8_t)((s_type + steps) % CH_TYPE_COUNT);
            chord_on_tone_change();
        }
    }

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

/* ── C_HIGH: latch the highlighted octave ─────── */

void chord_confirm_range(void)
{
    if (!s_active) return;

    bool changed = false;
    if (!s_sel_zone_max) {
        /* confirm the MIN octave */
        if (s_sel_oct != s_low_oct) { s_low_oct = s_sel_oct; changed = true; }
        if (s_high_oct < s_low_oct) { s_high_oct = s_low_oct; changed = true; }
        ESP_LOGI(TAG, "MIN octave = %u (range %u-%u)",
                 (unsigned)s_low_oct, (unsigned)s_low_oct,
                 (unsigned)s_high_oct);
    } else {
        /* confirm the MAX octave (never below MIN) */
        uint8_t hi = (s_sel_oct < s_low_oct) ? s_low_oct : s_sel_oct;
        if (hi != s_high_oct) { s_high_oct = hi; changed = true; }
        ESP_LOGI(TAG, "MAX octave = %u (range %u-%u)",
                 (unsigned)s_high_oct, (unsigned)s_low_oct,
                 (unsigned)s_high_oct);
    }
    if (changed) chord_on_tone_change();   /* re-voice with the latched range */
    s_sel_flash_us = esp_timer_get_time() + CH_RNG_FLASH_US;
    s_ui_dirty = true;
}

void chord_key_event(uint8_t note, uint8_t velocity, bool on)
{
    if (!s_active) return;
    if (note < 60 || note > 71) return;   /* C_HIGH (72) = range latch (app-side) */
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

    /* Octave-strip result flash expiry */
    if (s_sel_flash_us != 0 && now >= s_sel_flash_us) {
        s_sel_flash_us = 0;
        s_ui_dirty = true;
    }

    /* Patch selections from the SFX browser apply to chord notes too. */
    int16_t patch = (int16_t)freeplay_get_current_patch();
    if (patch != s_last_sent_patch) {
        s_last_sent_patch = patch;
        sound_comm_set_sound_fx((uint16_t)patch);
        ESP_LOGI(TAG, "Patch → %s (#%d)", freeplay_get_patch_name(), patch);
    }

    /* While overlays are up the wheels are re-tasked — pause cleanly. */
    if (sfx_mode_is_active() || mode_nav_is_active()) {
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
    s_sel_oct      = s_low_oct;
    s_sel_zone_max = false;
    s_sel_shown    = false;
    s_sel_flash_us = 0;

    s_hit_on = false;  s_hit_count = 0;
    s_arp_on = false;  s_arp_note_on = false;
    s_strum_on = false;
    s_strum_k = 1; s_strum_detent = 0;
    memset(s_strum_off_us, 0, sizeof(s_strum_off_us));
    s_hold_active = false;
    s_auto_on = false;
    s_auto_detent = 0;
    s_auto_dir = 1;

    s_m0_armed = false; s_m0_gesture = false; s_m0_extreme = 0.0f;
    s_m1_armed = false;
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
    ESP_LOGI(TAG, "Mode enter (MAJOR, oct %u-%u)",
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

    s_sel_shown    = false;
    s_sel_flash_us = 0;
    s_active = false;
    piano_keyboard_set_bitmask_sender(sound_comm_send_keypress_bits);
    chord_ui_exit();
    ESP_LOGI(TAG, "Mode exit");
}
