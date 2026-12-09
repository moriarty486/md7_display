/*
 * midi_in.c — play and control Free Play from a MIDI host
 *
 * Messages arrive on the Board C receive task and are queued; the poll task
 * applies them through the same functions the keys and discs use, so the
 * screen stays in step.  Ignored outside Free Play.
 */
#include "midi_in.h"
#include "midi_in_map.h"

#include <stdbool.h>
#include <string.h>

#include "comm/sound_comm.h"
#include "core/synthesizer_app.h"
#include "md7_protocol.h"
#include "modes/mode_freeplay.h"
#include "modes/mode_midi.h"
#include "modes/mode_sfx.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

static const char *TAG = "MIDI_IN";

#define QUEUE_LEN      64
/* Save the patch once a controller has stopped scrolling, not per message. */
#define PATCH_SAVE_US  2000000

typedef struct {
    uint8_t len;
    uint8_t msg[3];
} midi_msg_t;

static QueueHandle_t s_queue;
static uint8_t  s_bank;
static uint32_t s_held[4];           /* notes this module has switched on */
static bool     s_sustain;
static bool     s_bent;
static int64_t  s_save_at_us;        /* 0 = nothing to save */

void midi_in_init(void)
{
    if (!s_queue) s_queue = xQueueCreate(QUEUE_LEN, sizeof(midi_msg_t));
}

void midi_in_push(const uint8_t *msg, size_t len)
{
    if (!s_queue || !msg || len < 1 || len > 3) return;
    midi_msg_t m = { .len = (uint8_t)len };
    memcpy(m.msg, msg, len);
    if (xQueueSend(s_queue, &m, 0) != pdTRUE) {
        ESP_LOGW(TAG, "queue full, message dropped");
    }
}

static void set_sustain(bool on)
{
    s_sustain = on;
    sound_comm_set_sustain(on);
}

static void note_off(uint8_t note)
{
    s_held[note >> 5] &= ~(1u << (note & 31));
    sound_comm_send_note(CMD_NOTE_OFF, note, 0);
}

/* Leaving Free Play: the matching note offs would be ignored, so let go of
 * everything MIDI is holding. */
static void release_all(void)
{
    if (s_sustain) set_sustain(false);
    for (int n = 0; n < 128; n++) {
        if (s_held[n >> 5] & (1u << (n & 31))) note_off((uint8_t)n);
    }
    if (s_bent) {
        s_bent = false;
        freeplay_midi_bend(8192);
        sound_comm_pitch_bend(8192);     /* now: flush only runs in Free Play */
    }
}

static void apply(const midi_action_t *a)
{
    switch (a->act) {
    case MIDI_ACT_NOTE_ON:
        s_held[a->note >> 5] |= 1u << (a->note & 31);
        sound_comm_send_note(CMD_NOTE_ON, a->note, (uint8_t)a->value);
        break;
    case MIDI_ACT_NOTE_OFF:
        note_off(a->note);
        break;
    case MIDI_ACT_BEND:
        s_bent = a->value != 8192;
        freeplay_midi_bend(a->value);
        break;
    case MIDI_ACT_SUSTAIN:
        set_sustain(a->value != 0);
        break;
    case MIDI_ACT_PATCH:
        /* While the sound browser is open the player is choosing by hand. */
        if (sfx_mode_is_active()) break;
        freeplay_set_patch(a->value);
        sfx_set_current_fx(a->value);
        s_save_at_us = esp_timer_get_time() + PATCH_SAVE_US;
        break;
    case MIDI_ACT_PARAM:
        freeplay_midi_param(a->param, (uint8_t)a->value);
        break;
    case MIDI_ACT_ALL_NOTES_OFF:
        memset(s_held, 0, sizeof(s_held));
        sound_comm_send(CMD_ALL_NOTES_OFF, NULL, 0);
        break;
    case MIDI_ACT_RESET_CONTROLLERS:
        s_bent = false;
        freeplay_midi_bend(8192);
        set_sustain(false);
        freeplay_midi_param(PARAM_FILTER_MOD, 0);
        break;
    case MIDI_ACT_NONE:
        break;
    }
}

void midi_in_poll(void)
{
    if (!s_queue) return;

    bool free_play = synthesizer_app_get_mode() == SYNTH_MODE_FREE_PLAY;
    if (!free_play) release_all();

    midi_msg_t m;
    while (xQueueReceive(s_queue, &m, 0) == pdTRUE) {
        if (!free_play) continue;
        midi_action_t a = midi_in_map(m.msg, m.len, midi_mode_channel(), &s_bank);
        apply(&a);
    }
    if (free_play) freeplay_midi_flush();

    if (s_save_at_us && esp_timer_get_time() >= s_save_at_us) {
        s_save_at_us = 0;
        sfx_save_to_nvs();
    }
}
