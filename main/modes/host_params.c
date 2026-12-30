/*
 * host_params.c — see host_params.h.
 */
#include "modes/host_params.h"

#include <string.h>

#include "comm/motor_comm.h"
#include "comm/sound_comm.h"
#include "core/synthesizer_app.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "hw/board_led.h"
#include "modes/host_link.h"
#include "modes/host_req.h"
#include "modes/mode_diag.h"
#include "modes/mode_drum_looper.h"
#include "modes/mode_freeplay.h"
#include "modes/mode_midi.h"
#include "modes/mode_settings.h"
#include "modes/mode_sfx.h"
#include "state/synth_state.h"
#include "ui/ui_mode_nav.h"

static const char *TAG = "HOST_PARAMS";

extern synth_state_t s_synth_state;

#define QUEUE_LEN          8
#define NOTICE_US      20000      /* values that change continuously */
#define PATCH_SAVE_US 2000000     /* once the host has stopped scrolling */
/* A reply has to leave before Board C restarts under it. */
#define REBOOT_DELAY_US 150000
/* How long the M0 disc takes to reach an octave the host asked for. */
#define OCTAVE_SETTLE_US 900000

typedef struct {
    uint8_t len;
    uint8_t data[HOST_RSP_MAX];
} request_t;

static QueueHandle_t s_queue;
static host_req_t    s_req;
static int64_t       s_notice_at_us;
static int64_t       s_patch_save_us;      /* 0 = nothing to save       */
static int64_t       s_usb_audio_at_us;    /* 0 = nothing waiting       */
static bool          s_usb_audio_wanted;
static int64_t       s_usb_midi_at_us;     /* 0 = nothing waiting       */
static bool          s_usb_midi_wanted;
static int64_t       s_octave_until_us;
static int8_t        s_octave_target;
static synth_mode_t  s_mode_wanted = SYNTH_MODE_COUNT;   /* COUNT = none */
static bool          s_bent;               /* the host left bend off-centre */

static bool in_free_play(void)
{
    return synthesizer_app_get_mode() == SYNTH_MODE_FREE_PLAY &&
           !sfx_mode_is_active() && !mode_nav_is_active();
}

static int16_t get(void *ctx, uint8_t page, uint8_t id)
{
    (void)ctx;
    if (page == MD7_PAGE_SOUND) {
        if (id == MD7_SOUND_OCTAVE) {
            /* Board B reports the octaves the disc passes on its way. */
            return esp_timer_get_time() < s_octave_until_us
                       ? s_octave_target : s_synth_state.current_octave;
        }
        return freeplay_host_get(id);
    }
    if (page == MD7_PAGE_MIDI) {
        if (id == MD7_MIDI_USB && s_usb_midi_at_us) return s_usb_midi_wanted;
        return midi_mode_host_get(id);
    }
    if (page == MD7_PAGE_VOLUMES) return synthesizer_app_get_output_vol(id);
    if (page == MD7_PAGE_LOOPER) return looper_host_get(id);
    switch (id) {
    case MD7_SETTING_USB_AUDIO:
        return s_usb_audio_at_us ? s_usb_audio_wanted
                                 : s_synth_state.usb_audio_enabled;
    case MD7_SETTING_DUAL_OUT:       return s_synth_state.dual_out_enabled;
    case MD7_SETTING_LED_BRIGHTNESS: return s_synth_state.led_brightness;
    case MD7_SETTING_MIC_GAIN:       return s_synth_state.mic_vol;
    default:                         return 0;
    }
}

/* The M0 disc is the octave knob, at 72° a step (see mode_freeplay's note
 * tracker).  Only Free Play owns it. */
static void set_octave(int8_t octave)
{
    if (!in_free_play()) return;
    s_synth_state.current_octave = octave;
    s_octave_target = octave;
    s_octave_until_us = esp_timer_get_time() + OCTAVE_SETTLE_US;
    motor_comm_set_angle(0, (uint16_t)((octave * 7200 + 36000) % 36000));
}

static void set_sound(uint8_t id, int16_t value)
{
    if (id == MD7_SOUND_OCTAVE) {
        set_octave((int8_t)value);
        return;
    }
    if (id == MD7_SOUND_PATCH) {
        /* While the sound browser is open the player is choosing by hand. */
        if (sfx_mode_is_active()) return;
        freeplay_host_set(id, value);
        sfx_set_current_fx((uint16_t)value);
        s_patch_save_us = esp_timer_get_time() + PATCH_SAVE_US;
        return;
    }
    freeplay_host_set(id, value);
    if (id == MD7_SOUND_BEND) s_bent = value != 0;
}

static void set_setting(uint8_t id, int16_t value)
{
    switch (id) {
    case MD7_SETTING_USB_AUDIO:
        if (value == get(NULL, MD7_PAGE_SETTINGS, id)) return;
        s_usb_audio_wanted = value != 0;
        s_usb_audio_at_us = esp_timer_get_time() + REBOOT_DELAY_US;
        break;
    case MD7_SETTING_DUAL_OUT:
        if (value == s_synth_state.dual_out_enabled) return;
        s_synth_state.dual_out_enabled = value != 0;
        synthesizer_app_save_hw_deferred();
        sound_comm_set_dual_out(s_synth_state.dual_out_enabled);
        settings_value_changed(false);
        break;
    case MD7_SETTING_LED_BRIGHTNESS:
        s_synth_state.led_brightness = (uint8_t)value;
        s_setting_brightness = (uint8_t)value;
        led_strip_set_brightness((uint8_t)value);
        synthesizer_app_save_hw_deferred();
        settings_value_changed(true);
        break;
    case MD7_SETTING_MIC_GAIN:
        synthesizer_app_set_mic_vol((uint8_t)value);
        break;
    default:
        break;
    }
}

