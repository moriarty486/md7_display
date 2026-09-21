/*
 * mode_music_player.c — Music Player mode (Board A)
 *
 * A single-deck WAV player built for quickly auditioning files from
 * Board C's SD card: no platters, no scrubbing, no Board B involvement.
 * Playback always runs at native speed (rate = 1000 on Board C's DJ deck 0
 * path), and the disc position servo is never used.
 *
 *   AUX1  play / pause          AUX2  stop          AUX3  next track
 *   C key play/pause            C# stop             D next   D# previous
 *
 * EOF advances to the next track automatically and wraps at the end of
 * the list, so a folder of WAVs can be auditioned back to back.
 */
#include "modes/mode_music_player.h"
#include "comm/sound_comm.h"
#include "core/cmd_protocol.h"
#include "esp_lvgl_port.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lvgl.h"
#include <string.h>

static const char *TAG = "MUSIC_PLAYER";

#define MP_DECK                    0        /* always Board C's deck A path */
#define MP_STATUS_INTERVAL_US      100000   /* progress poll period */
#define MP_START_STATUS_GRACE_US   500000   /* ignore stale status after start */

/* ── UI palette (matches the DJ / looper pages) ── */
#define MP_PANEL   0x11161C
#define MP_BORDER  0x2B333D
#define MP_ACCENT  0x00FFCC
#define MP_MUTED   0x7D8996
#define MP_TEXT    0xF2F5F7
#define MP_WARN    0xFFCC44

/* ── State ─────────────────────────────────────── */
static sd_file_info_t s_files[SD_RESP_QUEUE_MAX];
static uint8_t s_file_count;
static bool s_list_ready;
static uint8_t s_cursor;
static char s_loaded_name[SD_FILENAME_MAX];
static bool s_loaded;
static bool s_loading;
static bool s_playing;
static bool s_autoplay;             /* start transport when a load completes */
static bool s_active;
static bool s_ui_dirty;
static int64_t s_last_status_request_us;
static int64_t s_play_started_us;
static uint32_t s_play_status_generation;
static uint32_t s_current_frame;
static uint32_t s_total_frames;
static uint32_t s_progress_generation;

/* ── UI objects ────────────────────────────────── */
static lv_obj_t *s_name_label;
static lv_obj_t *s_state_label;
static lv_obj_t *s_info_label;
static lv_obj_t *s_progress_bar;
static lv_obj_t *s_next_label;

static lv_obj_t *make_rect(lv_obj_t *parent, lv_coord_t x, lv_coord_t y,
                           lv_coord_t width, lv_coord_t height,
                           uint32_t background, uint32_t border)
{
    lv_obj_t *object = lv_obj_create(parent);
    lv_obj_set_size(object, width, height);
    lv_obj_set_pos(object, x, y);
    lv_obj_set_style_bg_color(object, lv_color_hex((int)background), 0);
    lv_obj_set_style_bg_opa(object, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(object, 1, 0);
    lv_obj_set_style_border_color(object, lv_color_hex((int)border), 0);
    lv_obj_set_style_radius(object, 4, 0);
    lv_obj_set_style_pad_all(object, 0, 0);
    lv_obj_clear_flag(object, LV_OBJ_FLAG_SCROLLABLE);
    return object;
}

static lv_obj_t *make_label(lv_obj_t *parent, const char *text,
                            lv_coord_t x, lv_coord_t y, lv_coord_t width,
                            uint32_t color, lv_text_align_t alignment)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_pos(label, x, y);
    lv_obj_set_width(label, width);
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(label, alignment, 0);
    lv_obj_set_style_text_color(label, lv_color_hex((int)color), 0);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_14, 0);
    return label;
}

