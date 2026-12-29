/*
 * ui_trim.c — Waveform Trim editor page (Beat & Sampler · FX loader)
 *
 * Layout mirrors the Figma mock ("WAVEFORM TRIM"):
 *   header (title · M0/M1 hint · #slot name)  ·  waveform panel with
 *   min/max bars, shaded cut regions and teal/amber START/END cursors  ·
 *   START / END / LEN / ZOOM readouts  ·  status hint  ·  action row.
 *
 * Pure view — all state lives in mode_beat_sampler.c.
 */
#include "esp_attr.h"
#include "ui_trim.h"
#include "esp_lvgl_port.h"
#include <stdio.h>
#include <string.h>

#define C_BG         0x0A0A0E
#define C_PANEL      0x10131A
#define C_BORDER     0x2A2E38
#define C_ACCENT     0x00FFCC
#define C_AMBER      0xFFB300
#define C_BAR        0x1FA083
#define C_BAR_DIM    0x1C4A42
#define C_TEXT_IDLE  0x7A7F8C
#define C_TEXT_DIM   0x42506A

#define TRIM_POINTS 200
#define WAVE_X 6
#define WAVE_Y 16
#define WAVE_W 416
#define WAVE_H 64

static lv_obj_t *s_title   = NULL;
static lv_obj_t *s_hint    = NULL;   /* "M0 = START  M1 = END" */
static lv_obj_t *s_slot    = NULL;   /* "#258 NAME" (right) */
static lv_obj_t *s_wave    = NULL;   /* waveform panel */
/* Min/max envelope as two polylines (1 object each — a per-column bar
 * approach exhausted LVGL's 128 KB pool) */
static lv_obj_t *s_line_max = NULL;
static lv_obj_t *s_line_min = NULL;
EXT_RAM_BSS_ATTR static lv_point_precise_t s_pts_max[TRIM_POINTS];
EXT_RAM_BSS_ATTR static lv_point_precise_t s_pts_min[TRIM_POINTS];
static lv_obj_t *s_shade_l = NULL;
static lv_obj_t *s_shade_r = NULL;
static lv_obj_t *s_mark_s  = NULL;
static lv_obj_t *s_mark_e  = NULL;
static lv_obj_t *s_chip[4] = { NULL, NULL, NULL, NULL }; /* START/END/LEN/ZOOM */
static lv_obj_t *s_status  = NULL;
static lv_obj_t *s_actions = NULL;

static lv_obj_t *trim_label(lv_obj_t *parent, const char *txt, uint32_t color,
                            const lv_font_t *font)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, txt);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_style_text_font(l, font, 0);
    return l;
}

static void fmt_secs(char *buf, size_t n, float frames, uint32_t rate)
{
    if (rate == 0) {
        snprintf(buf, n, "--");
        return;
    }
    snprintf(buf, n, "%.3f s", (double)frames / (double)rate);
}

