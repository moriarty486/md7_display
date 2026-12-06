/*
 * mode_fw_page.c — Board firmware versions (Settings → Firmware)
 *
 * Deliberately tiny: a read-only page with three lines.  Board A's build is a
 * compile-time constant, Board B and Board C answer CMD_FW_VERSION on their
 * existing links, and a board that never answers stays "---" so a stale build
 * cannot be mistaken for a live one.
 */
#include "mode_fw_page.h"
#include "core/fw_version.h"
#include "core/synthesizer_app.h"
#include "comm/motor_comm.h"
#include "comm/sound_comm.h"
#include "esp_timer.h"
#include "esp_lvgl_port.h"
#include "esp_log.h"
#include <stdio.h>
#include <string.h>

static const char *TAG = "FWVER";

#define C_TITLE  0x00FFCC
#define C_TEXT   0xF2F5F7
#define C_IDLE   0x7D8996
#define C_GREEN  0x39D98A
#define C_AMBER  0xFFCC44

#define FW_LINE_Y0   38
#define FW_LINE_DY   24
#define FW_RETRY_MS  800
#define FW_MAX_TRIES 6

static bool      s_active = false;
static lv_obj_t *s_line[3] = { NULL, NULL, NULL };
static lv_obj_t *s_note = NULL;

/* [0] Board A (local), [1] Board B, [2] Board C. */
static uint8_t  s_ver[3][3];
static bool     s_ok[3];
static uint32_t s_last_req_ms = 0;
static uint8_t  s_tries = 0;
static bool     s_dirty = true;

static uint32_t fw_now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static lv_obj_t *fw_label(lv_obj_t *parent, const char *text, uint32_t colour,
                         const lv_font_t *font, int x, int y)
{
    lv_obj_t *lbl = lv_label_create(parent);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_color(lbl, lv_color_hex(colour), 0);
    lv_obj_set_style_text_font(lbl, font, 0);
    lv_obj_set_pos(lbl, x, y);
    return lbl;
}

void fw_page_create(lv_obj_t *parent)
{
    lv_obj_set_style_pad_all(parent, 0, 0);
    lv_obj_set_scrollbar_mode(parent, LV_SCROLLBAR_MODE_OFF);

    fw_label(parent, "Firmware", C_TITLE, &lv_font_montserrat_14, 1, -3);
    fw_label(parent, "Board build identifiers", C_IDLE,
             &lv_font_montserrat_12, 1, 16);

    for (int i = 0; i < 3; i++) {
        s_line[i] = fw_label(parent, "", C_IDLE, &lv_font_montserrat_16,
                             6, FW_LINE_Y0 + i * FW_LINE_DY);
    }
    s_note = fw_label(parent, "AUX2 = back", C_IDLE,
                      &lv_font_montserrat_14, 1, 122);
}

void fw_page_open(void)
{
    if (s_active) return;
    s_active = true;

    s_ver[0][0] = FW_VERSION_MAJOR;
    s_ver[0][1] = FW_VERSION_MINOR;
    s_ver[0][2] = FW_VERSION_PATCH;
    s_ok[0] = true;
    s_ok[1] = s_ok[2] = false;
    s_tries = 1;
    s_last_req_ms = fw_now_ms();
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
    if (!s_active) return;
    uint32_t now = fw_now_ms();

    uint8_t ver[3];
    if (!s_ok[1] && motor_comm_get_fw_version(ver)) {
        memcpy(s_ver[1], ver, 3);
        s_ok[1] = true;
        s_dirty = true;
    }
    if (!s_ok[2] && sound_comm_get_fw_version(ver)) {
        memcpy(s_ver[2], ver, 3);
        s_ok[2] = true;
        s_dirty = true;
    }
    if (!(s_ok[1] && s_ok[2]) && s_tries < FW_MAX_TRIES &&
        (now - s_last_req_ms) >= FW_RETRY_MS) {
        s_tries++;
        s_last_req_ms = now;
        if (!s_ok[1]) motor_comm_fw_version_req();
        if (!s_ok[2]) sound_comm_fw_version_req();
    }

    if (!s_dirty) return;
    if (!lvgl_port_lock(0)) return;
    s_dirty = false;

    static const char *names[3] = { "Board A", "Board B", "Board C" };
    char buf[48];
    for (int i = 0; i < 3; i++) {
        if (s_ok[i]) {
            snprintf(buf, sizeof(buf), "%s Firmware ver: %u.%u.%u", names[i],
                     s_ver[i][0], s_ver[i][1], s_ver[i][2]);
        } else {
            snprintf(buf, sizeof(buf), "%s Firmware ver: ---", names[i]);
        }
        lv_label_set_text(s_line[i], buf);
        lv_obj_set_style_text_color(s_line[i],
            lv_color_hex(s_ok[i] ? C_TEXT : C_AMBER), 0);
    }

    bool all = s_ok[0] && s_ok[1] && s_ok[2];
    lv_label_set_text(s_note, all ? "All boards reporting • AUX2 = back"
                                  : "Waiting for Board B/C • AUX2 = back");
    lv_obj_set_style_text_color(s_note,
        lv_color_hex(all ? C_GREEN : C_AMBER), 0);

    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}