/* USB MIDI restarts Board C into the other USB role, so the reply (and the
 * value it carries) goes out first, as for USB audio.  Bluetooth can't turn
 * on while USB is on, nor USB while Bluetooth is: the reply shows no change. */
static void set_midi(uint8_t id, int16_t value)
{
    if (id != MD7_MIDI_USB) {
        midi_mode_host_set(id, value);
        return;
    }
    if (value == get(NULL, MD7_PAGE_MIDI, id)) return;
    if (value && midi_mode_host_get(MD7_MIDI_BLUETOOTH)) return;
    s_usb_midi_wanted = value != 0;
    s_usb_midi_at_us = esp_timer_get_time() + REBOOT_DELAY_US;
}

static bool set(void *ctx, uint8_t page, uint8_t id, int16_t value)
{
    (void)ctx;
    /* The editor is writing the card, and a patch may load from it. */
    if (host_link_syncing()) return false;
    if (page == MD7_PAGE_SOUND) set_sound(id, value);
    else if (page == MD7_PAGE_MIDI) set_midi(id, value);
    else if (page == MD7_PAGE_VOLUMES) synthesizer_app_set_output_vol(id, (uint8_t)value);
    else if (page == MD7_PAGE_LOOPER) {
        /* Entering the mode loads its saved state over anything set before. */
        if (synthesizer_app_get_mode() == SYNTH_MODE_LOOPER && !mode_nav_is_active()) {
            looper_host_set(id, value);
        }
    }
    else set_setting(id, value);
    return true;
}

static host_mode_t set_mode(void *ctx, uint8_t mode)
{
    (void)ctx;
    if (mode >= SYNTH_MODE_COUNT || mode_nav_index_of((synth_mode_t)mode) < 0) {
        return HOST_MODE_UNKNOWN;
    }
    /* Fn would not change the mode now either, or the player is choosing. */
    if (host_link_syncing() || mode_nav_is_active() || diag_mode_is_active() ||
        (synthesizer_app_get_mode() == SYNTH_MODE_SETTINGS && settings_is_calibrating())) {
        return HOST_MODE_BUSY;
    }
    s_mode_wanted = (synth_mode_t)mode;
    return HOST_MODE_OK;
}

static const host_params_io_t IO = { .get = get, .set = set, .set_mode = set_mode };

void host_params_init(void)
{
    if (!s_queue) s_queue = xQueueCreate(QUEUE_LEN, sizeof(request_t));
}

void host_params_push(const uint8_t *data, size_t n)
{
    if (!s_queue || !data || n < 1 || n > HOST_RSP_MAX) return;
    request_t r = { .len = (uint8_t)n };
    memcpy(r.data, data, n);
    if (xQueueSend(s_queue, &r, 0) != pdTRUE) {
        ESP_LOGW(TAG, "queue full, request dropped");  /* Board C: NAK busy */
    }
}

static void apply_usb_audio(void)
{
    s_usb_audio_at_us = 0;
    s_synth_state.usb_audio_enabled = s_usb_audio_wanted;
    synthesizer_app_save_hw_deferred();
    synthesizer_app_save_hw_flush();    /* Board C is about to restart */
    sound_comm_set_usb_audio(s_usb_audio_wanted);
    settings_value_changed(false);
}

static void apply_usb_midi(void)
{
    s_usb_midi_at_us = 0;
    midi_mode_host_set(MD7_MIDI_USB, s_usb_midi_wanted);
}

void host_params_poll(void)
{
    if (!s_queue) return;

    request_t r;
    uint8_t out[HOST_RSP_MAX];
    while (xQueueReceive(s_queue, &r, 0) == pdTRUE) {
        uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
        size_t len = host_req_handle(&s_req, &IO, r.data, r.len, now_ms, out);
        if (len) sound_comm_send(CMD_HOST_RSP, out, len);
    }
    /* After the replies: a switch can wait a second for the discs.  The last
     * one asked for wins. */
    if (s_mode_wanted != SYNTH_MODE_COUNT) {
        synth_mode_t mode = s_mode_wanted;
        s_mode_wanted = SYNTH_MODE_COUNT;
        ESP_LOGI(TAG, "host: mode -> %s", synthesizer_app_mode_name(mode));
        synthesizer_app_set_mode(mode);
    }

    int64_t now = esp_timer_get_time();
    /* Bend is only sent from Free Play, so centre it on the way out. */
    if (s_bent && synthesizer_app_get_mode() != SYNTH_MODE_FREE_PLAY) {
        s_bent = false;
        freeplay_host_set(MD7_SOUND_BEND, 0);
        sound_comm_pitch_bend(8192);
    }
    if (s_usb_audio_at_us && now >= s_usb_audio_at_us) apply_usb_audio();
    if (s_usb_midi_at_us && now >= s_usb_midi_at_us) apply_usb_midi();
    if (s_patch_save_us && now >= s_patch_save_us) {
        s_patch_save_us = 0;
        sfx_save_to_nvs();
    }
    if (now >= s_notice_at_us) {
        size_t len = host_req_notice(&s_req, &IO, out);
        if (len) {
            s_notice_at_us = now + NOTICE_US;
            sound_comm_send(CMD_HOST_RSP, out, len);
        }
    }
}
