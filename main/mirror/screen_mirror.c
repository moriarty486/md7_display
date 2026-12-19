/*
 * screen_mirror.c — see screen_mirror.h.
 */
#include "mirror/screen_mirror.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <string.h>

#include "comm/sound_comm.h"
#include "core/synthesizer_app.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "md7_protocol.h"
#include "mirror/screen_draw.h"
#include "mirror/screen_msg.h"
#include "mirror/screen_stream.h"
#include "mirror/screen_text.h"
#include "mirror/screen_walk.h"
#include "modes/host_link.h"
#include "modes/mode_settings.h"
#include "ui/ui_mode_nav.h"

static const char *TAG = "MIRROR";

/* Look for new text this often, and send it at most this often. */
#define STATE_POLL_US     100000
#define STATE_MIN_US      250000
/* List the objects at most this often, and only after LVGL drew something. */
#define DRAW_MIN_US       40000

static atomic_uint s_flags;        /* MD7_SCREEN_*                          */
static atomic_bool s_restart;      /* a (re)subscribe: whole frame, state   */
static atomic_bool s_copying;      /* the flush fills the shadow            */
static uint16_t   *s_shadow;       /* SCREEN_W × SCREEN_H, as LVGL drew it  */
static screen_stream_t s_stream;
static atomic_bool s_redrawn;      /* LVGL drew since the last object list  */
static screen_draw_t *s_draw;      /* in PSRAM, from the first DRAW on      */
static TaskHandle_t s_task;

/* What the stream costs on the device, logged every STATS_US while on. */
#define STATS_US          10000000
static volatile uint32_t s_copy_max_us;   /* longest flush copy */
static struct {
    uint32_t tiles, lossy, states, bytes, encode_max_us, waits;
    uint32_t walks, draws, walk_max_us;
    int64_t since;
} s_stats;

void screen_mirror_subscribe(uint8_t flags)
{
    atomic_store(&s_flags, flags);
    if (!(flags & MD7_SCREEN_TILES) || (flags & MD7_SCREEN_DRAW)) {
        atomic_store(&s_copying, false);
    }
    if (flags) atomic_store(&s_restart, true);
    if (s_task) xTaskNotifyGive(s_task);
}

void screen_mirror_flush(int x1, int y1, int x2, int y2, const uint8_t *px)
{
    atomic_store(&s_redrawn, true);
    if (!atomic_load(&s_copying)) return;
    if (x1 < 0 || y1 < 0 || x2 >= SCREEN_W || y2 >= SCREEN_H || x1 > x2 || y1 > y2) {
        return;
    }
    int64_t t0 = esp_timer_get_time();
    size_t w = (size_t)(x2 - x1 + 1);
    for (int y = y1; y <= y2; y++) {
        memcpy(s_shadow + (size_t)y * SCREEN_W + x1, px + (size_t)(y - y1) * w * 2,
               w * 2);
    }
    /* After the copy: a cell being read now is sent again (screen_stream.h). */
    screen_stream_mark(&s_stream, x1, y1, x2, y2);
    uint32_t us = (uint32_t)(esp_timer_get_time() - t0);
    if (us > s_copy_max_us) s_copy_max_us = us;
}

/* Turns the copy on and has LVGL redraw everything once, which fills the
 * shadow and marks every cell.  False to try again shortly. */
static bool start_tiles(void)
{
    if (!s_shadow) {
        s_shadow = heap_caps_calloc((size_t)SCREEN_W * SCREEN_H, sizeof(uint16_t),
                                    MALLOC_CAP_SPIRAM);
        if (!s_shadow) {
            ESP_LOGE(TAG, "no PSRAM for the shadow frame: tiles stay off");
            atomic_fetch_and(&s_flags, ~(unsigned)MD7_SCREEN_TILES);
            return true;
        }
    }
    atomic_store(&s_copying, true);
    if (!lvgl_port_lock(50)) return false;
    lv_obj_invalidate(lv_screen_active());
    lv_obj_invalidate(lv_layer_top());
    lvgl_port_unlock();
    return true;
}

