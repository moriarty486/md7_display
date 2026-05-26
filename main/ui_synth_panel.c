/*
 * ui_synth_panel.c — Synth Dashboard Panel (POLY-1)
 * Pixel-perfect implementation from Figma MD-1 design (node 9:3).
 * 428×142px dark synth UI: OSC waveform + buttons | FILTER knobs | OUTPUT vol + BPM
 */
#include "ui_synth_panel.h"
#include "ui_styles.h"
#include <math.h>
#include <stdio.h>

/* ─────────────────────────────────────────────────
 *  Design Tokens — exact values from Figma
 * ───────────────────────────────────────────────── */
#define PANEL_W             428
#define PANEL_H             142
#define PANEL_BG            0x0A0A0E    /* screen bg */
#define CONTAINER_BG        0x111116    /* main container surface */
#define CONTAINER_BORDER    0x222230    /* 2px border */
#define CONTAINER_RADIUS    6
#define HEADER_H            18
#define HEADER_BG           0x0C0C12
#define HEADER_BORDER       0x222230
#define BODY_TOP            18          /* header_h */
#define BODY_H              (PANEL_H - HEADER_H)

#define OSC_W               130
#define FILTER_W            133
#define OUTPUT_FLEX         161         /* flex-grow: fills remaining */ /* ~165px at 428 */

#define COLOR_SYNTH_GREEN   0x00E5A0
#define COLOR_SYNTH_CYAN    0x00CFFF
#define COLOR_SYNTH_ORANGE  0xFF6B35
#define COLOR_LABEL_DIM     0x404058
#define COLOR_LABEL_MID     0x606078
#define COLOR_LABEL_MUTED   0x555568
#define COLOR_TEXT_INACTIVE 0x444458
#define COLOR_DIVIDER       0x1A1A22
#define COLOR_PANEL_BG      0x080810
#define COLOR_BUTTON_BG     0x0E0E18
#define COLOR_BORDER_MID    0x1E1E2A
#define COLOR_PLAY_BORDER   0x333344

/* ─────────────────────────────────────────────────
 *  Static references for refresh
 * ───────────────────────────────────────────────── */
static lv_obj_t *s_wave_btns[4];
static lv_obj_t *s_cutoff_label;
static lv_obj_t *s_reso_label;
static lv_obj_t *s_bpm_label;
static lv_obj_t *s_volume_arc;
static lv_obj_t *s_cutoff_arc;
static lv_obj_t *s_reso_arc;

/* ─────────────────────────────────────────────────
 *  Local styles — synth-specific, not in ui_styles.h
 * ───────────────────────────────────────────────── */
static lv_style_t style_synth_panel;
static lv_style_t style_synth_header;
static lv_style_t style_synth_heading;
static lv_style_t style_synth_section_label;
static lv_style_t style_synth_wave_panel;
static lv_style_t style_synth_btn_active;
static lv_style_t style_synth_btn_inactive;
static lv_style_t style_synth_knob_label;
static lv_style_t style_synth_value_orange;
static lv_style_t style_synth_knob_bg;
static lv_style_t style_synth_knob_indicator;
static lv_style_t style_synth_divider_dot;
static lv_style_t style_synth_bpm_box;
static lv_style_t style_synth_bpm_value;
static lv_style_t style_synth_bpm_label;
static lv_style_t style_synth_status_dot;
static lv_style_t style_synth_play_btn;

/* ─────────────────────────────────────────────────
 *  Local Style Init
 * ───────────────────────────────────────────────── */
