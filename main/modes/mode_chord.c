/*
 * mode_chord.c — Chord mode handler
 * Logic only — all UI lives in ui/ui_chord_mode.c.
 */
#include "modes/mode_chord.h"
#include "core/cmd_protocol.h"
#include "comm/sound_comm.h"
#include "input/piano_keyboard.h"
#include "ui/ui_chord_mode.h"
#include "esp_log.h"
#include <stdio.h>

static const char *TAG = "SYNTH";

/* ── Chord state ───────────────────────────────── */
static uint8_t  s_chord_quality = 0;
static int8_t   s_chord_octave  = 0;
static bool     s_chord_active  = false;
static uint8_t  s_last_chord_root = 0;

/* ── Chord name tables ─────────────────────────── */
static const char *s_root_names[12] = {
    "C","C#","D","D#","E","F","F#","G","G#","A","A#","B"
};
static const char *s_qual_names[8] = {"Maj","Min","Dim","Aug","Dom7","Maj7","Min7","m7b5"};

/* ── Label helper ──────────────────────────────── */

static void chord_refresh_label(void)
{
    char buf[32];
    if (s_chord_active) {
        snprintf(buf, sizeof(buf), "%s%s  C%d",
                 s_root_names[s_last_chord_root], s_qual_names[s_chord_quality],
                 4 + (int)s_chord_octave);
    } else {
        snprintf(buf, sizeof(buf), "%s  C%d",
                 s_qual_names[s_chord_quality], 4 + (int)s_chord_octave);
    }
    chord_ui_set_chord_text(buf);
}

/* ── Public API ─────────────────────────────────── */

void chord_update_notches(uint8_t m0_notch, uint8_t m1_notch)
{
    uint8_t quality = m0_notch % 8;
    int8_t  octave  = (int8_t)(m1_notch % 5) - 2;

    if (quality == s_chord_quality && octave == s_chord_octave) return;

    if (s_chord_active) {
        sound_comm_stop_chord(s_last_chord_root, s_chord_quality, s_chord_octave);
    }

    s_chord_quality = quality;
    s_chord_octave  = octave;

    if (s_chord_active) {
        sound_comm_play_chord(s_last_chord_root, s_chord_quality,
                              s_chord_octave, 100);
    }

    chord_refresh_label();
}

void chord_note_on(uint8_t note, uint8_t velocity)
{
    uint8_t root = (note - 60) % 12;
    s_last_chord_root = root;
    ESP_LOGI(TAG, "Chord ON: %s%s oct=%d",
             s_root_names[root], s_qual_names[s_chord_quality],
             s_chord_octave);
    sound_comm_play_chord(root, s_chord_quality, s_chord_octave, velocity);
    s_chord_active = true;
    chord_refresh_label();
}

void chord_note_off(void)
{
    if (s_chord_active) {
        ESP_LOGI(TAG, "Chord OFF: %s%s oct=%d",
                 s_root_names[s_last_chord_root], s_qual_names[s_chord_quality],
                 s_chord_octave);
        sound_comm_stop_chord(s_last_chord_root, s_chord_quality, s_chord_octave);
        s_chord_active = false;
        chord_refresh_label();
    }
}

void chord_mode_enter(void)
{
    s_chord_active = false;
    sound_comm_send(CMD_ALL_NOTES_OFF, NULL, 0);
    piano_keyboard_set_bitmask_sender(NULL);
    chord_ui_enter();
    chord_refresh_label();
}

void chord_mode_exit(void)
{
    chord_note_off();
    piano_keyboard_set_bitmask_sender(sound_comm_send_keypress_bits);
    chord_ui_exit();
}
