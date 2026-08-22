/*
 * mode_chord.c — Chord mode handler
 *
 * Key-driven chord machine:
 *   White keys C–B   → chord trigger on that root
 *   C_HIGH button    → accidental cycle Natural → Sharp → Flat
 *   C# / D# / F# / G# / A# → modifier toggles (3rd / 7th / 5th / Sus / Ext)
 *   M1 disc          → octave shift
 *
 * Logic only — all UI lives in ui/ui_chord_mode.c.
 */
#include "modes/mode_chord.h"
#include "core/cmd_protocol.h"
#include "comm/sound_comm.h"
#include "input/piano_keyboard.h"
#include "ui/ui_chord_mode.h"
#include "esp_log.h"
#include <stdio.h>
#include <string.h>

static const char *TAG = "SYNTH";

/* ── Accidental state (C_HIGH button) ───────────── */
typedef enum {
    CHORD_ACC_NATURAL = 0,
    CHORD_ACC_SHARP   = 1,
    CHORD_ACC_FLAT    = 2
} chord_acc_t;

/* ── Chord state ───────────────────────────────── */
static chord_acc_t s_acc      = CHORD_ACC_NATURAL;
static uint8_t     s_third    = 0;  /* 0=Maj, 1=Min */
static uint8_t     s_seventh  = 0;  /* 0=Off, 1=Dom7, 2=Maj7 */
static uint8_t     s_fifth    = 0;  /* 0=P5, 1=b5, 2=#5 */
static uint8_t     s_sus      = 0;  /* 0=Off, 1=Sus2, 2=Sus4 */
static uint8_t     s_ext      = 0;  /* 0=Off, 1=Add9, 2=#9 */
static int8_t      s_octave   = 0;  /* M1 disc: -2..+2 */

static bool     s_active        = false;
static uint8_t  s_sounding_key  = 0;      /* white key MIDI note in use */
static uint8_t  s_sounding_base = 0;      /* absolute MIDI note of root */
static uint8_t  s_sounding_root = 0;      /* pitch class 0-11 (name/log) */
static int8_t   s_sounding_intervals[5] = {0};
static uint8_t  s_sounding_count = 0;
static uint8_t  s_key_count = 0;          /* white keys currently held */

/* M0/M1 role placeholders (AUX1 / AUX3) — chord-scoped state */
#define CH_M0_ROLE_COUNT 3
#define CH_M1_ROLE_COUNT 3
static uint8_t s_ch_m0_role = 0;
static uint8_t s_ch_m1_role = 0;

/* ── Name tables ───────────────────────────────── */
static const char *s_root_names[12] = {
    "C","C#","D","D#","E","F","F#","G","G#","A","A#","B"
};

/* ── Helpers ───────────────────────────────────── */

static int8_t acc_offset(void)
{
    return (s_acc == CHORD_ACC_SHARP) ? 1 : (s_acc == CHORD_ACC_FLAT) ? -1 : 0;
}

/* Build the sounding interval list from the modifier state. */
static void chord_build_intervals(int8_t *out, uint8_t *count)
{
    uint8_t c = 0;
    out[c++] = 0;                                /* root */
    if (s_fifth == 1)      out[c++] = 6;         /* b5 */
    else if (s_fifth == 2) out[c++] = 8;         /* #5 */
    else                   out[c++] = 7;         /* perfect 5 */
    if (s_sus == 1)        out[c++] = 2;         /* sus2 replaces 3rd */
    else if (s_sus == 2)   out[c++] = 5;         /* sus4 replaces 3rd */
    else                   out[c++] = (s_third == 1) ? 3 : 4;
    if (s_seventh == 1)    out[c++] = 10;        /* dom7 */
    else if (s_seventh == 2) out[c++] = 11;      /* maj7 */
    if (s_ext == 1)        out[c++] = 14;        /* add9 */
    else if (s_ext == 2)   out[c++] = 15;        /* #9 */
    *count = c;
}

/* Build the chord symbol, e.g. "Cm7", "F#aug", "G7sus4", "Bdim".
 * When no key is held, no chord name is shown at all. */