void music_player_page_create(struct _lv_obj_t *parent)
{
    lv_obj_set_style_pad_all(parent, 0, 0);
    lv_obj_set_scrollbar_mode(parent, LV_SCROLLBAR_MODE_OFF);

    make_label(parent, "MUSIC PLAYER", 5, -2, 150, MP_ACCENT, LV_TEXT_ALIGN_LEFT);
    make_label(parent, "AUX1 PLAY/PAUSE   AUX2 STOP   AUX3 NEXT",
               90, -2, 333, MP_MUTED, LV_TEXT_ALIGN_RIGHT);

    lv_obj_t *panel = make_rect(parent, 5, 16, 418, 104, MP_PANEL, MP_BORDER);

    s_name_label = make_label(panel, "SCANNING SD...", 8, 4, 288, MP_TEXT,
                              LV_TEXT_ALIGN_LEFT);
    lv_label_set_long_mode(s_name_label, LV_LABEL_LONG_SCROLL_CIRCULAR);

    s_state_label = make_label(panel, "IDLE", 300, 4, 110, MP_MUTED,
                               LV_TEXT_ALIGN_RIGHT);

    s_info_label = make_label(panel, "TRACK 0/0 - 0%", 8, 26, 402, MP_MUTED,
                              LV_TEXT_ALIGN_LEFT);

    s_progress_bar = lv_bar_create(panel);
    lv_obj_set_size(s_progress_bar, 402, 12);
    lv_obj_set_pos(s_progress_bar, 8, 46);
    lv_bar_set_range(s_progress_bar, 0, 1000);
    lv_bar_set_value(s_progress_bar, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_progress_bar, lv_color_hex(0x0D1116), 0);
    lv_obj_set_style_bg_opa(s_progress_bar, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_progress_bar, 6, 0);
    lv_obj_set_style_border_width(s_progress_bar, 1, 0);
    lv_obj_set_style_border_color(s_progress_bar, lv_color_hex(MP_BORDER), 0);
    lv_obj_set_style_bg_color(s_progress_bar, lv_color_hex(MP_ACCENT),
                              LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_progress_bar, 6, LV_PART_INDICATOR);

    s_next_label = make_label(panel, "", 8, 64, 402, MP_MUTED,
                              LV_TEXT_ALIGN_LEFT);

    ESP_LOGI(TAG, "page created");
}

/* ── UI refresh (call with no LVGL lock held) ── */
static void refresh_ui(void)
{
    if (!s_name_label || !lvgl_port_lock(0)) return;

    const char *name = "SCANNING SD...";
    if (s_file_count > 0) {
        /* While idle show the selection; while loaded show the deck's file */
        name = (s_loaded && !s_loading) ? s_loaded_name : s_files[s_cursor].name;
    } else if (s_list_ready) {
        name = "NO WAV FILES";
    }
    lv_label_set_text(s_name_label, name);

    const char *state = "IDLE";
    uint32_t state_color = MP_MUTED;
    if (!s_list_ready)      { state = "SCANNING"; state_color = MP_MUTED; }
    if (s_loading)          { state = "LOADING";  state_color = MP_WARN;  }
    else if (s_playing)     { state = "PLAYING";  state_color = MP_ACCENT; }
    else if (s_loaded)      { state = "PAUSED";   state_color = 0x7DD3FF; }
    else if (s_list_ready)  { state = "READY";    state_color = MP_MUTED; }
    lv_label_set_text(s_state_label, state);
    lv_obj_set_style_text_color(s_state_label, lv_color_hex((int)state_color), 0);

    uint32_t pct = 0;
    if (s_total_frames > 0) {
        pct = (uint32_t)((uint64_t)s_current_frame * 100 / s_total_frames);
        if (pct > 100) pct = 100;
    }
    lv_label_set_text_fmt(s_info_label, "TRACK %u/%u - %u%%",
                          s_file_count ? (unsigned)s_cursor + 1 : 0,
                          (unsigned)s_file_count, (unsigned)pct);
    lv_bar_set_value(s_progress_bar, (int32_t)(pct * 10), LV_ANIM_OFF);

    if (s_file_count > 1) {
        uint8_t nxt = (uint8_t)((s_cursor + 1) % s_file_count);
        lv_label_set_text_fmt(s_next_label, "NEXT  %s", s_files[nxt].name);
    } else if (s_file_count == 1) {
        lv_label_set_text(s_next_label, "REPEAT  (only track)");
    } else {
        lv_label_set_text(s_next_label, "");
    }

    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
    s_ui_dirty = false;
}

/* ── Transport ─────────────────────────────────── */