/* The host gets the whole object list next. */
static bool start_draw(void)
{
    if (!s_draw) {
        s_draw = heap_caps_malloc(sizeof(*s_draw), MALLOC_CAP_SPIRAM);
        if (!s_draw) {
            ESP_LOGE(TAG, "no PSRAM for the object list: drawing stays off");
            atomic_fetch_and(&s_flags, ~(unsigned)MD7_SCREEN_DRAW);
            return false;
        }
        screen_draw_init(s_draw);
    }
    screen_draw_restart(s_draw);
    atomic_store(&s_redrawn, true);
    return true;
}

/* The next message of the object list, listing again when that is due. */
static size_t next_draw(uint8_t *body, int64_t now, int64_t *listed_at)
{
    static uint8_t data[SCREEN_TILE_DATA_MAX];
    if (!screen_draw_pending(s_draw)) {
        if (now - *listed_at < DRAW_MIN_US || !atomic_exchange(&s_redrawn, false)) return 0;
        if (!lvgl_port_lock(10)) {
            atomic_store(&s_redrawn, true);
            return 0;
        }
        int64_t t0 = esp_timer_get_time();
        screen_walk_objects(s_draw);
        uint32_t us = (uint32_t)(esp_timer_get_time() - t0);
        lvgl_port_unlock();
        if (us > s_stats.walk_max_us) s_stats.walk_max_us = us;
        s_stats.walks++;
        *listed_at = now;
    }
    size_t n = screen_draw_next(s_draw, data, sizeof(data));
    if (!n) return 0;
    n = screen_msg_tile(s_stream.frame, 0, 0, SCREEN_W, SCREEN_H, MD7_SCREEN_FMT_DRAW,
                        data, n, body);
    s_stream.frame = (uint16_t)((s_stream.frame + 1) & 0x3FFF);
    s_stats.draws++;
    return n;
}

static uint8_t highlighted_row(synthesizer_page_t page)
{
    switch (page) {
    case PAGE_SETTINGS:
        return (s_settings_cursor >= 0 && s_settings_cursor < MD7_SCREEN_NO_ROW)
                   ? (uint8_t)s_settings_cursor : MD7_SCREEN_NO_ROW;
    case PAGE_MODE_NAV:
        return (uint8_t)mode_nav_index_of(mode_nav_get_selection()) & 0x7F;
    default:
        return MD7_SCREEN_NO_ROW;
    }
}

/* A SCREEN_STATE body for what is on screen now; 0 if LVGL is busy. */
static size_t build_state(uint8_t *body)
{
    static char text[SCREEN_TEXT_MAX];
    screen_text_t t;
    screen_text_init(&t, text, sizeof(text));
    if (!lvgl_port_lock(10)) return 0;
    screen_walk_text(&t);
    lvgl_port_unlock();
    /* The Fn menu is an overlay: the page under it stays the current one. */
    synthesizer_page_t page = mode_nav_is_active() ? PAGE_MODE_NAV
                                                   : synthesizer_app_current_page();
    return screen_msg_state((uint8_t)synthesizer_app_get_mode(), (uint8_t)page,
                            highlighted_row(page), text, t.len, body);
}

static void stats(int64_t now)
{
    if (now - s_stats.since < STATS_US) return;
    if (s_stats.bytes) {
        ESP_LOGI(TAG, "%lu tiles (%lu merged colours), %lu states, %lu B on the UART "
                 "in %lld s; %lu waits for the line; longest copy %lu us, encode %lu us "
                 "(wall time, preemption included)",
                 (unsigned long)s_stats.tiles, (unsigned long)s_stats.lossy,
                 (unsigned long)s_stats.states, (unsigned long)s_stats.bytes,
                 (long long)((now - s_stats.since) / 1000000), (unsigned long)s_stats.waits,
                 (unsigned long)s_copy_max_us, (unsigned long)s_stats.encode_max_us);
        if (s_stats.walks) {
            ESP_LOGI(TAG, "%lu object lists, %lu messages; longest list %lu us",
                     (unsigned long)s_stats.walks, (unsigned long)s_stats.draws,
                     (unsigned long)s_stats.walk_max_us);
        }
    }
    memset(&s_stats, 0, sizeof(s_stats));
    s_stats.since = now;
    s_copy_max_us = 0;
}