static void synth_styles_init(void) {
    /* Main panel background */
    lv_style_init(&style_synth_panel);
    lv_style_set_bg_color(&style_synth_panel, lv_color_hex(CONTAINER_BG));
    lv_style_set_bg_opa(&style_synth_panel, LV_OPA_COVER);
    lv_style_set_radius(&style_synth_panel, CONTAINER_RADIUS);
    lv_style_set_border_width(&style_synth_panel, 2);
    lv_style_set_border_color(&style_synth_panel, lv_color_hex(CONTAINER_BORDER));
    lv_style_set_border_opa(&style_synth_panel, LV_OPA_COVER);
    lv_style_set_pad_all(&style_synth_panel, 0);
    lv_style_set_clip_corner(&style_synth_panel, true);

    /* Header bar */
    lv_style_init(&style_synth_header);
    lv_style_set_bg_color(&style_synth_header, lv_color_hex(HEADER_BG));
    lv_style_set_bg_opa(&style_synth_header, LV_OPA_COVER);
    lv_style_set_border_width(&style_synth_header, 0);
    lv_style_set_border_side(&style_synth_header, LV_BORDER_SIDE_BOTTOM);
    lv_style_set_border_color(&style_synth_header, lv_color_hex(HEADER_BORDER));
    lv_style_set_border_opa(&style_synth_header, LV_OPA_COVER);
    lv_style_set_pad_hor(&style_synth_header, 12);
    lv_style_set_pad_ver(&style_synth_header, 1);
    lv_style_set_radius(&style_synth_header, 0);

    /* POLY-1 heading in neon green */
    lv_style_init(&style_synth_heading);
    lv_style_set_text_color(&style_synth_heading, lv_color_hex(COLOR_SYNTH_GREEN));
    lv_style_set_text_font(&style_synth_heading, LV_FONT_DEFAULT);

    /* Section label (OSCILLATOR, FILTER, OUTPUT) */
    lv_style_init(&style_synth_section_label);
    lv_style_set_text_color(&style_synth_section_label, lv_color_hex(COLOR_LABEL_DIM));
    lv_style_set_text_font(&style_synth_section_label, LV_FONT_DEFAULT);

    /* Waveform panel background */
    lv_style_init(&style_synth_wave_panel);
    lv_style_set_bg_color(&style_synth_wave_panel, lv_color_hex(COLOR_PANEL_BG));
    lv_style_set_bg_opa(&style_synth_wave_panel, LV_OPA_COVER);
    lv_style_set_radius(&style_synth_wave_panel, 4);
    lv_style_set_border_width(&style_synth_wave_panel, 1);
    lv_style_set_border_color(&style_synth_wave_panel, lv_color_hex(COLOR_BORDER_MID));
    lv_style_set_border_opa(&style_synth_wave_panel, LV_OPA_COVER);
    lv_style_set_pad_all(&style_synth_wave_panel, 1);
    lv_style_set_clip_corner(&style_synth_wave_panel, true);

    /* Active waveform button (SAW state — green accent) */
    lv_style_init(&style_synth_btn_active);
    lv_style_set_bg_color(&style_synth_btn_active, lv_color_hex(0x00E5A0));
    lv_style_set_bg_opa(&style_synth_btn_active, 38);  /* 15% opacity = ~38/255 */
    lv_style_set_border_width(&style_synth_btn_active, 1);
    lv_style_set_border_color(&style_synth_btn_active, lv_color_hex(COLOR_SYNTH_GREEN));
    lv_style_set_border_opa(&style_synth_btn_active, LV_OPA_COVER);
    lv_style_set_radius(&style_synth_btn_active, 3);
    lv_style_set_text_color(&style_synth_btn_active, lv_color_hex(COLOR_SYNTH_GREEN));
    lv_style_set_text_font(&style_synth_btn_active, LV_FONT_DEFAULT);
    lv_style_set_pad_hor(&style_synth_btn_active, 4);
    lv_style_set_pad_ver(&style_synth_btn_active, 3);

    /* Inactive waveform button */
    lv_style_init(&style_synth_btn_inactive);
    lv_style_set_bg_color(&style_synth_btn_inactive, lv_color_hex(COLOR_BUTTON_BG));
    lv_style_set_bg_opa(&style_synth_btn_inactive, LV_OPA_COVER);
    lv_style_set_border_width(&style_synth_btn_inactive, 1);
    lv_style_set_border_color(&style_synth_btn_inactive, lv_color_hex(CONTAINER_BORDER));
    lv_style_set_border_opa(&style_synth_btn_inactive, LV_OPA_COVER);
    lv_style_set_radius(&style_synth_btn_inactive, 3);
    lv_style_set_text_color(&style_synth_btn_inactive, lv_color_hex(COLOR_TEXT_INACTIVE));
    lv_style_set_text_font(&style_synth_btn_inactive, LV_FONT_DEFAULT);
    lv_style_set_pad_hor(&style_synth_btn_inactive, 4);
    lv_style_set_pad_ver(&style_synth_btn_inactive, 3);

    /* Knob label (CUTOFF, RESO, VOLUME) */
    lv_style_init(&style_synth_knob_label);
    lv_style_set_text_color(&style_synth_knob_label, lv_color_hex(COLOR_LABEL_MID));
    lv_style_set_text_font(&style_synth_knob_label, LV_FONT_DEFAULT);

    /* Orange value labels (CUT 70, RES 30) */
    lv_style_init(&style_synth_value_orange);
    lv_style_set_text_color(&style_synth_value_orange, lv_color_hex(COLOR_SYNTH_ORANGE));
    lv_style_set_text_font(&style_synth_value_orange, LV_FONT_DEFAULT);

    /* Knob background arc */
    lv_style_init(&style_synth_knob_bg);
    lv_style_set_arc_color(&style_synth_knob_bg, lv_color_hex(0x222230));
    lv_style_set_arc_width(&style_synth_knob_bg, 3);
    lv_style_set_arc_opa(&style_synth_knob_bg, LV_OPA_COVER);
    lv_style_set_bg_opa(&style_synth_knob_bg, LV_OPA_TRANSP);
    lv_style_set_pad_all(&style_synth_knob_bg, 0);

    /* Knob indicator (active fill) */
    lv_style_init(&style_synth_knob_indicator);
    lv_style_set_arc_color(&style_synth_knob_indicator, lv_color_hex(COLOR_SYNTH_ORANGE));
    lv_style_set_arc_width(&style_synth_knob_indicator, 3);
    lv_style_set_arc_opa(&style_synth_knob_indicator, LV_OPA_COVER);
    lv_style_set_bg_opa(&style_synth_knob_indicator, LV_OPA_TRANSP);
    lv_style_set_pad_all(&style_synth_knob_indicator, 0);

    /* Divider dot */
    lv_style_init(&style_synth_divider_dot);
    lv_style_set_bg_color(&style_synth_divider_dot, lv_color_hex(COLOR_DIVIDER));
    lv_style_set_bg_opa(&style_synth_divider_dot, LV_OPA_COVER);
    lv_style_set_radius(&style_synth_divider_dot, 2);
    lv_style_set_pad_all(&style_synth_divider_dot, 0);

    /* BPM box */
    lv_style_init(&style_synth_bpm_box);
    lv_style_set_bg_color(&style_synth_bpm_box, lv_color_hex(COLOR_PANEL_BG));
    lv_style_set_bg_opa(&style_synth_bpm_box, LV_OPA_COVER);
    lv_style_set_radius(&style_synth_bpm_box, 4);
    lv_style_set_border_width(&style_synth_bpm_box, 1);
    lv_style_set_border_color(&style_synth_bpm_box, lv_color_hex(COLOR_BORDER_MID));
    lv_style_set_border_opa(&style_synth_bpm_box, LV_OPA_COVER);
    lv_style_set_pad_hor(&style_synth_bpm_box, 11);
    lv_style_set_pad_ver(&style_synth_bpm_box, 7);

    /* BPM value (large cyan) */
    lv_style_init(&style_synth_bpm_value);
    lv_style_set_text_color(&style_synth_bpm_value, lv_color_hex(COLOR_SYNTH_CYAN));
    lv_style_set_text_font(&style_synth_bpm_value, LV_FONT_DEFAULT);

    /* BPM sub-label */
    lv_style_init(&style_synth_bpm_label);
    lv_style_set_text_color(&style_synth_bpm_label, lv_color_hex(COLOR_LABEL_DIM));
    lv_style_set_text_font(&style_synth_bpm_label, LV_FONT_DEFAULT);

    /* Status dot */
    lv_style_init(&style_synth_status_dot);
    lv_style_set_bg_color(&style_synth_status_dot, lv_color_hex(COLOR_DIVIDER));
    lv_style_set_bg_opa(&style_synth_status_dot, LV_OPA_COVER);
    lv_style_set_radius(&style_synth_status_dot, LV_RADIUS_CIRCLE);
    lv_style_set_pad_all(&style_synth_status_dot, 0);

    /* Play button shell */
    lv_style_init(&style_synth_play_btn);
    lv_style_set_bg_opa(&style_synth_play_btn, LV_OPA_TRANSP);
    lv_style_set_border_width(&style_synth_play_btn, 1);
    lv_style_set_border_color(&style_synth_play_btn, lv_color_hex(COLOR_PLAY_BORDER));
    lv_style_set_border_opa(&style_synth_play_btn, LV_OPA_COVER);
    lv_style_set_radius(&style_synth_play_btn, 3);
    lv_style_set_pad_all(&style_synth_play_btn, 2);
    lv_style_set_text_color(&style_synth_play_btn, lv_color_hex(COLOR_LABEL_MUTED));
    lv_style_set_text_font(&style_synth_play_btn, LV_FONT_DEFAULT);
}