static void load_track(bool autoplay)
{
    if (s_file_count == 0) {
        sound_comm_sd_request_list();
        return;
    }
    if (s_playing) {
        sound_comm_dj_transport(MP_DECK, false);
        s_playing = false;
    }
    s_loaded = false;
    s_loaded_name[0] = '\0';
    s_loading = true;
    s_autoplay = autoplay;
    s_current_frame = 0;
    s_total_frames = 0;
    ESP_LOGI(TAG, "Load [%u/%u] %s (autoplay=%d)",
             (unsigned)s_cursor + 1, (unsigned)s_file_count,
             s_files[s_cursor].name, (int)autoplay);
    sound_comm_dj_load(MP_DECK, s_files[s_cursor].name);
    s_ui_dirty = true;
}

/* Start (or resume) playback of the loaded file at native speed. */
static void start_playback(void)
{
    if (!s_loaded) {
        if (!s_loading && s_file_count > 0) load_track(true);
        return;
    }
    sound_comm_dj_transport(MP_DECK, true);
    sound_comm_dj_rate(MP_DECK, 1000);   /* exactly 1.0x — no platter follow */
    s_playing = true;
    s_autoplay = false;
    s_play_started_us = esp_timer_get_time();
    sound_comm_get_dj_status(NULL, &s_play_status_generation);
    ESP_LOGI(TAG, "Play %s", s_loaded_name);
    s_ui_dirty = true;
}

/* Stop audible output but keep the file position (pause). */
static void pause_playback(void)
{
    if (!s_playing) return;
    sound_comm_dj_transport(MP_DECK, false);
    s_playing = false;
    s_autoplay = false;
    ESP_LOGI(TAG, "Pause @ frame %u/%u",
             (unsigned)s_current_frame, (unsigned)s_total_frames);
    s_ui_dirty = true;
}

static void step_track(int dir)
{
    if (s_file_count == 0) {
        sound_comm_sd_request_list();
        return;
    }
    int c = (int)s_cursor + dir;
    if (c < 0) c = (int)s_file_count - 1;
    if (c >= (int)s_file_count) c = 0;
    s_cursor = (uint8_t)c;
    /* Keep playing through a track change (also while a load is pending) */
    load_track(s_playing || s_autoplay);
    s_ui_dirty = true;
}

/* ── Mode lifecycle ────────────────────────────── */

void music_player_mode_enter(void)
{
    sound_comm_sd_discard_responses();
    s_active = true;
    s_file_count = 0;
    s_list_ready = false;
    s_cursor = 0;
    s_loaded = false;
    s_loaded_name[0] = '\0';
    s_loading = false;
    s_playing = false;
    s_autoplay = false;
    s_current_frame = 0;
    s_total_frames = 0;
    s_last_status_request_us = 0;
    s_play_status_generation = 0;
    s_progress_generation = 0;

    /* Single deck at full scale: crossfader hard to deck A, master 100%.
     * The DJ mixer re-sends its own values when it is entered again. */
    sound_comm_dj_mix(DJ_MIX_CROSSFADER, 0);
    sound_comm_dj_mix(DJ_MIX_MASTER, 100);

    sound_comm_sd_request_list();
    s_ui_dirty = true;
    refresh_ui();
    ESP_LOGI(TAG, "Mode enter - requesting SD list");
}

void music_player_mode_exit(void)
{
    if (s_playing) sound_comm_dj_transport(MP_DECK, false);
    s_playing = false;
    s_autoplay = false;
    s_loading = false;
    s_active = false;
    ESP_LOGI(TAG, "Mode exit");
}

/* ── Input handlers ────────────────────────────── */

void music_player_handle_aux1(void)
{
    if (!s_active) return;
    if (s_playing) pause_playback();
    else start_playback();
}

void music_player_handle_aux2(void)
{
    if (!s_active) return;
    pause_playback();
}

void music_player_handle_aux3(void)
{
    if (!s_active) return;
    step_track(+1);
}

void music_player_handle_key(uint8_t note, bool on)
{
    if (!s_active || !on) return;
    switch (note) {
    case 60: music_player_handle_aux1(); break;   /* C  play/pause */
    case 61: music_player_handle_aux2(); break;   /* C# stop */
    case 62: step_track(+1); break;               /* D  next */
    case 63: step_track(-1); break;               /* D# previous */
    default: break;
    }
}

