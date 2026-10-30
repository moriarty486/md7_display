/* ui_dj_mixer.c — single-deck Turntable screen
 *
 * One WAV, one platter: the left panel is the live M1 record (progress ring,
 * spinning marker), the right panel carries the file, transport state and the
 * M0 ±50% pitch read-out. */
#include "ui_dj_mixer.h"
#include "esp_lvgl_port.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TT_ACCENT  0x00DDC5
#define TT_NEG     0xFF9A3D
#define TT_PANEL   0x11161C
#define TT_BORDER  0x2B333D
#define TT_MUTED   0x7D8996
#define TT_TEXT    0xF2F5F7
#define TT_BLUE    0x7DD3FF
#define TT_WARN    0xFFCC44
#define TT_DIM     0x42506A

#define TT_NAME_MAX      128

/* Both panels fill the 428x142 page: 2 px side margins, a 14 px title strip,
 * and the panel bottoms land exactly on the last row. */
#define TT_INFO_X        2
#define TT_INFO_Y        14
#define TT_INFO_W        280
#define TT_DECK_X        284
#define TT_DECK_Y        14
#define TT_DECK_W        142   /* also the needle's fixed frame */
#define TT_DECK_H        128

#define TT_PLATTER_SIZE  108   /* progress ring / record outline */
#define TT_PLATTER_CX    71    /* record centre inside the deck panel */
#define TT_PLATTER_CY    56
#define TT_NEEDLE_LEN    41
#define TT_NEEDLE_W      4
#define TT_PITCH_SPAN    132   /* half of the 264 px pitch rail */

/* Last painted values — the 30 fps platter refresh must only repaint the
 * needle wedge, not re-lay-out every label on the page. */
static int32_t s_last_arc       = -1;
static int32_t s_last_rotation  = -1;
static int32_t s_last_progress  = -1;
static int8_t  s_last_playing   = -1;
static int32_t s_last_pitch     = 1000;
static char    s_last_state[16];
static char    s_last_file[TT_NAME_MAX];
static char    s_last_info[48];

/* Frame count → m:ss, h:mm:ss past an hour.  `tenths` adds one decimal: a
 * short sample would otherwise read 0:00 for its whole length. */
static void fmt_time(char *out, size_t n, uint32_t frames, uint32_t rate,
                     bool tenths)
{
    if (rate == 0) {
        snprintf(out, n, "--:--");
        return;
    }
    uint32_t secs = frames / rate;
    if (secs >= 3600U) {
        snprintf(out, n, "%lu:%02lu:%02lu",
                 (unsigned long)(secs / 3600U),
                 (unsigned long)((secs / 60U) % 60U),
                 (unsigned long)(secs % 60U));
    } else if (tenths) {
        snprintf(out, n, "%lu:%02lu.%lu",
                 (unsigned long)(secs / 60U),
                 (unsigned long)(secs % 60U),
                 (unsigned long)(((uint64_t)(frames % rate) * 10U) / rate));
    } else {
        snprintf(out, n, "%lu:%02lu",
                 (unsigned long)(secs / 60U),
                 (unsigned long)(secs % 60U));
    }
}

static lv_obj_t *s_arc;
static lv_obj_t *s_needle;
static lv_point_precise_t s_needle_pts[2];   /* deck-local, caller-owned */
static lv_point_precise_t s_needle_prev;     /* last drawn tip            */
static lv_obj_t *s_state_deck;
static lv_obj_t *s_file;
static lv_obj_t *s_info;
static lv_obj_t *s_progress;
static lv_obj_t *s_pitch_value;
static lv_obj_t *s_pitch_fill;