/* ─────────────────────────────────────────────────
 *  Helper: draw a sine waveform on the canvas
 *  Uses lv_canvas_set_px (LVGL v9 compatible)
 * ───────────────────────────────────────────────── */
static void draw_sine_wave(lv_obj_t *canvas) {
    /* Fill background */
    lv_canvas_fill_bg(canvas, lv_color_hex(COLOR_PANEL_BG), LV_OPA_COVER);

    /* Draw sine wave points with neon green */
    lv_color_t wave_color = lv_color_hex(COLOR_SYNTH_GREEN);
    for (int x = 0; x < 109; x++) {
        float t = (float)x / 108.0f * 3.14159f * 4.0f;  /* 2 full cycles */
        int y = (int)(30.5f + 18.0f * sinf(t));
        if (y >= 0 && y < 61) {
            lv_canvas_set_px(canvas, x, y, wave_color, LV_OPA_70);
            /* Make line thicker: draw adjacent pixels */
            if (y + 1 < 61) lv_canvas_set_px(canvas, x, y + 1, wave_color, LV_OPA_40);
            if (y - 1 >= 0) lv_canvas_set_px(canvas, x, y - 1, wave_color, LV_OPA_40);
        }
    }

    /* Center line */
    lv_color_t center_color = lv_color_hex(0x333344);
    for (int x = 0; x < 109; x++) {
        lv_canvas_set_px(canvas, x, 30, center_color, LV_OPA_50);
    }
}

