/*
 * host_link.c — see host_link.h.
 *
 * The receive task only records what arrived; the UI poll task does the
 * drawing and reloading.  The overlay goes when a key cancels, when Board C
 * ends the sync, or when Board C stops answering, so it can't get stuck.
 */
#include "modes/host_link.h"

#include <stdatomic.h>
#include <string.h>

#include "comm/sound_comm.h"
#include "core/fw_version.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "lvgl.h"
#include "md7_protocol.h"
#include "mirror/screen_mirror.h"
#include "modes/host_params.h"
#include "modes/host_req.h"
#include "modes/mode_beat_sampler.h"
#include "modes/mode_dj_mixer.h"
#include "modes/mode_drum_looper.h"
#include "modes/mode_freeplay.h"
#include "modes/mode_sequencer.h"

static const char *TAG = "HOST_LINK";

static atomic_bool s_syncing;     /* Board C's session, less a cancel       */
static atomic_bool s_reload;      /* a sync ended or was cancelled          */
static atomic_bool s_swallow;     /* the cancelling key is still held       */
static uint16_t    s_keys_eaten;  /* note 60 + bit; keyboard task only      */
static lv_obj_t   *s_overlay;     /* poll task only                         */

void host_link_request(const uint8_t *data, size_t n)
{
    static const uint8_t version[3] = {
        FW_VERSION_MAJOR, FW_VERSION_MINOR, FW_VERSION_PATCH
    };
    /* HELLO is Board C asking; it has no state to wait for. */
    uint8_t out[8];
    size_t len = host_req_hello(data, n, version, out);
    if (!len) {
        /* The mirror only flips flags: answered here too, then the reply
         * goes ahead of any notice. */
        int flags = host_req_screen(data, n, out, &len);
        if (flags == HOST_SCREEN_NOT_OURS) {
            host_params_push(data, n);
            return;
        }
        if (len) sound_comm_send(CMD_HOST_RSP, out, len);
        if (flags >= 0) screen_mirror_subscribe((uint8_t)flags);
        return;
    }
    uint8_t caps[5];
    sound_comm_send(CMD_HOST_RSP, caps, host_req_caps(out[0], caps));
    sound_comm_send(CMD_HOST_RSP, out, len);
}

void host_link_notice(uint8_t cmd, const uint8_t *payload, size_t n)
{
    if (cmd < 0x70 || cmd > 0x7F || n > MD7_HOST_BODY_MAX - 2) return;
    uint8_t data[1 + MD7_HOST_BODY_MAX] = { MIDI_IN_SRC_USB, 0 /* seq */, cmd };
    for (size_t i = 0; i < n; i++) data[3 + i] = payload[i] & 0x7F;
    sound_comm_send(CMD_HOST_RSP, data, 3 + n);
}

void host_link_sync_rx(uint8_t state)
{
    if (state == MD7_SYNC_ACTIVE) {
        atomic_store(&s_syncing, true);
    } else if (state == MD7_SYNC_ENDED) {
        /* Reload even after a cancel: Board C may have changed files. */
        atomic_store(&s_syncing, false);
        atomic_store(&s_reload, true);
    }
}

bool host_link_syncing(void)
{
    return atomic_load(&s_syncing);
}

static void cancel(void)
{
    if (!atomic_exchange(&s_syncing, false)) return;
    ESP_LOGI(TAG, "sync cancelled by a key");
    const uint8_t state = MD7_SYNC_CANCELLED;
    sound_comm_send(CMD_HOST_SYNC, &state, 1);
    /* No reload yet: Board C ends the session, re-reads load_info.json and
     * then sends MD7_SYNC_ENDED, which reloads. Reloading here as well ran
     * it twice, the first time before Board C was ready. */
}

bool host_link_swallow(bool any_pressed)
{
    if (atomic_load(&s_syncing)) {
        if (any_pressed) {
            atomic_store(&s_swallow, true);
            cancel();
        }
        return true;
    }
    if (!any_pressed) atomic_store(&s_swallow, false);
    return atomic_load(&s_swallow);
}

bool host_link_swallow_key(uint8_t note, bool on)
{
    if (note < 60 || note > 72) return false;
    uint16_t bit = (uint16_t)(1u << (note - 60));
    if (on) {
        if (!atomic_load(&s_syncing)) return false;
        s_keys_eaten |= bit;
        cancel();
        return true;
    }
    if (!(s_keys_eaten & bit)) return false;
    s_keys_eaten &= (uint16_t)~bit;
    return true;
}

/* Under the white edge frame, over everything else. */
static void overlay_show(bool show)
{
    if (show == (s_overlay != NULL) || !lvgl_port_lock(0)) return;
    if (show) {
        s_overlay = lv_obj_create(lv_layer_top());
        lv_obj_remove_style_all(s_overlay);
        lv_obj_set_size(s_overlay, LV_PCT(100), LV_PCT(100));
        lv_obj_set_style_bg_color(s_overlay, lv_color_hex(0x0a0a0e), 0);
        lv_obj_set_style_bg_opa(s_overlay, LV_OPA_COVER, 0);
        lv_obj_move_background(s_overlay);

        lv_obj_t *title = lv_label_create(s_overlay);
        lv_label_set_text(title, "Syncing...");
        lv_obj_set_style_text_color(title, lv_color_hex(0x00FFCC), 0);
        lv_obj_align(title, LV_ALIGN_CENTER, 0, -12);

        lv_obj_t *hint = lv_label_create(s_overlay);
        lv_label_set_text(hint, "Press any key to cancel");
        lv_obj_set_style_text_color(hint, lv_color_hex(0x999999), 0);
        lv_obj_align(hint, LV_ALIGN_CENTER, 0, 14);
    } else {
        lv_obj_delete(s_overlay);
        s_overlay = NULL;
    }
    lvgl_port_unlock();
}

/** The card's contents are (or may be) different: every mode forgets its
 *  SD-backed banks and asks for what it needs again, as at boot.  Used
 *  after a sync and when Board C reports the card inserted or taken out. */
static void reload_card_consumers(void)
{
    seq_card_changed();
    looper_card_changed();
    beat_sampler_card_changed();
    freeplay_card_changed();
    dj_mode_card_changed();
}

bool host_link_poll(void)
{
    if (atomic_load(&s_syncing) && !sound_comm_is_alive()) {
        ESP_LOGW(TAG, "Board C lost during a sync");
        atomic_store(&s_syncing, false);
        atomic_store(&s_reload, true);
    }
    bool syncing = atomic_load(&s_syncing);
    overlay_show(syncing);

    /* SD socket switch (Board C IO8): inserted or pulled out.  Board C has
     * already mounted/unmounted; reload what every SD browser and sample
     * bank shows.  A sync owns the card, so leave its own end-of-sync
     * reload to deal with any notice that arrives mid-session. */
    static uint32_t s_sd_status_gen;
    uint32_t sd_gen = sound_comm_sd_status_generation();
    if (sd_gen != s_sd_status_gen) {
        s_sd_status_gen = sd_gen;
        if (!syncing) {
            ESP_LOGI(TAG, "SD card %s — reloading card state",
                     sound_comm_sd_card_present() ? "inserted" : "removed");
            reload_card_consumers();
        }
    }

    if (syncing || !atomic_exchange(&s_reload, false)) return syncing;

    ESP_LOGI(TAG, "reloading after a sync");
    reload_card_consumers();
    return false;
}