static void chord_build_name(char *buf, size_t len)
{
    if (!s_active) {
        /* Never emit an empty string: an empty label is 0 pixels tall and
         * the partial renderer's row loop can hang on a 0-height invalid
         * area (the CPU1 watchdog).  A single space renders blank but
         * keeps the label one line tall. */
        snprintf(buf, len, " ");
        return;
    }

    /* Root shown = pitch class of the sounding base note (the accidental
     * is already baked into the base). */
    int semitone = (int)s_sounding_root;

    snprintf(buf, len, "%s", s_root_names[semitone]);
    size_t pos = strlen(buf);

    bool is_dim = (s_third == 1 && s_fifth == 1 &&
                   s_seventh == 0 && s_sus == 0 && s_ext == 0);

    if (s_sus == 1)          pos += snprintf(buf + pos, len - pos, "sus2");
    else if (s_sus == 2)     pos += snprintf(buf + pos, len - pos, "sus4");
    else if (s_third == 1)   pos += snprintf(buf + pos, len - pos,
                                              is_dim ? "dim" : "m");

    if (!is_dim) {
        if (s_fifth == 1)      pos += snprintf(buf + pos, len - pos, "b5");
        else if (s_fifth == 2) pos += snprintf(buf + pos, len - pos, "aug");
    }

    if (s_seventh == 1)       pos += snprintf(buf + pos, len - pos, "7");
    else if (s_seventh == 2)  pos += snprintf(buf + pos, len - pos, "maj7");

    if (s_ext == 1)           pos += snprintf(buf + pos, len - pos, "add9");
    else if (s_ext == 2)      pos += snprintf(buf + pos, len - pos, "#9");

    (void)pos;
}

/* Push the full machine state to the UI. */
static void chord_refresh_ui(void)
{
    char name[32];
    chord_build_name(name, sizeof(name));
    chord_ui_update(name, (uint8_t)s_acc, s_third, s_seventh,
                    s_fifth, s_sus, s_ext, s_ch_m0_role, s_ch_m1_role);
}

/* Stop the sounding chord with the base + intervals it was played at. */
static void chord_stop_notes(void)
{
    if (!s_active) return;
    sound_comm_stop_chord_notes(s_sounding_base, s_sounding_intervals,
                                s_sounding_count);
    s_active = false;
}

/* Compute the absolute MIDI root note for a white key, current accidental
 * and octave.  The accidental shifts the NOTE (±1), not just the pitch
 * class — so C♭ sits one semitone BELOW C, never a B an octave up. */
static uint8_t chord_base_for_key(uint8_t note)
{
    int base = 60 + ((int)note - 60) + ((int)s_octave * 12) + (int)acc_offset();
    if (base < 0) base = 0;
    if (base > 115) base = 115;
    return (uint8_t)base;
}

/* (Re)start the chord with current modifiers, accidental and octave. */
static void chord_start(uint8_t note, uint8_t velocity)
{
    chord_stop_notes();

    s_sounding_key  = note;
    s_sounding_base = chord_base_for_key(note);
    s_sounding_root = (uint8_t)(s_sounding_base % 12);
    chord_build_intervals(s_sounding_intervals, &s_sounding_count);

    /* Log every played MIDI note — same math as sound_comm_play_chord_notes */
    int base = (int)s_sounding_base;
    char notes[48] = "";
    int pos = 0;
    for (uint8_t i = 0; i < s_sounding_count; i++) {
        int n = base + (int)s_sounding_intervals[i];
        if (n < 0) n = 0;
        if (n > 127) n = 127;
        pos += snprintf(notes + pos, sizeof(notes) - pos, "%s%d",
                        i == 0 ? "" : " ", n);
    }

    ESP_LOGI(TAG, "Chord ON: key=%u → base=%d (%s) oct=%d notes=%s",
             note, base, s_root_names[s_sounding_root], (int)s_octave, notes);
    sound_comm_play_chord_notes(s_sounding_base, s_sounding_intervals,
                                s_sounding_count, velocity);
    s_active = true;
    chord_refresh_ui();
}