static void mirror_task(void *arg)
{
    (void)arg;
    static uint8_t body[MD7_HOST_LONG_BODY_MAX];
    static uint16_t pixels[SCREEN_TILE_PX_MAX];
    size_t body_len = 0, body_off = 0;
    uint8_t counter = 0;
    uint32_t state_crc = 0;
    bool state_sent = false;
    int64_t state_at = 0, state_poll_at = 0, listed_at = 0;
    screen_pace_t pace;
    screen_pace_init(&pace, SCREEN_RATE, SCREEN_BURST, esp_timer_get_time());
    screen_stream_reset(&s_stream);

    for (;;) {
        unsigned flags = atomic_load(&s_flags);
        if (!flags) {
            atomic_store(&s_copying, false);
            body_len = 0;                 /* Board C drops the half-sent one */
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        if (atomic_exchange(&s_restart, false)) {
            state_sent = false;
            if (flags & MD7_SCREEN_DRAW) {
                if (!start_draw()) continue;
            } else if ((flags & MD7_SCREEN_TILES) && !start_tiles()) {
                /* LVGL busy building a page: try again shortly. */
                atomic_store(&s_restart, true);
                vTaskDelay(pdMS_TO_TICKS(10));
                continue;
            }
            ESP_LOGI(TAG, "host subscribed: state %d, tiles %d, objects %d",
                     !!(flags & MD7_SCREEN_STATE), !!(flags & MD7_SCREEN_TILES),
                     !!(flags & MD7_SCREEN_DRAW));
            continue;
        }
        /* Board C away, or the editor syncing the card: nothing goes. The
         * shadow keeps up and the dirty cells wait. */
        if (!sound_comm_is_alive() || host_link_syncing()) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }

        int64_t now = esp_timer_get_time();
        stats(now);
        if (!body_len) {
            if ((flags & MD7_SCREEN_STATE) && now >= state_poll_at) {
                state_poll_at = now + STATE_POLL_US;
                if (!state_sent || now - state_at >= STATE_MIN_US) {
                    size_t n = build_state(body);
                    uint32_t crc = n ? screen_crc32(body, n) : 0;
                    if (n && (!state_sent || crc != state_crc)) {
                        s_stats.states++;
                        body_len = n;
                        state_crc = crc;
                        state_sent = true;
                        state_at = now;
                    }
                }
            }
            if (!body_len && (flags & MD7_SCREEN_DRAW) && s_draw) {
                body_len = next_draw(body, now, &listed_at);
            } else if (!body_len && (flags & MD7_SCREEN_TILES) && atomic_load(&s_copying)) {
                screen_rect_t r;
                bool lossy;
                int64_t t0 = esp_timer_get_time();
                body_len = screen_stream_next(&s_stream, s_shadow, pixels, body, &r,
                                              &lossy);
                if (body_len) {
                    uint32_t us = (uint32_t)(esp_timer_get_time() - t0);
                    if (us > s_stats.encode_max_us) s_stats.encode_max_us = us;
                    s_stats.tiles++;
                    s_stats.lossy += lossy;
                }
            }
            body_off = 0;
            if (!body_len) {
                ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(10));
                continue;
            }
        }

        /* One piece, if the cap allows and nothing else wants the line. */
        uint8_t part[1 + MD7_HOST_PART_MAX];
        size_t off = body_off;
        uint8_t ctr = counter;
        size_t n = screen_msg_part(body, body_len, &off, &ctr, part);
        size_t wire = n + 4;                              /* sync, len, cmd, cs */
        uint32_t wait = screen_pace_wait_us(&pace, wire, now);
        if (wait || !sound_comm_line_idle(SCREEN_QUIET_US)) {
            if (!wait) s_stats.waits++;
            uint32_t ms = wait / 1000;
            vTaskDelay(pdMS_TO_TICKS(ms ? ms : 1));
            continue;
        }
        screen_pace_take(&pace, wire, now);
        if (sound_comm_send_mirror(part, n) != ESP_OK) continue;
        s_stats.bytes += wire;
        body_off = off;
        counter = ctr;
        if (body_off >= body_len) body_len = 0;
    }
}

void screen_mirror_init(void)
{
    if (s_task) return;
    if (xTaskCreatePinnedToCore(mirror_task, "mirror", 6144, NULL, 1, &s_task, 0) != pdPASS) {
        ESP_LOGE(TAG, "no memory for the mirror task");
        s_task = NULL;
    }
}
