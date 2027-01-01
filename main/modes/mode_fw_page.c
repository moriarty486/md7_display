/*
 * mode_fw_page.c — Board firmware versions (Settings → Firmware)
 *
 * Big three-tile status page: one large colored card per board (A, B, C),
 * with the board name and firmware version in large text. Board A's version
 * is a compile-time constant; Board B and Board C answer CMD_FW_VERSION on
 * their existing links. While the page is open, B and C are polled every 1 s
 * so a board reflashed behind it updates live; polling stops on exit. A board
 * that stops answering shows "---" so a stale build cannot be mistaken for a
 * live one. While the page is open all three boards' USB ports are put back on
 * their serial consoles so the web updater finds them: Board A stops USB MIDI
 * on Power In (power_in_midi_hold) and Board C parks its USB-audio / USB-MIDI
 * roles (CMD_USB_UPDATE_MODE). AUX2 (its two flank WS2812s) softly alternate white as the back
 * cue while this page is open.
 */
#include "mode_fw_page.h"
#include "core/fw_version.h"
#include "core/synthesizer_app.h"
#include "comm/motor_comm.h"
#include "comm/sound_comm.h"
#include "hw/power_in_midi.h"
#include "esp_timer.h"
#include "esp_lvgl_port.h"
#include "esp_log.h"
#include <stdio.h>
#include <string.h>

static const char *TAG = "FWVER";

#define C_IDLE    0x7D8996
#define C_TEXT    0xF2F5F7

/* Board themes: A dark green (website palette), B yellow, C blue. */
#define C_A_BG    0x0C2823
#define C_A_EDGE  0x00E0BD
#define C_B_BG    0x2B240B
#define C_B_EDGE  0xFFCC44
#define C_C_BG    0x0E2136
#define C_C_EDGE  0x4DA6FF

#define FW_CARD_W     136
#define FW_CARD_H     132
#define FW_CARD_GAP   6
#define FW_CARD_Y     5

#define FW_POLL_MS    1000

static bool      s_active = false;
static lv_obj_t *s_card[3] = { NULL, NULL, NULL };
static lv_obj_t *s_name[3] = { NULL, NULL, NULL };
static lv_obj_t *s_ver[3]  = { NULL, NULL, NULL };

/* [0] Board A (local), [1] Board B, [2] Board C. */
static uint8_t  s_ver_num[3][3];
static bool     s_ok[3];
static bool     s_waiting[3];         /* request sent, reply pending */
static uint32_t s_last_poll_ms = 0;
static bool     s_dirty = true;
/* After closing, repeat the Board C "leave update mode" frame for a few
 * seconds: Board C reboots when it entered update mode, and a close before
 * that boot finished would otherwise drop the one frame. */
#define FW_RELEASE_OFF_RETRY_MS  500
#define FW_RELEASE_OFF_WINDOW_US 5000000
static int64_t  s_release_off_until_us = 0;
static int64_t  s_release_off_last_us  = 0;

static uint32_t fw_now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static lv_obj_t *fw_label(lv_obj_t *parent, const char *text, uint32_t colour,
                          const lv_font_t *font)
{
    lv_obj_t *lbl = lv_label_create(parent);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_color(lbl, lv_color_hex(colour), 0);
    lv_obj_set_style_text_font(lbl, font, 0);
    lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
    return lbl;
}

static void fw_apply_tile(int i)
{
    static const char *const names[3] = { "BOARD A", "BOARD B", "BOARD C" };
    static const uint32_t bg[3]   = { C_A_BG, C_B_BG, C_C_BG };
    static const uint32_t edge[3] = { C_A_EDGE, C_B_EDGE, C_C_EDGE };
    bool ok = s_ok[i];
    char ver[16];

    if (ok) {
        snprintf(ver, sizeof(ver), "%u.%u.%u",
                 s_ver_num[i][0], s_ver_num[i][1], s_ver_num[i][2]);
    } else {
        snprintf(ver, sizeof(ver), "---");
    }

    lv_obj_set_style_bg_color(s_card[i], lv_color_hex(bg[i]), 0);
    lv_obj_set_style_border_color(s_card[i], lv_color_hex(edge[i]), 0);

    lv_label_set_text(s_name[i], names[i]);
    lv_obj_set_style_text_color(s_name[i], lv_color_hex(edge[i]), 0);

    lv_label_set_text(s_ver[i], ver);
    lv_obj_set_style_text_color(s_ver[i],
        lv_color_hex(ok ? C_TEXT : C_IDLE), 0);
}