void trim_page_create(lv_obj_t *parent)
{
    s_title = trim_label(parent, "WAVEFORM TRIM", C_ACCENT,
                         &lv_font_montserrat_14);
    lv_obj_set_pos(s_title, 1, -3);

    s_hint = trim_label(parent, "M0 = START  M1 = END", C_TEXT_IDLE,
                        &lv_font_montserrat_12);
    lv_obj_set_pos(s_hint, 150, 0);
    lv_obj_set_width(s_hint, 150);
    lv_obj_set_height(s_hint, 15);
    lv_label_set_long_mode(s_hint, LV_LABEL_LONG_DOT);

    s_slot = trim_label(parent, "", C_TEXT_DIM, &lv_font_montserrat_12);
    lv_obj_set_pos(s_slot, 302, 0);
    lv_obj_set_width(s_slot, 124);
    lv_obj_set_height(s_slot, 15);
    lv_label_set_long_mode(s_slot, LV_LABEL_LONG_DOT);

    /* ── waveform panel ── */
    s_wave = lv_obj_create(parent);
    lv_obj_set_size(s_wave, WAVE_W, WAVE_H);
    lv_obj_set_pos(s_wave, WAVE_X, WAVE_Y);
    lv_obj_set_style_bg_color(s_wave, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(s_wave, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_wave, 1, 0);
    lv_obj_set_style_border_color(s_wave, lv_color_hex(C_BORDER), 0);
    lv_obj_set_style_radius(s_wave, 3, 0);
    lv_obj_set_style_pad_all(s_wave, 0, 0);
    lv_obj_clear_flag(s_wave, LV_OBJ_FLAG_SCROLLABLE);

    for (int i = 0; i < TRIM_POINTS; i++) {
        s_pts_max[i].x = 2.0f + (float)(WAVE_W - 4) * i / (TRIM_POINTS - 1);
        s_pts_max[i].y = 32.0f;
        s_pts_min[i] = s_pts_max[i];
    }
    s_line_max = lv_line_create(s_wave);
    lv_obj_set_style_line_width(s_line_max, 2, 0);
    lv_obj_set_style_line_color(s_line_max, lv_color_hex(C_BAR_DIM), 0);
    lv_line_set_points(s_line_max, s_pts_max, TRIM_POINTS);
    s_line_min = lv_line_create(s_wave);
    lv_obj_set_style_line_width(s_line_min, 2, 0);
    lv_obj_set_style_line_color(s_line_min, lv_color_hex(C_BAR_DIM), 0);
    lv_line_set_points(s_line_min, s_pts_min, TRIM_POINTS);

    s_shade_l = lv_obj_create(s_wave);
    lv_obj_set_style_bg_color(s_shade_l, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_shade_l, 160, 0);
    lv_obj_set_style_border_width(s_shade_l, 0, 0);
    lv_obj_set_style_pad_all(s_shade_l, 0, 0);
    lv_obj_clear_flag(s_shade_l, LV_OBJ_FLAG_SCROLLABLE);

    s_shade_r = lv_obj_create(s_wave);
    lv_obj_set_style_bg_color(s_shade_r, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_shade_r, 160, 0);
    lv_obj_set_style_border_width(s_shade_r, 0, 0);
    lv_obj_set_style_pad_all(s_shade_r, 0, 0);
    lv_obj_clear_flag(s_shade_r, LV_OBJ_FLAG_SCROLLABLE);

    s_mark_s = lv_obj_create(s_wave);
    lv_obj_set_size(s_mark_s, 2, WAVE_H - 2);
    lv_obj_set_style_bg_color(s_mark_s, lv_color_hex(C_ACCENT), 0);
    lv_obj_set_style_bg_opa(s_mark_s, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_mark_s, 0, 0);
    lv_obj_set_style_pad_all(s_mark_s, 0, 0);
    lv_obj_clear_flag(s_mark_s, LV_OBJ_FLAG_SCROLLABLE);

    s_mark_e = lv_obj_create(s_wave);
    lv_obj_set_size(s_mark_e, 2, WAVE_H - 2);
    lv_obj_set_style_bg_color(s_mark_e, lv_color_hex(C_AMBER), 0);
    lv_obj_set_style_bg_opa(s_mark_e, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_mark_e, 0, 0);
    lv_obj_set_style_pad_all(s_mark_e, 0, 0);
    lv_obj_clear_flag(s_mark_e, LV_OBJ_FLAG_SCROLLABLE);

    /* ── readout chips ── */
    s_chip[0] = trim_label(parent, "START --", C_ACCENT,
                           &lv_font_montserrat_12);
    lv_obj_set_pos(s_chip[0], 6, 85);
    lv_obj_set_width(s_chip[0], 110);
    lv_obj_set_height(s_chip[0], 15);
    lv_label_set_long_mode(s_chip[0], LV_LABEL_LONG_DOT);

    s_chip[1] = trim_label(parent, "END --", C_AMBER, &lv_font_montserrat_12);
    lv_obj_set_pos(s_chip[1], 120, 85);
    lv_obj_set_width(s_chip[1], 110);
    lv_obj_set_height(s_chip[1], 15);
    lv_label_set_long_mode(s_chip[1], LV_LABEL_LONG_DOT);

    s_chip[2] = trim_label(parent, "LEN --", C_TEXT_IDLE,
                           &lv_font_montserrat_12);
    lv_obj_set_pos(s_chip[2], 234, 85);
    lv_obj_set_width(s_chip[2], 90);
    lv_obj_set_height(s_chip[2], 15);
    lv_label_set_long_mode(s_chip[2], LV_LABEL_LONG_DOT);

    s_chip[3] = trim_label(parent, "ZOOM x1", C_TEXT_IDLE,
                           &lv_font_montserrat_12);
    lv_obj_set_pos(s_chip[3], 328, 85);
    lv_obj_set_width(s_chip[3], 94);
    lv_obj_set_height(s_chip[3], 15);
    lv_label_set_long_mode(s_chip[3], LV_LABEL_LONG_DOT);

    s_status = trim_label(parent, "", C_TEXT_IDLE, &lv_font_montserrat_12);
    lv_obj_set_pos(s_status, 6, 104);
    lv_obj_set_width(s_status, 416);
    lv_obj_set_height(s_status, 15);
    lv_label_set_long_mode(s_status, LV_LABEL_LONG_DOT);

    s_actions = trim_label(parent,
        "M0 = START  M1 = END  AUX1 = SAVE  AUX2 = BACK  AUX3 = ZOOM",
        C_TEXT_IDLE, &lv_font_montserrat_12);
    lv_obj_set_pos(s_actions, 6, 124);
    lv_obj_set_width(s_actions, 416);
    lv_obj_set_height(s_actions, 15);
    lv_label_set_long_mode(s_actions, LV_LABEL_LONG_DOT);
}

void trim_page_show(uint16_t slot, const char *name)
{
    if (!s_slot || !lvgl_port_lock(0)) return;
    char buf[80];
    snprintf(buf, sizeof(buf), "#%u  %s", (unsigned)slot, name ? name : "");
    lv_label_set_text(s_slot, buf);
    lv_label_set_text(s_status, "READING FILE...");
    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}

static void set_marker(lv_obj_t *mark, bool visible, int x)
{
    if (x < 2) x = 2;
    if (x > WAVE_W - 4) x = WAVE_W - 4;
    lv_obj_set_pos(mark, x, 1);
    if (visible) lv_obj_remove_flag(mark, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(mark, LV_OBJ_FLAG_HIDDEN);
}

void trim_page_update(const trim_view_t *view)
{
    if (!s_wave || !view) return;
    if (!lvgl_port_lock(0)) return;

    /* ── status line ── */
    const char *status;
    if (view->info_failed)       status = "NO WAV IN THIS SLOT";
    else if (!view->info_ok)     status = "READING FILE...";
    else if (view->save_failed)  status = "SAVE FAILED - PRESS AUX1 TO RETRY";
    else if (view->saving)       status = "SAVING...";
    else if (view->wave_failed)  status = "WAVEFORM UNAVAILABLE";
    else if (!view->wave_ready)  status = "SCANNING WAVEFORM...";
    else                         status = "KEYS = AUDITION";
    lv_label_set_text(s_status, status);
    lv_obj_set_style_text_color(s_status,
        lv_color_hex(view->save_failed || view->info_failed ? C_AMBER
                                                            : C_TEXT_IDLE), 0);

    /* ── chips ── */
    char buf[32];
    if (view->info_ok && view->rate > 0) {
        fmt_secs(buf, sizeof(buf), view->start_f, view->rate);
        char line[48];
        snprintf(line, sizeof(line), "START %s", buf);
        lv_label_set_text(s_chip[0], line);
        fmt_secs(buf, sizeof(buf), view->end_f, view->rate);
        snprintf(line, sizeof(line), "END %s", buf);
        lv_label_set_text(s_chip[1], line);
        fmt_secs(buf, sizeof(buf), view->end_f - view->start_f, view->rate);
        snprintf(line, sizeof(line), "LEN %s", buf);
        lv_label_set_text(s_chip[2], line);
    } else {
        lv_label_set_text(s_chip[0], "START --");
        lv_label_set_text(s_chip[1], "END --");
        lv_label_set_text(s_chip[2], "LEN --");
    }
    snprintf(buf, sizeof(buf), "ZOOM x%u", (unsigned)view->zoom);
    lv_label_set_text(s_chip[3], buf);
    /* Highlight the zoom chip while a cursor can move finely */
    lv_obj_set_style_text_color(s_chip[3],
        lv_color_hex(view->zoom > 1 ? C_ACCENT : C_TEXT_IDLE), 0);

    /* ── waveform + markers ── */
    bool show_markers = view->info_ok && view->frames > 0 && view->rate > 0;
    float span = view->view1 - view->view0;
    if (span <= 0) span = 1;

    if (view->wave_ready && view->wmin && view->wmax && view->buckets > 0 &&
        view->frames > 0) {
        /* Normalize to the file's own envelope peak. */
        int peak = 1;
        for (uint8_t b = 0; b < view->buckets; b++) {
            int a = view->wmin[b] < 0 ? -view->wmin[b] : view->wmin[b];
            int c = view->wmax[b] < 0 ? -view->wmax[b] : view->wmax[b];
            if (a > peak) peak = a;
            if (c > peak) peak = c;
        }
        if (peak < 4) peak = 4;
        float scale = 31.0f / (float)peak;

        for (int i = 0; i < TRIM_POINTS; i++) {
            float f0 = view->view0 + span * (float)i / TRIM_POINTS;
            float f1 = view->view0 + span * (float)(i + 1) / TRIM_POINTS;
            int b0 = (int)((f0 * view->buckets) / view->frames);
            int b1 = (int)((f1 * view->buckets) / view->frames);
            if (b0 < 0) b0 = 0;
            if (b0 > view->buckets - 1) b0 = view->buckets - 1;
            if (b1 <= b0) b1 = b0 + 1;
            if (b1 > view->buckets) b1 = view->buckets;

            int mn = 0, mx = 0;
            for (int b = b0; b < b1; b++) {
                if (view->wmin[b] < mn) mn = view->wmin[b];
                if (view->wmax[b] > mx) mx = view->wmax[b];
            }
            float x = 2.0f + (float)(WAVE_W - 4) * i / (TRIM_POINTS - 1);
            float y_max = 32.0f - (float)mx * scale;
            float y_min = 32.0f - (float)mn * scale;
            if (y_max < 1.0f) y_max = 1.0f;
            if (y_max > WAVE_H - 1.0f) y_max = WAVE_H - 1.0f;
            if (y_min < 1.0f) y_min = 1.0f;
            if (y_min > WAVE_H - 1.0f) y_min = WAVE_H - 1.0f;
            s_pts_max[i].x = x;
            s_pts_max[i].y = y_max;
            s_pts_min[i].x = x;
            s_pts_min[i].y = y_min;
        }
        lv_line_set_points(s_line_max, s_pts_max, TRIM_POINTS);
        lv_line_set_points(s_line_min, s_pts_min, TRIM_POINTS);
        lv_obj_set_style_line_color(s_line_max, lv_color_hex(C_BAR), 0);
        lv_obj_set_style_line_color(s_line_min, lv_color_hex(C_BAR), 0);
    } else {
        /* No data yet — flat dim line. */
        for (int i = 0; i < TRIM_POINTS; i++) {
            s_pts_max[i].y = 32.0f;
            s_pts_min[i].y = 32.0f;
        }
        lv_line_set_points(s_line_max, s_pts_max, TRIM_POINTS);
        lv_line_set_points(s_line_min, s_pts_min, TRIM_POINTS);
        lv_obj_set_style_line_color(s_line_max, lv_color_hex(C_BAR_DIM), 0);
        lv_obj_set_style_line_color(s_line_min, lv_color_hex(C_BAR_DIM), 0);
    }

    /* markers + shading */
    if (show_markers) {
        int xs = 2 + (int)((view->start_f - view->view0) / span * 412.0f);
        int xe = 2 + (int)((view->end_f - view->view0) / span * 412.0f);
        set_marker(s_mark_s, true, xs);
        set_marker(s_mark_e, true, xe);

        int wl = xs - 2;
        if (wl > 0) {
            lv_obj_set_pos(s_shade_l, 2, 1);
            lv_obj_set_size(s_shade_l, wl, WAVE_H - 2);
            lv_obj_remove_flag(s_shade_l, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_shade_l, LV_OBJ_FLAG_HIDDEN);
        }
        int wr = (WAVE_W - 2) - xe;
        if (wr > 0) {
            lv_obj_set_pos(s_shade_r, xe, 1);
            lv_obj_set_size(s_shade_r, wr, WAVE_H - 2);
            lv_obj_remove_flag(s_shade_r, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_shade_r, LV_OBJ_FLAG_HIDDEN);
        }
    } else {
        lv_obj_add_flag(s_mark_s, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_mark_e, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_shade_l, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_shade_r, LV_OBJ_FLAG_HIDDEN);
    }

    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}