static lv_obj_t *make_panel(lv_obj_t *parent, lv_coord_t x, lv_coord_t y,
                            lv_coord_t w, lv_coord_t h)
{
    lv_obj_t *panel = lv_obj_create(parent);
    lv_obj_set_size(panel, w, h);
    lv_obj_set_pos(panel, x, y);
    lv_obj_set_style_bg_color(panel, lv_color_hex(TT_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(panel, 1, 0);
    lv_obj_set_style_border_color(panel, lv_color_hex(TT_BORDER), 0);
    lv_obj_set_style_radius(panel, 5, 0);
    lv_obj_set_style_pad_all(panel, 0, 0);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_CLICKABLE);
    return panel;
}

static lv_obj_t *make_circle(lv_obj_t *parent, lv_coord_t size,
                             lv_coord_t x, lv_coord_t y,
                             uint32_t background, uint32_t border,
                             lv_coord_t border_width)
{
    lv_obj_t *circle = lv_obj_create(parent);
    lv_obj_set_size(circle, size, size);
    lv_obj_set_pos(circle, x, y);
    lv_obj_set_style_radius(circle, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(circle, lv_color_hex((int)background), 0);
    lv_obj_set_style_bg_opa(circle,
        background == 0 ? LV_OPA_TRANSP : LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(circle, border_width, 0);
    lv_obj_set_style_border_color(circle, lv_color_hex((int)border), 0);
    lv_obj_set_style_pad_all(circle, 0, 0);
    lv_obj_clear_flag(circle, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(circle, LV_OBJ_FLAG_CLICKABLE);
    return circle;
}

static lv_obj_t *make_label(lv_obj_t *parent, const char *text,
                            lv_coord_t x, lv_coord_t y, lv_coord_t width,
                            lv_coord_t height, uint32_t color,
                            const lv_font_t *font, lv_text_align_t align)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_pos(label, x, y);
    lv_obj_set_width(label, width);
    if (height > 0) lv_obj_set_height(label, height);
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(label, align, 0);
    lv_obj_set_style_text_color(label, lv_color_hex((int)color), 0);
    lv_obj_set_style_text_font(label, font, 0);
    return label;
}

/* ── Platter ─────────────────────────────────────
 * Panel origin (5,16); the platter is a 96 px ring at (16,2) inside it, so
 * the record centre in panel coordinates is (64,50).
 *
 * The needle is an lv_line over a caller-owned two-point array: LVGL draws
 * the segment straight into the parent layer, so it costs one small draw
 * task and no buffer.  Do NOT go back to a rotated widget — any
 * transform_rotation makes LVGL classify the object as
 * LV_LAYER_TYPE_TRANSFORM and render it through an off-screen layer
 * allocated from the LVGL pool on every redraw; when that allocation fails
 * (the pool sits at ~92 %) lv_refr's flush loop waits forever for a draw
 * task the renderer keeps declining, and the watchdog resets the board.
 *
 * Only the swept wedge is invalidated, not the whole record. */
static void needle_place(float deg)
{
    if (!s_needle) return;
    float rad = (deg - 90.0f) * 0.017453293f;   /* 0° = 12 o'clock */
    lv_coord_t tip_x = (lv_coord_t)lroundf(TT_PLATTER_CX +
                                           cosf(rad) * TT_NEEDLE_LEN);
    lv_coord_t tip_y = (lv_coord_t)lroundf(TT_PLATTER_CY +
                                           sinf(rad) * TT_NEEDLE_LEN);

    lv_coord_t x1 = LV_MIN(TT_PLATTER_CX, LV_MIN((lv_coord_t)s_needle_prev.x,
                                                 tip_x));
    lv_coord_t y1 = LV_MIN(TT_PLATTER_CY, LV_MIN((lv_coord_t)s_needle_prev.y,
                                                 tip_y));
    lv_coord_t x2 = LV_MAX(TT_PLATTER_CX, LV_MAX((lv_coord_t)s_needle_prev.x,
                                                 tip_x));
    lv_coord_t y2 = LV_MAX(TT_PLATTER_CY, LV_MAX((lv_coord_t)s_needle_prev.y,
                                                 tip_y));

    s_needle_pts[1].x = tip_x;
    s_needle_pts[1].y = tip_y;
    s_needle_prev = s_needle_pts[1];

    lv_area_t coords;
    lv_obj_get_coords(s_needle, &coords);
    lv_area_t dirty = {
        .x1 = coords.x1 + x1 - TT_NEEDLE_W,
        .y1 = coords.y1 + y1 - TT_NEEDLE_W,
        .x2 = coords.x1 + x2 + TT_NEEDLE_W,
        .y2 = coords.y1 + y2 + TT_NEEDLE_W,
    };
    lv_obj_invalidate_area(s_needle, &dirty);
}

static void needle_color(bool playing)
{
    if (!s_needle) return;
    lv_obj_set_style_line_color(s_needle,
        lv_color_hex(playing ? TT_ACCENT : 0x5A6672), 0);
}

static void create_platter(lv_obj_t *deck)
{
    s_arc = lv_arc_create(deck);
    lv_obj_set_size(s_arc, TT_PLATTER_SIZE, TT_PLATTER_SIZE);
    lv_obj_set_pos(s_arc, TT_PLATTER_CX - TT_PLATTER_SIZE / 2,
                   TT_PLATTER_CY - TT_PLATTER_SIZE / 2);
    lv_arc_set_rotation(s_arc, 270);
    lv_arc_set_bg_angles(s_arc, 0, 360);
    lv_arc_set_range(s_arc, 0, 359);
    lv_arc_set_value(s_arc, 0);
    lv_obj_remove_style(s_arc, NULL, LV_PART_KNOB);
    lv_obj_clear_flag(s_arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_opa(s_arc, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_arc, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_arc, 0, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_arc, 4, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_arc, 4, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(s_arc, true, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_arc, lv_color_hex(0x29323A), LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_arc, lv_color_hex(TT_ACCENT), LV_PART_INDICATOR);

    /* Concentric record: outer disc, two grooves, label area, spindle. */
    make_circle(deck, 94, TT_PLATTER_CX - 47, TT_PLATTER_CY - 47,
                0x0B0F13, TT_BORDER, 1);
    make_circle(deck, 78, TT_PLATTER_CX - 39, TT_PLATTER_CY - 39,
                0, 0x1B232A, 1);
    make_circle(deck, 64, TT_PLATTER_CX - 32, TT_PLATTER_CY - 32,
                0, 0x1B232A, 1);
    make_circle(deck, 36, TT_PLATTER_CX - 18, TT_PLATTER_CY - 18,
                0x16232B, TT_BORDER, 1);

    s_needle = lv_line_create(deck);
    lv_obj_set_pos(s_needle, 0, 0);
    lv_obj_set_size(s_needle, TT_DECK_W, TT_DECK_H);   /* fixed frame */
    lv_obj_clear_flag(s_needle, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(s_needle, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_line_width(s_needle, TT_NEEDLE_W, 0);
    lv_obj_set_style_line_rounded(s_needle, true, 0);
    lv_obj_set_style_line_color(s_needle, lv_color_hex(0x5A6672), 0);
    s_needle_pts[0].x = TT_PLATTER_CX;
    s_needle_pts[0].y = TT_PLATTER_CY;
    s_needle_pts[1].x = TT_PLATTER_CX;
    s_needle_pts[1].y = TT_PLATTER_CY - TT_NEEDLE_LEN;
    s_needle_prev = s_needle_pts[1];
    lv_line_set_points_mutable(s_needle, s_needle_pts, 2);

    make_circle(deck, 8, TT_PLATTER_CX - 4, TT_PLATTER_CY - 4,
                TT_ACCENT, TT_ACCENT, 0);
}

void dj_mixer_page_create(lv_obj_t *parent)
{
    lv_obj_set_style_pad_all(parent, 0, 0);
    lv_obj_set_scrollbar_mode(parent, LV_SCROLLBAR_MODE_OFF);

    make_label(parent, "TURNTABLE", 2, -2, 110, 18, TT_ACCENT,
               &lv_font_montserrat_14, LV_TEXT_ALIGN_LEFT);
    make_label(parent, "AUX1 NEXT   AUX2 FILES   AUX3 PLAY/STOP", 112, -2,
               314, 18, TT_MUTED, &lv_font_montserrat_12, LV_TEXT_ALIGN_RIGHT);

    /* ── Info panel (left) ─────────────────────── */
    lv_obj_t *info = make_panel(parent, TT_INFO_X, TT_INFO_Y, TT_INFO_W,
                                TT_DECK_H);

    s_file = make_label(info, "SCANNING SD...", 8, 4, 264, 18, TT_TEXT,
                        &lv_font_montserrat_14, LV_TEXT_ALIGN_LEFT);

    s_progress = lv_bar_create(info);
    lv_obj_set_size(s_progress, 264, 10);
    lv_obj_set_pos(s_progress, 8, 30);
    lv_bar_set_range(s_progress, 0, 1000);
    lv_bar_set_value(s_progress, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_progress, lv_color_hex(0x161D24), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_progress, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(s_progress, 5, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_progress, lv_color_hex(TT_ACCENT),
                              LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_progress, 5, LV_PART_INDICATOR);

    s_info = make_label(info, "POS --", 8, 46, 264, 12, TT_MUTED,
                        &lv_font_montserrat_10, LV_TEXT_ALIGN_LEFT);

    make_label(info, "PITCH  (M0)", 8, 68, 110, 14, TT_MUTED,
               &lv_font_montserrat_10, LV_TEXT_ALIGN_LEFT);
    s_pitch_value = make_label(info, "0%", 120, 56, 152, 0, TT_TEXT,
                               &lv_font_montserrat_22, LV_TEXT_ALIGN_RIGHT);

    lv_obj_t *rail = lv_obj_create(info);
    lv_obj_set_size(rail, 264, 10);
    lv_obj_set_pos(rail, 8, 92);
    lv_obj_set_style_bg_color(rail, lv_color_hex(0x161D24), 0);
    lv_obj_set_style_bg_opa(rail, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(rail, 0, 0);
    lv_obj_set_style_radius(rail, 5, 0);
    lv_obj_set_style_pad_all(rail, 0, 0);
    lv_obj_clear_flag(rail, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(rail, LV_OBJ_FLAG_CLICKABLE);

    s_pitch_fill = lv_obj_create(rail);
    lv_obj_set_size(s_pitch_fill, 2, 6);
    lv_obj_set_pos(s_pitch_fill, TT_PITCH_SPAN, 2);
    lv_obj_set_style_bg_color(s_pitch_fill, lv_color_hex(TT_TEXT), 0);
    lv_obj_set_style_bg_opa(s_pitch_fill, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_pitch_fill, 0, 0);
    lv_obj_set_style_radius(s_pitch_fill, 3, 0);
    lv_obj_set_style_pad_all(s_pitch_fill, 0, 0);
    lv_obj_clear_flag(s_pitch_fill, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(s_pitch_fill, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *mark = lv_obj_create(rail);
    lv_obj_set_size(mark, 2, 10);
    lv_obj_set_pos(mark, TT_PITCH_SPAN, 0);
    lv_obj_set_style_bg_color(mark, lv_color_hex(0xEAF0F3), 0);
    lv_obj_set_style_bg_opa(mark, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(mark, 0, 0);
    lv_obj_set_style_radius(mark, 1, 0);
    lv_obj_set_style_pad_all(mark, 0, 0);
    lv_obj_clear_flag(mark, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(mark, LV_OBJ_FLAG_CLICKABLE);

    make_label(info, "-50", 8, 104, 40, 12, TT_MUTED,
               &lv_font_montserrat_10, LV_TEXT_ALIGN_LEFT);
    make_label(info, "0", 112, 104, 56, 12, TT_MUTED,
               &lv_font_montserrat_10, LV_TEXT_ALIGN_CENTER);
    make_label(info, "+50", 224, 104, 48, 12, TT_MUTED,
               &lv_font_montserrat_10, LV_TEXT_ALIGN_RIGHT);

    /* ── Platter panel (right) ─────────────────── */
    lv_obj_t *deck = make_panel(parent, TT_DECK_X, TT_DECK_Y, TT_DECK_W,
                                TT_DECK_H);
    create_platter(deck);
    s_state_deck = make_label(deck, "SCANNING", 4, 112, TT_DECK_W - 8, 14,
                              TT_MUTED, &lv_font_montserrat_12,
                              LV_TEXT_ALIGN_CENTER);
}

void dj_mixer_page_update(const dj_mixer_view_t *view)
{
    if (!view || !lvgl_port_lock(0)) return;

    uint32_t total = view->total_frames;
    uint32_t current = view->current_frame;
    if (current > total) current = total;
    int progress = total > 0 ? (int)(((uint64_t)current * 359U) / total) : 0;

    if (s_arc && progress != s_last_arc) {
        s_last_arc = progress;
        lv_arc_set_value(s_arc, progress);
    }

    int32_t rotation = (int32_t)(view->platter_deg * 10.0f) % 3600;
    if (rotation < 0) rotation += 3600;
    if (rotation != s_last_rotation) {
        s_last_rotation = rotation;
        needle_place(view->platter_deg);
    }
    int8_t playing = view->is_playing ? 1 : 0;
    if (playing != s_last_playing) {
        s_last_playing = playing;
        needle_color(playing);
    }

    if (s_file) {
        const char *name = view->file;
        if (!name || !name[0]) name = "NO WAV";
        if (strcmp(s_last_file, name) != 0) {
            strncpy(s_last_file, name, sizeof(s_last_file) - 1);
            s_last_file[sizeof(s_last_file) - 1] = '\0';
            lv_label_set_text(s_file, name);
        }
    }

    const char *state = "READY";
    uint32_t state_color = TT_MUTED;
    if (view->is_loading) {
        state = "LOADING";  state_color = TT_WARN;
    } else if (view->is_playing) {
        state = "PLAYING";  state_color = TT_ACCENT;
    } else if (view->at_end) {
        state = "END";      state_color = TT_WARN;
    } else if (view->is_loaded && !view->transport_on) {
        state = current == 0 ? "CUED" : "PAUSED";
        state_color = TT_BLUE;
    } else if (view->is_loaded) {
        /* Motor stopped but the deck is still live: the platter can be
         * scratched by hand, like a turntable with the motor off. */
        state = "LIVE";     state_color = TT_BLUE;
    } else if (!view->list_ready) {
        state = "SCANNING"; state_color = TT_MUTED;
    } else if (view->file_count == 0) {
        state = "NO WAV";   state_color = TT_MUTED;
    }
    if (strcmp(s_last_state, state) != 0) {
        strncpy(s_last_state, state, sizeof(s_last_state) - 1);
        s_last_state[sizeof(s_last_state) - 1] = '\0';
        if (s_state_deck) {
            lv_label_set_text(s_state_deck, state);
            lv_obj_set_style_text_color(s_state_deck,
                                        lv_color_hex((int)state_color), 0);
        }
    }

    uint32_t percent = total > 0
        ? (uint32_t)(((uint64_t)current * 100U) / total) : 0;
    uint32_t rate = view->sample_rate;
    if (s_progress) {
        int32_t value = (int32_t)(percent * 10U);
        if (value != s_last_progress) {
            s_last_progress = value;
            lv_bar_set_value(s_progress, value, LV_ANIM_OFF);
        }
    }
    if (s_info) {
        char info[32];
        if (total > 0 && rate > 0) {
            char elapsed[14], length[14];
            bool tenths = (total / rate) < 10U;
            fmt_time(elapsed, sizeof(elapsed), current, rate, tenths);
            fmt_time(length, sizeof(length), total, rate, tenths);
            snprintf(info, sizeof(info), "%s / %s", elapsed, length);
        } else if (total > 0) {
            snprintf(info, sizeof(info), "POS %lu%%", (unsigned long)percent);
        } else if (view->file_count > 0) {
            snprintf(info, sizeof(info), "FILE %u / %u   POS --",
                     (unsigned)(view->cursor + 1),
                     (unsigned)view->file_count);
        } else {
            snprintf(info, sizeof(info), "POS --");
        }
        if (strcmp(s_last_info, info) != 0) {
            strncpy(s_last_info, info, sizeof(s_last_info) - 1);
            s_last_info[sizeof(s_last_info) - 1] = '\0';
            lv_label_set_text(s_info, info);
        }
    }

    int pitch = view->pitch_pct;
    if (pitch < -50) pitch = -50;
    if (pitch > 50) pitch = 50;
    if (pitch != s_last_pitch) {
        s_last_pitch = pitch;
        uint32_t color = pitch > 0 ? TT_ACCENT
                       : (pitch < 0 ? TT_NEG : TT_TEXT);
        if (s_pitch_value) {
            if (pitch == 0) lv_label_set_text(s_pitch_value, "0%");
            else lv_label_set_text_fmt(s_pitch_value, "%+d%%", pitch);
            lv_obj_set_style_text_color(s_pitch_value,
                                        lv_color_hex((int)color), 0);
        }
        if (s_pitch_fill) {
            int width = abs(pitch) * TT_PITCH_SPAN / 50;
            if (width < 2) width = 2;
            int x = pitch >= 0 ? TT_PITCH_SPAN : TT_PITCH_SPAN - width;
            lv_obj_set_pos(s_pitch_fill, x, 2);
            lv_obj_set_width(s_pitch_fill, width);
            lv_obj_set_style_bg_color(s_pitch_fill,
                                      lv_color_hex((int)color), 0);
        }
    }

    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}
