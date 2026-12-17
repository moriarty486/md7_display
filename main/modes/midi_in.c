/*
 * midi_in.c — play and control Free Play, and play the Beat & Sampler pads,
 * from a MIDI host, and tell it what is set
 *
 * Messages arrive on the Board C receive task and are queued; the poll task
 * applies them through the same functions the keys and discs use, so the
 * screen stays in step.  Ignored outside Free Play and Beat & Sampler; the
 * pads only take notes 60-72 (see midi_in_map_pads()).
 */
#include "midi_in.h"
#include "midi_echo.h"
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
/* One report to the host per this long, so a spinning disc or a full state
 * dump can't flood a Bluetooth link. */
#define REPORT_US      20000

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
static midi_state_t s_heard;         /* what the host was last told */
static bool     s_heard_valid;
static int64_t  s_report_at_us;
/* What the host set with CC7, CC11 and CC10 (neutral until it does), and
 * whether Board C is playing it now.  Only Free Play takes it, so leaving
 * hands the neutral mix back and returning applies it again.  The unit's own
 * volume is a different control: it never moves these, and nothing here is
 * sent back to the host, so the two cannot echo each other. */
static uint8_t  s_part[MIDI_PART_COUNT];
static bool     s_part_on;
static synth_mode_t s_last_mode = (synth_mode_t)-1;

static const uint8_t PART_PARAM[MIDI_PART_COUNT] = {
    PARAM_PART_VOLUME, PARAM_PART_EXPRESSION, PARAM_PART_PAN,
};

void midi_in_init(void)
{
    for (int i = 0; i < MIDI_PART_COUNT; i++) s_part[i] = midi_part_neutral(i);
    if (!s_queue) s_queue = xQueueCreate(QUEUE_LEN, sizeof(midi_msg_t));
}

/* Play the host's mix (or the neutral one) on Board C. */
static void part_send(bool host_mix)
{
    for (int i = 0; i < MIDI_PART_COUNT; i++) {
        sound_comm_set_param(PART_PARAM[i], host_mix ? s_part[i] : midi_part_neutral(i));
    }
    s_part_on = host_mix;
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
    if (s_part_on) part_send(false);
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

/* The host set these itself, so don't send them back to it. */
static void heard_param(uint8_t param)
{
    midi_state_t now;
    freeplay_midi_snapshot(&now);
    for (int i = 0; i < MIDI_CC_PARAM_COUNT; i++) {
        if (MIDI_CC_PARAMS[i].param == param) s_heard.value[i] = now.value[i];
    }
}

static void heard_patch(void)
{
    midi_state_t now;
    freeplay_midi_snapshot(&now);
    s_heard.patch = now.patch;
}

static void report_changes(void)
{
    int64_t now_us = esp_timer_get_time();
    if (now_us < s_report_at_us) return;

    midi_state_t now;
    freeplay_midi_snapshot(&now);
    midi_report_t r;
    if (!midi_echo_next(&s_heard, &now, &r)) return;
    s_report_at_us = now_us + REPORT_US;
    if (r.is_patch) {
        sound_comm_midi_cc(0, (uint8_t)(r.patch / 128));
        sound_comm_midi_program((uint8_t)(r.patch % 128));
    } else {
        sound_comm_midi_cc(r.cc, r.value);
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
        heard_patch();
        s_save_at_us = esp_timer_get_time() + PATCH_SAVE_US;
        break;
    case MIDI_ACT_PARAM:
        freeplay_midi_param(a->param, (uint8_t)a->value);
        heard_param(a->param);
        break;
    case MIDI_ACT_PART: {
        int i = midi_part_index(a->param);
        if (i < 0) break;
        s_part[i] = (uint8_t)a->value;
        sound_comm_set_param(a->param, s_part[i]);
        break;
    }
    case MIDI_ACT_STATE_REQUEST:
        midi_echo_forget(&s_heard);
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
        /* Expression goes back to full; volume and pan are left (RP-015). */
        s_part[1] = MIDI_PART_EXPRESSION_NEUTRAL;
        sound_comm_set_param(PARAM_PART_EXPRESSION, s_part[1]);
        break;
    case MIDI_ACT_NONE:
        break;
    }
}

void midi_in_poll(void)
{
    if (!s_queue) return;

    synth_mode_t mode = synthesizer_app_get_mode();
    bool free_play = mode == SYNTH_MODE_FREE_PLAY;
    bool pads      = mode == SYNTH_MODE_BEAT_SAMPLER;
    /* Changing page: let go of whatever the host was holding on the last. */
    if (mode != s_last_mode) {
        release_all();
        s_last_mode = mode;
    }
    /* Start from how things are: only later changes are news. */
    if (free_play && !s_part_on) part_send(true);
    if (free_play && !s_heard_valid) {
        freeplay_midi_snapshot(&s_heard);
        s_heard_valid = true;
    }

    midi_msg_t m;
    while (xQueueReceive(s_queue, &m, 0) == pdTRUE) {
        if (free_play) {
            midi_action_t a = midi_in_map(m.msg, m.len, midi_mode_channel(), &s_bank);
            apply(&a);
        } else if (pads) {
            midi_action_t a = midi_in_map_pads(m.msg, m.len, midi_mode_channel());
            apply(&a);
        }
    }
    if (free_play) {
        freeplay_midi_flush();
        report_changes();
    }

    if (s_save_at_us && esp_timer_get_time() >= s_save_at_us) {
        s_save_at_us = 0;
        sfx_save_to_nvs();
    }
}
