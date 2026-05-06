/*
 * ui_styles.h — LVGL Styles & Theme Constants
 */
#pragma once
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ── Color Palette ─────────────────────────────── */
#define COLOR_BG            lv_color_hex(0x1A1A2E)
#define COLOR_SURFACE       lv_color_hex(0x16213E)
#define COLOR_PRIMARY       lv_color_hex(0x0F3460)
#define COLOR_ACCENT        lv_color_hex(0xE94560)
#define COLOR_ACCENT_SEC    lv_color_hex(0x53D8FB)
#define COLOR_TEXT          lv_color_hex(0xEAEAEA)
#define COLOR_TEXT_DIM      lv_color_hex(0x888888)
#define COLOR_SUCCESS       lv_color_hex(0x2ECC71)
#define COLOR_WARNING       lv_color_hex(0xF39C12)
#define COLOR_DANGER        lv_color_hex(0xE74C3C)
#define COLOR_MOTOR_0       lv_color_hex(0x53D8FB)
#define COLOR_MOTOR_1       lv_color_hex(0xE94560)

/* ── Font Sizes (px) ───────────────────────────── */
#define FONT_SMALL  14
#define FONT_NORMAL 18
#define FONT_LARGE  24
#define FONT_HEADER 28
#define FONT_TITLE  36

/* ── Spacing Constants ─────────────────────────── */
#define PAD_XS  2
#define PAD_SM  4
#define PAD_MD  8
#define PAD_LG  12
#define PAD_XL  16

/* ── Style Initialization ──────────────────────── */
void ui_styles_init(void);

/* ── Shared Style Objects ──────────────────────── */
extern lv_style_t style_bg;
extern lv_style_t style_surface;
extern lv_style_t style_header_label;
extern lv_style_t style_value_label;
extern lv_style_t style_btn_primary;
extern lv_style_t style_btn_danger;
extern lv_style_t style_knob_indicator;
extern lv_style_t style_slider_accent;
extern lv_style_t style_status_good;
extern lv_style_t style_status_warn;
extern lv_style_t style_status_bad;

#ifdef __cplusplus
}
#endif