/* Modifier changed: re-voice the held chord so it morphs live. */
static void chord_revoice(void)
{
    if (!s_active) { chord_refresh_ui(); return; }

    sound_comm_stop_chord_notes(s_sounding_base, s_sounding_intervals,
                                s_sounding_count);

    /* Accidental / octave may have changed — recompute the absolute base. */
    s_sounding_base = chord_base_for_key(s_sounding_key);
    s_sounding_root = (uint8_t)(s_sounding_base % 12);
    chord_build_intervals(s_sounding_intervals, &s_sounding_count);

    sound_comm_play_chord_notes(s_sounding_base, s_sounding_intervals,
                                s_sounding_count, 100);
    chord_refresh_ui();
}

/* ── Public API ─────────────────────────────────── */

void chord_update_notches(uint8_t m0_notch, uint8_t m1_notch)
{
    (void)m0_notch;   /* M0 unused — quality now lives on the black keys */
    int8_t octave = (int8_t)(m1_notch % 5) - 2;
    if (octave == s_octave) return;
    s_octave = octave;
    if (s_active) chord_revoice();   /* keep held chord in tune */
}

void chord_key_event(uint8_t note, uint8_t velocity, bool on)
{
    /* ── Black keys: cycle modifiers on press, ignore release ── */
    switch (note) {
    case 61:  /* C# — 3rd: Maj ↔ Min */
        if (on) { s_third = (s_third + 1) % 2; chord_revoice(); }
        return;
    case 63:  /* D# — 7th: Dom7 → Maj7 → Off */
        if (on) { s_seventh = (s_seventh + 1) % 3; chord_revoice(); }
        return;
    case 66:  /* F# — 5th: P5 → b5 → #5 */
        if (on) { s_fifth = (s_fifth + 1) % 3; chord_revoice(); }
        return;
    case 68:  /* G# — Sus: Off → Sus2 → Sus4 */
        if (on) { s_sus = (s_sus + 1) % 3; chord_revoice(); }
        return;
    case 70:  /* A# — Ext: Off → Add9 → #9 */
        if (on) { s_ext = (s_ext + 1) % 3; chord_revoice(); }
        return;
    default:
        break;  /* white keys fall through */
    }

    /* ── White keys: chord triggers (retrigger on every press) ── */
    if (on) {
        s_key_count++;
        chord_start(note, velocity);
    } else {
        if (s_key_count > 0) s_key_count--;
        if (s_key_count == 0) {
            chord_stop_notes();
            chord_refresh_ui();
        }
    }
}

void chord_accidental_toggle(void)
{
    s_acc = (chord_acc_t)(((uint8_t)s_acc + 1) % 3);
    ESP_LOGI(TAG, "Accidental → %s",
             s_acc == CHORD_ACC_NATURAL ? "natural" :
             s_acc == CHORD_ACC_SHARP   ? "sharp" : "flat");
    if (s_active) chord_revoice();   /* morph the held chord live */
    else chord_refresh_ui();
}

void chord_cycle_m0_role(void)
{
    s_ch_m0_role = (uint8_t)((s_ch_m0_role + 1) % CH_M0_ROLE_COUNT);
    ESP_LOGI(TAG, "M0 role → %d", (int)s_ch_m0_role);
    chord_refresh_ui();
}

void chord_cycle_m1_role(void)
{
    s_ch_m1_role = (uint8_t)((s_ch_m1_role + 1) % CH_M1_ROLE_COUNT);
    ESP_LOGI(TAG, "M1 role → %d", (int)s_ch_m1_role);
    chord_refresh_ui();
}

void chord_mode_enter(void)
{
    /* Default machine state: Major triad, Natural accidental. */
    s_acc     = CHORD_ACC_NATURAL;
    s_third   = 0;
    s_seventh = 0;
    s_fifth   = 0;
    s_sus     = 0;
    s_ext     = 0;
    s_octave  = 0;
    s_active  = false;
    s_key_count = 0;

    sound_comm_send(CMD_ALL_NOTES_OFF, NULL, 0);

    /* Free Play's M1 BEND leaves Board C's global pitch bend wherever the
     * disc last set it — reset to centre (8192 = no bend) so chords in
     * this mode are never transposed by a leftover bend value. */
    sound_comm_pitch_bend(8192);

    piano_keyboard_set_bitmask_sender(NULL);
    chord_ui_enter();
    chord_refresh_ui();
}

void chord_mode_exit(void)
{
    chord_stop_notes();
    piano_keyboard_set_bitmask_sender(sound_comm_send_keypress_bits);
    chord_ui_exit();
}