/* ── Poll (runs from the octave-poll task, ~10 ms) ── */

void music_player_poll(void)
{
    if (!s_active) return;

    int count = 0;
    uint8_t loaded_deck = 0xFF;
    char loaded_name[SD_FILENAME_MAX] = {0};
    bool loaded_ok = false;
    bool had_response = sound_comm_poll_sd_response(
        s_files, SD_RESP_QUEUE_MAX, &count,
        &loaded_deck, loaded_name, sizeof(loaded_name), &loaded_ok,
        NULL, NULL, NULL, NULL, NULL);

    if (had_response && loaded_deck == 0xFF) {
        /* Directory listing — filter to WAV, sort, reset the cursor */
        s_file_count = 0;
        for (int i = 0; i < count && s_file_count < SD_RESP_QUEUE_MAX; i++) {
            if (s_files[i].flags & 0x01) {
                if (s_file_count != i) s_files[s_file_count] = s_files[i];
                s_file_count++;
            }
        }
        for (uint8_t left = 0; left < s_file_count; left++) {
            for (uint8_t right = left + 1; right < s_file_count; right++) {
                if (strcasecmp(s_files[left].name, s_files[right].name) > 0) {
                    sd_file_info_t swap = s_files[left];
                    s_files[left] = s_files[right];
                    s_files[right] = swap;
                }
            }
        }
        s_list_ready = true;
        if (s_cursor >= s_file_count) s_cursor = 0;
        ESP_LOGI(TAG, "SD list: %u WAV files", (unsigned)s_file_count);
        s_ui_dirty = true;
    }

    if (had_response && loaded_deck == MP_DECK) {
        s_loading = false;
        if (loaded_ok) {
            strncpy(s_loaded_name, loaded_name, SD_FILENAME_MAX - 1);
            s_loaded_name[SD_FILENAME_MAX - 1] = '\0';
            s_loaded = true;
            ESP_LOGI(TAG, "Loaded %s", s_loaded_name);
            if (s_autoplay) start_playback();
        } else {
            s_loaded = false;
            s_loaded_name[0] = '\0';
            s_autoplay = false;
            ESP_LOGE(TAG, "Failed to load %s", loaded_name);
        }
        s_ui_dirty = true;
    }

    int64_t now_us = esp_timer_get_time();
    if (now_us - s_last_status_request_us >= MP_STATUS_INTERVAL_US) {
        s_last_status_request_us = now_us;
        sound_comm_dj_request_status();
    }
    uint8_t remote_playing = 0;
    uint32_t status_generation = 0;
    sound_comm_get_dj_status(&remote_playing, &status_generation);
    uint32_t progress_generation = 0;
    uint32_t current[2], total[2];
    sound_comm_get_dj_progress(current, total, &progress_generation);
    if (progress_generation != s_progress_generation) {
        s_progress_generation = progress_generation;
        s_current_frame = current[MP_DECK];
        s_total_frames = total[MP_DECK];
        s_ui_dirty = true;
    }

    /* End of file: the deck silences itself at the end of the sample.
     * Require a fresh status after the start grace so a stale "not playing"
     * mask from before the play command cannot be mistaken for EOF. */
    bool at_end = s_total_frames > 0 && s_current_frame + 1 >= s_total_frames;
    if (s_playing && at_end &&
        now_us - s_play_started_us >= MP_START_STATUS_GRACE_US &&
        status_generation != s_play_status_generation &&
        (remote_playing & (1U << MP_DECK)) == 0) {
        s_playing = false;
        if (s_file_count > 1) {
            int c = (int)s_cursor + 1;
            if (c >= (int)s_file_count) c = 0;
            s_cursor = (uint8_t)c;
            ESP_LOGI(TAG, "EOF -> next: %s", s_files[s_cursor].name);
            load_track(true);
        } else {
            ESP_LOGI(TAG, "EOF -> stopped");
        }
        s_ui_dirty = true;
    }

    if (s_ui_dirty) refresh_ui();
}