/* ─────────────────────────────────────────────────
 *  Helper: build a waveform button row item
 * ───────────────────────────────────────────────── */
static lv_obj_t *create_wave_button(lv_obj_t *parent, const char *text) {
    lv_obj_t *btn = lv_label_create(parent);
    lv_label_set_text(btn, text);
    lv_obj_add_style(btn, &style_synth_btn_inactive, 0);
    lv_obj_set_style_text_align(btn, LV_TEXT_ALIGN_CENTER, 0);
    return btn;
}

/* ─────────────────────────────────────────────────
 *  Helper: build a knob (arc + center dot + label)
 * ───────────────────────────────────────────────── */
static lv_obj_t *create_knob_with_arc(lv_obj_t *parent, const char *label_text) {
    /* Outer container */
    lv_obj_t *cont = lv_obj_create(parent);
    lv_obj_set_size(cont, 54, 72);
    lv_obj_set_flex_flow(cont, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(cont, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_bg_opa(cont, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(cont, 0, 0);
    lv_obj_set_style_pad_all(cont, 0, 0);

    /* Arc container */
    lv_obj_t *arc_cont = lv_obj_create(cont);
    lv_obj_set_size(arc_cont, 54, 54);
    lv_obj_set_style_bg_opa(arc_cont, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(arc_cont, 0, 0);
    lv_obj_set_style_pad_all(arc_cont, 0, 0);

    /* Background arc ring */
    lv_obj_t *arc_bg = lv_arc_create(arc_cont);
    lv_obj_set_size(arc_bg, 54, 54);
    lv_obj_center(arc_bg);
    lv_obj_add_style(arc_bg, &style_synth_knob_bg, LV_PART_MAIN);
    lv_obj_add_style(arc_bg, &style_synth_knob_bg, LV_PART_INDICATOR);
    lv_arc_set_bg_angles(arc_bg, 0, 360);
    lv_arc_set_rotation(arc_bg, 135);
    lv_arc_set_range(arc_bg, 0, 100);
    lv_arc_set_value(arc_bg, 60);
    lv_obj_remove_style(arc_bg, NULL, LV_PART_KNOB);
    lv_obj_set_style_bg_opa(arc_bg, LV_OPA_TRANSP, LV_PART_KNOB);

    /* Knob center dot */
    lv_obj_t *dot = lv_obj_create(arc_cont);
    lv_obj_set_size(dot, 32, 32);
    lv_obj_center(dot);
    lv_obj_set_style_bg_color(dot, lv_color_hex(0x1A1A24), 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(dot, 0, 0);
    lv_obj_set_style_pad_all(dot, 0, 0);

    /* Label below arc */
    lv_obj_t *label = lv_label_create(cont);
    lv_label_set_text(label, label_text);
    lv_obj_add_style(label, &style_synth_knob_label, 0);

    /* Return the arc for value updates */
    lv_obj_set_user_data(label, arc_bg);  /* stash arc ref on label for refresh */
    return arc_bg;
}

/* ─────────────────────────────────────────────────
 *  Panel Creation
 * ───────────────────────────────────────────────── */
lv_obj_t *ui_synth_panel_create(lv_obj_t *parent) {
    synth_styles_init();

    /* ── Outer wrapper (for exact positioning) ──── */
    lv_obj_t *wrap = lv_obj_create(parent);
    lv_obj_set_size(wrap, PANEL_W, PANEL_H);
    lv_obj_set_style_bg_opa(wrap, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(wrap, 0, 0);
    lv_obj_set_style_pad_all(wrap, 0, 0);

    /* ── Main container ─────────────────────────── */
    lv_obj_t *panel = lv_obj_create(wrap);
    lv_obj_set_size(panel, PANEL_W, PANEL_H);
    lv_obj_add_style(panel, &style_synth_panel, 0);

    /* ── Header bar ─────────────────────────────── */
    lv_obj_t *header = lv_obj_create(panel);
    lv_obj_set_size(header, PANEL_W, HEADER_H);
    lv_obj_add_style(header, &style_synth_header, 0);
    lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(header, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_align(header, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_scrollbar_mode(header, LV_SCROLLBAR_MODE_OFF);

    /* POLY-1 title */
    lv_obj_t *title = lv_label_create(header);
    lv_label_set_text(title, "POLY-1");
    lv_obj_add_style(title, &style_synth_heading, 0);

    /* Header right group: status dot + PLAY button */
    lv_obj_t *hdr_right = lv_obj_create(header);
    lv_obj_set_size(hdr_right, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(hdr_right, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(hdr_right, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_bg_opa(hdr_right, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(hdr_right, 0, 0);
    lv_obj_set_style_pad_all(hdr_right, 0, 0);
    lv_obj_set_style_pad_column(hdr_right, 10, 0);

    /* Status dot */
    lv_obj_t *dot = lv_obj_create(hdr_right);
    lv_obj_set_size(dot, 7, 7);
    lv_obj_add_style(dot, &style_synth_status_dot, 0);

    /* PLAY button */
    lv_obj_t *play_btn = lv_obj_create(hdr_right);
    lv_obj_set_size(play_btn, LV_SIZE_CONTENT, 14);
    lv_obj_add_style(play_btn, &style_synth_play_btn, 0);
    lv_obj_t *play_label = lv_label_create(play_btn);
    lv_label_set_text(play_label, "▶ PLAY");
    lv_obj_set_style_text_color(play_label, lv_color_hex(COLOR_LABEL_MUTED), 0);
    lv_obj_add_style(play_label, &style_synth_play_btn, 0);

    /* ── Body area ──────────────────────────────── */
    lv_obj_t *body = lv_obj_create(panel);
    lv_obj_set_size(body, PANEL_W, BODY_H);
    lv_obj_align(body, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(body, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_bg_opa(body, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(body, 0, 0);
    lv_obj_set_style_pad_all(body, 0, 0);

    /* ═══════════════════════════════════════════
     *  COLUMN 1: OSCILLATOR Section (130px)
     * ═══════════════════════════════════════════ */
    lv_obj_t *osc = lv_obj_create(body);
    lv_obj_set_size(osc, OSC_W, LV_SIZE_CONTENT);
    lv_obj_set_flex_grow(osc, 0);
    lv_obj_set_style_bg_opa(osc, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(osc, 0, 0);
    lv_obj_set_style_border_side(osc, LV_BORDER_SIDE_RIGHT, 0);
    lv_obj_set_style_border_color(osc, lv_color_hex(COLOR_BORDER_MID), 0);
    lv_obj_set_style_border_opa(osc, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(osc, 0, 0);
    lv_obj_set_style_pad_left(osc, 10, 0);
    lv_obj_set_style_pad_top(osc, 8, 0);
    lv_obj_set_style_pad_right(osc, 11, 0);
    lv_obj_set_style_pad_bottom(osc, 8, 0);

    /* "OSCILLATOR" heading */
    lv_obj_t *osc_label = lv_label_create(osc);
    lv_label_set_text(osc_label, "OSCILLATOR");
    lv_obj_add_style(osc_label, &style_synth_section_label, 0);
    lv_obj_align(osc_label, LV_ALIGN_TOP_LEFT, 0, 0);

    /* Waveform display panel (109×63) */
    lv_obj_t *wbuf = lv_obj_create(osc);
    lv_obj_set_size(wbuf, 109, 63);
    lv_obj_align(wbuf, LV_ALIGN_TOP_LEFT, 0, 20);
    lv_obj_add_style(wbuf, &style_synth_wave_panel, 0);
    lv_obj_set_scrollbar_mode(wbuf, LV_SCROLLBAR_MODE_OFF);

    /* Wave canvas inside the panel */
    lv_obj_t *wave_canvas = lv_canvas_create(wbuf);
    lv_obj_set_size(wave_canvas, 109, 61);
    lv_obj_center(wave_canvas);
    static uint8_t wave_buf[109 * 61 * 4];  /* LV_COLOR_FORMAT_ARGB8888 buffer */
    lv_canvas_set_buffer(wave_canvas, wave_buf, 109, 61, LV_COLOR_FORMAT_ARGB8888);
    draw_sine_wave(wave_canvas);

    /* Waveform buttons row (SIN | SAW | SQR | TRI) */
    lv_obj_t *wbtn_row = lv_obj_create(osc);
    lv_obj_set_size(wbtn_row, 109, 20);
    lv_obj_align(wbtn_row, LV_ALIGN_TOP_LEFT, 0, 89);
    lv_obj_set_flex_flow(wbtn_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(wbtn_row, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_bg_opa(wbtn_row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(wbtn_row, 0, 0);
    lv_obj_set_style_pad_all(wbtn_row, 0, 0);
    lv_obj_set_style_pad_column(wbtn_row, 4, 0);

    const char *wav_names[] = {"SIN", "SAW", "SQR", "TRI"};
    for (int i = 0; i < 4; i++) {
        s_wave_btns[i] = create_wave_button(wbtn_row, wav_names[i]);
        lv_obj_set_flex_grow(s_wave_btns[i], 1);  /* equal width */
    }
    /* Default active: SAW (index 1) */
    lv_obj_add_style(s_wave_btns[1], &style_synth_btn_active, 0);
    lv_obj_remove_style(s_wave_btns[1], &style_synth_btn_inactive, 0);

    /* ═══════════════════════════════════════════
     *  COLUMN 2: FILTER Section (133px)
     * ═══════════════════════════════════════════ */
    lv_obj_t *filter = lv_obj_create(body);
    lv_obj_set_size(filter, FILTER_W, LV_SIZE_CONTENT);
    lv_obj_set_flex_grow(filter, 0);
    lv_obj_set_flex_flow(filter, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(filter, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_bg_opa(filter, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(filter, 0, 0);
    lv_obj_set_style_border_side(filter, LV_BORDER_SIDE_RIGHT, 0);
    lv_obj_set_style_border_color(filter, lv_color_hex(COLOR_BORDER_MID), 0);
    lv_obj_set_style_border_opa(filter, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_left(filter, 12, 0);
    lv_obj_set_style_pad_right(filter, 13, 0);
    lv_obj_set_style_pad_top(filter, 8, 0);
    lv_obj_set_style_pad_bottom(filter, 8, 0);
    lv_obj_set_style_pad_row(filter, 4, 0);

    /* "FILTER" heading */
    lv_obj_t *filter_label = lv_label_create(filter);
    lv_label_set_text(filter_label, "FILTER");
    lv_obj_add_style(filter_label, &style_synth_section_label, 0);

    /* Knobs row */
    lv_obj_t *knob_row = lv_obj_create(filter);
    lv_obj_set_size(knob_row, LV_SIZE_CONTENT, 72);
    lv_obj_set_flex_grow(knob_row, 1);
    lv_obj_set_flex_flow(knob_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(knob_row, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_bg_opa(knob_row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(knob_row, 0, 0);
    lv_obj_set_style_pad_all(knob_row, 0, 0);

    /* CUTOFF knob */
    s_cutoff_arc = create_knob_with_arc(knob_row, "CUTOFF");
    /* RESO knob */
    s_reso_arc = create_knob_with_arc(knob_row, "RESO");

    /* Value labels row */
    lv_obj_t *val_row = lv_obj_create(filter);
    lv_obj_set_size(val_row, LV_SIZE_CONTENT, 15);
    lv_obj_set_flex_flow(val_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(val_row, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_bg_opa(val_row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(val_row, 0, 0);
    lv_obj_set_style_pad_all(val_row, 0, 0);

    s_cutoff_label = lv_label_create(val_row);
    lv_label_set_text(s_cutoff_label, "CUT 70");
    lv_obj_add_style(s_cutoff_label, &style_synth_value_orange, 0);

    s_reso_label = lv_label_create(val_row);
    lv_label_set_text(s_reso_label, "RES 30");
    lv_obj_add_style(s_reso_label, &style_synth_value_orange, 0);

    /* ═══════════════════════════════════════════
     *  COLUMN 3: OUTPUT Section (fill remaining)
     * ═══════════════════════════════════════════ */
    lv_obj_t *output = lv_obj_create(body);
    lv_obj_set_size(output, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_grow(output, 1);
    lv_obj_set_flex_flow(output, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(output, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_bg_opa(output, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(output, 0, 0);
    lv_obj_set_style_pad_left(output, 12, 0);
    lv_obj_set_style_pad_right(output, 12, 0);
    lv_obj_set_style_pad_top(output, 8, 0);
    lv_obj_set_style_pad_bottom(output, 8, 0);
    lv_obj_set_style_pad_row(output, 4, 0);

    /* "OUTPUT" heading */
    lv_obj_t *out_label = lv_label_create(output);
    lv_label_set_text(out_label, "OUTPUT");
    lv_obj_add_style(out_label, &style_synth_section_label, 0);

    /* Output content row */
    lv_obj_t *out_row = lv_obj_create(output);
    lv_obj_set_size(out_row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_grow(out_row, 1);
    lv_obj_set_flex_flow(out_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(out_row, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_bg_opa(out_row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(out_row, 0, 0);
    lv_obj_set_style_pad_all(out_row, 0, 0);
    lv_obj_set_style_pad_column(out_row, 12, 0);

    /* VOLUME knob */
    s_volume_arc = create_knob_with_arc(out_row, "VOLUME");

    /* Divider dots (vertical line of dots) */
    lv_obj_t *divider = lv_obj_create(out_row);
    lv_obj_set_size(divider, 5, 77);
    lv_obj_set_flex_flow(divider, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(divider, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_bg_opa(divider, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(divider, 0, 0);
    lv_obj_set_style_pad_all(divider, 0, 0);
    lv_obj_set_style_pad_row(divider, 3, 0);

    for (int i = 0; i < 10; i++) {
        lv_obj_t *d = lv_obj_create(divider);
        lv_obj_set_size(d, 5, 5);
        lv_obj_add_style(d, &style_synth_divider_dot, 0);
        if (i == 9) lv_obj_set_flex_grow(d, 1);  /* last fills */
    }

    /* BPM display box */
    lv_obj_t *bpm_box = lv_obj_create(out_row);
    lv_obj_set_size(bpm_box, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_add_style(bpm_box, &style_synth_bpm_box, 0);
    lv_obj_set_flex_flow(bpm_box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(bpm_box, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(bpm_box, 3, 0);

    s_bpm_label = lv_label_create(bpm_box);
    lv_label_set_text(s_bpm_label, "BPM 128");
    lv_obj_add_style(s_bpm_label, &style_synth_bpm_value, 0);

    lv_obj_t *bpm_sub = lv_label_create(bpm_box);
    lv_label_set_text(bpm_sub, "BPM");
    lv_obj_add_style(bpm_sub, &style_synth_bpm_label, 0);

    /* ── Store references for refresh ───────────── */
    /* Arc pointers are already in s_cutoff_arc, s_reso_arc, s_volume_arc */

    return wrap;
}

/* ─────────────────────────────────────────────────
 *  Dynamic Refresh
 * ───────────────────────────────────────────────── */
void ui_synth_panel_refresh(const char *cutoff_val, const char *reso_val,
                            const char *bpm_val, int wave_select,
                            int volume_pct, int cutoff_pct, int reso_pct) {
    /* Waveform button active state */
    for (int i = 0; i < 4; i++) {
        if (s_wave_btns[i] == NULL) continue;
        if (i == wave_select) {
            lv_obj_add_style(s_wave_btns[i], &style_synth_btn_active, 0);
            lv_obj_remove_style(s_wave_btns[i], &style_synth_btn_inactive, 0);
        } else {
            lv_obj_add_style(s_wave_btns[i], &style_synth_btn_inactive, 0);
            lv_obj_remove_style(s_wave_btns[i], &style_synth_btn_active, 0);
        }
    }

    /* Filter value labels */
    if (s_cutoff_label) lv_label_set_text(s_cutoff_label, cutoff_val);
    if (s_reso_label)   lv_label_set_text(s_reso_label, reso_val);

    /* BPM display */
    if (s_bpm_label)    lv_label_set_text(s_bpm_label, bpm_val);

    /* Knob arcs */
    if (s_volume_arc) lv_arc_set_value(s_volume_arc, volume_pct);
    if (s_cutoff_arc) lv_arc_set_value(s_cutoff_arc, cutoff_pct);
    if (s_reso_arc)   lv_arc_set_value(s_reso_arc, reso_pct);
}
