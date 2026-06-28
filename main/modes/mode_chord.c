/*
 * mode_chord.c — Chord mode handler
 * Extracted from synthesizer_app.c
 */
#include "modes/mode_chord.h"
#include "comm/sound_comm.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "SYNTH";

/* ── Chord state ───────────────────────────────── */
static uint8_t  s_chord_quality = 0;
static int8_t   s_chord_octave  = 0;
bool     s_chord_active  = false;  /* non-static for synthesizer_app.c cleanup */
static uint8_t  s_last_chord_root = 0;

/* ── Chord name tables ─────────────────────────── */
static const char *s_root_names[12] = {
    "C","C#","D","D#","E","F","F#","G","G#","A","A#","B"
};
static const char *s_qual_names[8] = {"Maj","Min","Dim","Aug","Dom7","Maj7","Min7","m7b5"};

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

    if (lvgl_port_lock(pdMS_TO_TICKS(20))) {
        if (s_chord_label) {
            char buf[32];
            if (s_chord_active) {
                snprintf(buf, sizeof(buf), "%s%s  C%d",
                         s_root_names[s_last_chord_root], s_qual_names[quality],
                         4 + (int)octave);
            } else {
                snprintf(buf, sizeof(buf), "%s  C%d",
                         s_qual_names[quality], 4 + (int)octave);
            }
            lv_label_set_text(s_chord_label, buf);
            lv_obj_remove_flag(s_chord_label, LV_OBJ_FLAG_HIDDEN);
        }
        lvgl_port_unlock();
    }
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

    if (lvgl_port_lock(pdMS_TO_TICKS(20))) {
        if (s_chord_label) {
            char buf[32];
            snprintf(buf, sizeof(buf), "%s%s  C%d",
                     s_root_names[root], s_qual_names[s_chord_quality],
                     4 + (int)s_chord_octave);
            lv_label_set_text(s_chord_label, buf);
        }
        lvgl_port_unlock();
    }
}

void chord_note_off(void)
{
    if (s_chord_active) {
        ESP_LOGI(TAG, "Chord OFF: %s%s oct=%d",
                 s_root_names[s_last_chord_root], s_qual_names[s_chord_quality],
                 s_chord_octave);
        sound_comm_stop_chord(s_last_chord_root, s_chord_quality, s_chord_octave);
        s_chord_active = false;

        if (lvgl_port_lock(pdMS_TO_TICKS(20))) {
            if (s_chord_label) {
                char buf[32];
                snprintf(buf, sizeof(buf), "%s  C%d",
                         s_qual_names[s_chord_quality], 4 + (int)s_chord_octave);
                lv_label_set_text(s_chord_label, buf);
            }
            lvgl_port_unlock();
        }
    }
}