void fw_page_create(lv_obj_t *parent)
{
    lv_obj_set_style_bg_color(parent, lv_color_hex(0x0A0A0E), 0);
    lv_obj_set_style_pad_all(parent, 0, 0);
    lv_obj_set_scrollbar_mode(parent, LV_SCROLLBAR_MODE_OFF);

    for (int i = 0; i < 3; i++) {
        int x = 4 + i * (FW_CARD_W + FW_CARD_GAP);

        s_card[i] = lv_obj_create(parent);
        lv_obj_set_size(s_card[i], FW_CARD_W, FW_CARD_H);
        lv_obj_set_pos(s_card[i], x, FW_CARD_Y);
        lv_obj_set_style_radius(s_card[i], 12, 0);
        lv_obj_set_style_border_width(s_card[i], 2, 0);
        lv_obj_set_style_bg_opa(s_card[i], LV_OPA_COVER, 0);
        lv_obj_set_style_pad_all(s_card[i], 0, 0);
        lv_obj_set_style_shadow_width(s_card[i], 0, 0);
        lv_obj_clear_flag(s_card[i], LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scrollbar_mode(s_card[i], LV_SCROLLBAR_MODE_OFF);

        s_name[i] = fw_label(s_card[i], "BOARD ?", C_IDLE,
                             &lv_font_montserrat_20);
        lv_obj_align(s_name[i], LV_ALIGN_TOP_MID, 0, 36);

        s_ver[i] = fw_label(s_card[i], "---", C_IDLE,
                            &lv_font_montserrat_22);
        lv_obj_align(s_ver[i], LV_ALIGN_TOP_MID, 0, 68);

        fw_apply_tile(i);
    }
}

void fw_page_open(void)
{
    if (s_active) return;
    s_active = true;
    power_in_midi_hold(true);
    /* Board C's Data port too: park its USB roles so its serial console is
     * the port the updater sees. */
    sound_comm_usb_update_mode(true);
    s_release_off_until_us = 0;

    s_ver_num[0][0] = FW_VERSION_MAJOR;
    s_ver_num[0][1] = FW_VERSION_MINOR;
    s_ver_num[0][2] = FW_VERSION_PATCH;
    s_ok[0] = true;
    s_ok[1] = s_ok[2] = false;
    s_waiting[0] = false;
    s_waiting[1] = s_waiting[2] = true;
    s_last_poll_ms = fw_now_ms();
    s_dirty = true;

    motor_comm_fw_version_req();
    sound_comm_fw_version_req();

    synthesizer_app_show_page(PAGE_FIRMWARE);
    ESP_LOGI(TAG, "Firmware page open (A %s)", FW_VERSION_STRING);
}

void fw_page_close(void)
{
    if (!s_active) return;
    s_active = false;
    power_in_midi_hold(false);
    /* Give Board C its USB role back; retried in fw_page_tick(). */
    sound_comm_usb_update_mode(false);
    s_release_off_last_us  = esp_timer_get_time();
    s_release_off_until_us = s_release_off_last_us + FW_RELEASE_OFF_WINDOW_US;
    s_waiting[1] = s_waiting[2] = false;
    synthesizer_app_show_page(PAGE_SETTINGS);
    ESP_LOGI(TAG, "Firmware page closed");
}

bool fw_page_is_active(void)
{
    return s_active;
}

void fw_page_update_buttons(bool fn, bool aux1, bool aux2, bool aux3)
{
    (void)aux1;
    (void)aux3;
    if (!s_active) return;

    /* Edge-detected so holding the button does not re-close every tick. */
    static bool s_prev = false;
    bool back = aux2 || fn;
    if (back && !s_prev) fw_page_close();
    s_prev = back;
}

void fw_page_tick(void)
{
    if (!s_active) {
        if (s_release_off_until_us != 0) {
            int64_t now_us = esp_timer_get_time();
            if (now_us >= s_release_off_until_us) {
                s_release_off_until_us = 0;
            } else if (now_us - s_release_off_last_us >=
                       FW_RELEASE_OFF_RETRY_MS * 1000) {
                s_release_off_last_us = now_us;
                sound_comm_usb_update_mode(false);
            }
        }
        return;
    }
    uint32_t now = fw_now_ms();

    uint8_t ver[3];
    if (motor_comm_get_fw_version(ver)) {
        s_waiting[1] = false;
        if (!s_ok[1] || memcmp(s_ver_num[1], ver, 3) != 0) {
            memcpy(s_ver_num[1], ver, 3);
            s_ok[1] = true;
            s_dirty = true;
        }
    }
    if (sound_comm_get_fw_version(ver)) {
        s_waiting[2] = false;
        if (!s_ok[2] || memcmp(s_ver_num[2], ver, 3) != 0) {
            memcpy(s_ver_num[2], ver, 3);
            s_ok[2] = true;
            s_dirty = true;
        }
    }

    if ((now - s_last_poll_ms) >= FW_POLL_MS) {
        s_last_poll_ms = now;
        for (int i = 1; i < 3; i++) {
            if (s_waiting[i] && s_ok[i]) {
                s_ok[i] = false;         /* previous poll went unanswered */
                s_dirty = true;
            }
        }
        s_waiting[1] = s_waiting[2] = true;
        motor_comm_fw_version_req();
        sound_comm_fw_version_req();
        /* Idempotent on Board C; catches it if it was still booting when
         * the page opened and missed the first request. */
        sound_comm_usb_update_mode(true);
    }

    if (!s_dirty) return;
    if (!lvgl_port_lock(0)) return;
    s_dirty = false;

    for (int i = 0; i < 3; i++) {
        fw_apply_tile(i);
    }

    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}
