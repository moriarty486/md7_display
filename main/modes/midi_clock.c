/*
 * midi_clock.c — see midi_clock.h
 *
 * Start, Continue and Stop arrive on the receive task, in order with the beat
 * pulses (the same task calls the pages' pulse handlers), so a Start is seen
 * before the first pulse of the new run. The page functions they call are
 * the ones that already run from that task.
 */
#include "midi_clock.h"
#include "midi_clock_map.h"

#include <stdio.h>

#include "comm/sound_comm.h"
#include "core/synthesizer_app.h"
#include "esp_log.h"
#include "md7_protocol.h"
#include "modes/mode_drum_looper.h"
#include "modes/mode_sequencer.h"
#include "nvs.h"

static const char *TAG = "MIDI_CLK";

#define NVS_NS   "md7midi"
#define KEY_MODE "clk"

static uint8_t s_mode = MD7_CLOCK_INTERNAL;
static bool s_loaded;
static bool s_sent_valid;           /* Board C knows s_mode */
static bool s_c_alive_last;
static volatile uint8_t s_state = MD7_CLOCK_STATE_OFF;
static volatile uint16_t s_bpm;

static void load(void)
{
    if (s_loaded) return;
    s_loaded = true;
    nvs_handle_t h;
    uint8_t v = MD7_CLOCK_INTERNAL;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, KEY_MODE, &v) != ESP_OK) v = MD7_CLOCK_INTERNAL;
        nvs_close(h);
    }
    s_mode = mclk_clean_mode(v);
}

uint8_t midi_clock_mode(void)
{
    load();
    return s_mode;
}

void midi_clock_set_mode(uint8_t mode)
{
    load();
    mode = mclk_clean_mode(mode);
    if (mode == s_mode) return;
    s_mode = mode;
    s_sent_valid = false;           /* poll sends it */
    s_state = MD7_CLOCK_STATE_OFF;  /* until Board C says otherwise */
    s_bpm = 0;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, KEY_MODE, s_mode);
        nvs_commit(h);
        nvs_close(h);
    }
    ESP_LOGI(TAG, "clock mode -> %u", (unsigned)s_mode);
}

void midi_clock_cycle(int delta)
{
    load();
    int m = ((int)s_mode + (delta < 0 ? 2 : 1)) % 3;
    midi_clock_set_mode((uint8_t)m);
}

const char *midi_clock_label(void)
{
    static char buf[16];
    load();
    switch (s_mode) {
    case MD7_CLOCK_SEND:
        return "Send";
    case MD7_CLOCK_EXTERNAL:
        if (s_state == MD7_CLOCK_STATE_LOCKED) {
            snprintf(buf, sizeof(buf), "Ext %u", (unsigned)s_bpm);
            return buf;
        }
        return s_state == MD7_CLOCK_STATE_LOST ? "Ext lost" : "External";
    default:
        return "Internal";
    }
}

void midi_clock_poll(void)
{
    load();
    bool alive = sound_comm_is_alive();
    if (alive && !s_c_alive_last) s_sent_valid = false;   /* Board C restarted */
    s_c_alive_last = alive;
    if (alive && !s_sent_valid) {
        uint8_t m = s_mode;
        if (sound_comm_send(CMD_MIDI_CLOCK_MODE, &m, 1) == ESP_OK) s_sent_valid = true;
    }
}

void midi_clock_on_state(uint8_t state, uint16_t bpm)
{
    if (state > MD7_CLOCK_STATE_LOST) return;
    s_state = state;
    s_bpm = bpm;
    /* The pages repaint on their own beat; a stopped one picks it up next. */
}

bool midi_clock_in_transport(uint8_t byte)
{
    if (byte != 0xFA && byte != 0xFB && byte != 0xFC) return false;
    if (midi_clock_mode() != MD7_CLOCK_EXTERNAL) return true;   /* ignore */

    switch (synthesizer_app_current_page()) {
    case PAGE_SEQUENCER:
        seq_midi_transport(mclk_transport_act(byte, seq_get_transport() != SEQ_TRANSPORT_STOP));
        break;
    case PAGE_LOOPER:
        looper_midi_transport(mclk_transport_act(byte, looper_is_playing()));
        break;
    default:
        break;      /* other pages have no transport */
    }
    return true;
}

uint16_t midi_clock_bpm(uint16_t own)
{
    return mclk_display_bpm(own, s_state, s_bpm);
}

void midi_clock_out_start(uint8_t align)
{
    if (midi_clock_mode() != MD7_CLOCK_SEND) return;
    uint8_t d[2] = { MD7_TRANSPORT_START, align };
    sound_comm_send(CMD_MIDI_TRANSPORT, d, sizeof(d));
}

void midi_clock_out_stop(void)
{
    if (midi_clock_mode() != MD7_CLOCK_SEND) return;
    uint8_t d[2] = { MD7_TRANSPORT_STOP, 0 };
    sound_comm_send(CMD_MIDI_TRANSPORT, d, sizeof(d));
}
