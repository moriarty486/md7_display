/*
 * ui_sequencer.c — Drum Sequencer LVGL page (16-step × 7-voice, 3-mode)
 *
 * Visual grid with colored block cells (no text for status):
 *   Green block  = note active
 *   Dark block   = empty
 *   Bright green = active + current step
 */
#include "ui_sequencer.h"
#include "modes/mode_looper.h"
#include "lvgl.h"
#include "esp_lvgl_port.h"
#include <stdio.h>
#include <stdbool.h>

static volatile bool s_refresh_requested = false;
static uint8_t s_prev_step = 0xFF;
static uint8_t s_prev_voice = 0xFF;

void sequencer_request_refresh(void) { s_refresh_requested = true; }

void sequencer_process_deferred(void)
{
    if (!s_refresh_requested) return;
    if (looper_get_cur_step() == s_prev_step && looper_get_cur_voice() == s_prev_voice) {
        s_refresh_requested = false;
        return;
    }
    /* ── Refresh timer callback — runs from LVGL timer (Core 1) ── */
    s_refresh_requested = false;
    sequencer_page_refresh();
}

#define NAME_W   48
#define ROW_H    17
#define COL_W    23
#define GRID_X   (NAME_W + 6)
#define GRID_Y0  14

static lv_obj_t *s_title       = NULL;
static lv_obj_t *s_title_right = NULL;  /* fixed "Drum Looper" label */
static lv_obj_t *s_status_lbl  = NULL;  /* [PLAY] / [PAUSE] */
static lv_obj_t *s_step_lbl    = NULL;  /* Step:1/16 */
static lv_obj_t *s_bpm_val_lbl  = NULL;  /* "120" */
static lv_obj_t *s_bpm_unit_lbl = NULL;  /* "BPM" */
static lv_obj_t *s_rows[LOOPER_VOICES]     = {NULL};
static lv_obj_t *s_name_lbls[LOOPER_VOICES] = {NULL};
static lv_obj_t *s_cells[LOOPER_VOICES][16] = {{NULL}};

/* ── Private style per cell — colour mutated in-place, invalidation batched ── */
static lv_style_t s_cell_styles[LOOPER_VOICES][16];

static void cell_set_color(int v, int c, uint32_t hex)
{
    lv_style_set_bg_color(&s_cell_styles[v][c], lv_color_hex((int)hex));
}

/* ── Color palette ── */
#define C_EMPTY_ODD   0x141820
#define C_EMPTY_EVEN  0x1A1E28
#define C_ACTIVE      0x22AA44
#define C_CURRENT_BG  0x1E3A2E
#define C_CUR_ACTIVE  0x00FF44
#define C_HEADER_BG   0x1E2A3A
#define C_HEADER_CUR  0x00FF88
#define C_ROW_SEL     0x283038
#define C_BORDER      0x334455
#define C_NAME_SEL    0xFFDD44
#define C_NAME_NORM   0xCCCCCC

/* ── Make a row container ── */
static lv_obj_t *make_row(lv_obj_t *parent, lv_coord_t y, lv_color_t bg)
{
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_set_size(row, (lv_coord_t)(GRID_X + 16 * COL_W), ROW_H);
    lv_obj_set_pos(row, 0, y);
    lv_obj_set_style_bg_color(row, bg, 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(row, 1, 0);
    lv_obj_set_style_border_color(row, lv_color_hex(C_BORDER), 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_style_radius(row, 0, 0);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(row, LV_SCROLLBAR_MODE_OFF);
    return row;
}

/* ── Create a cell with private style ── */
static lv_obj_t *make_cell(lv_obj_t *parent, lv_coord_t x, lv_coord_t y,
                           lv_coord_t h, int v, int c)
{
    lv_obj_t *cell = lv_obj_create(parent);
    lv_obj_set_size(cell, COL_W, h);
    lv_obj_set_pos(cell, x, y);
    lv_obj_set_style_bg_opa(cell, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(cell, 1, 0);
    lv_obj_set_style_border_color(cell, lv_color_hex(C_BORDER), 0);
    lv_obj_set_style_pad_all(cell, 0, 0);
    lv_obj_set_style_radius(cell, 0, 0);
    lv_obj_clear_flag(cell, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(cell, LV_SCROLLBAR_MODE_OFF);
    /* Private style — colour mutated in-place, no remove/add */
    lv_style_init(&s_cell_styles[v][c]);
    lv_style_set_bg_color(&s_cell_styles[v][c], lv_color_hex((v&1)?C_EMPTY_ODD:C_EMPTY_EVEN));
    lv_style_set_bg_opa(&s_cell_styles[v][c], LV_OPA_COVER);
    lv_obj_add_style(cell, &s_cell_styles[v][c], 0);
    return cell;
}

/* ── Name label inside row ── */
static lv_obj_t *add_name_label(lv_obj_t *row, const char *text, lv_color_t c)
{
    lv_obj_t *lbl = lv_label_create(row);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_color(lbl, c, 0);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_pos(lbl, 1, 0);
    lv_obj_set_style_pad_all(lbl, 0, 0);
    return lbl;
}

void sequencer_page_create(lv_obj_t *parent)
{
    lv_obj_set_scrollbar_mode(parent, LV_SCROLLBAR_MODE_OFF);

    s_title_right = lv_label_create(parent);
    lv_label_set_text(s_title_right, "Drum Looper");
    lv_obj_set_style_text_color(s_title_right, lv_color_hex(0x00FFCC), 0);
    lv_obj_set_style_text_font(s_title_right, &lv_font_montserrat_14, 0);
    lv_obj_set_pos(s_title_right, 1, -3);

    s_bpm_val_lbl = lv_label_create(parent);
    lv_label_set_text(s_bpm_val_lbl, "120");
    lv_obj_set_style_text_color(s_bpm_val_lbl, lv_color_hex(0xCCCCCC), 0);
    lv_obj_set_style_text_font(s_bpm_val_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_align(s_bpm_val_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(s_bpm_val_lbl, 36);
    lv_obj_set_pos(s_bpm_val_lbl, 232, -3);

    s_bpm_unit_lbl = lv_label_create(parent);
    lv_label_set_text(s_bpm_unit_lbl, "BPM");
    lv_obj_set_style_text_color(s_bpm_unit_lbl, lv_color_hex(0xCCCCCC), 0);
    lv_obj_set_style_text_font(s_bpm_unit_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_pos(s_bpm_unit_lbl, 265, -3);

    s_step_lbl = lv_label_create(parent);
    lv_label_set_text(s_step_lbl, "Step 1");
    lv_obj_set_style_text_color(s_step_lbl, lv_color_hex(0xCCCCCC), 0);
    lv_obj_set_style_text_font(s_step_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_align(s_step_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(s_step_lbl, 20);   /* fixed width → no shift */
    lv_obj_set_pos(s_step_lbl, 308, -3);

    s_status_lbl = lv_label_create(parent);
    lv_label_set_text(s_status_lbl, "PAUSE");
    lv_obj_set_style_text_color(s_status_lbl, lv_color_hex(0xFF3333), 0);
    lv_obj_set_style_text_font(s_status_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_align(s_status_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(s_status_lbl, 70);   /* fixed width → no shift */
    lv_obj_set_pos(s_status_lbl, 341, -3);



    for (int v = 0; v < LOOPER_VOICES; v++) {
        lv_coord_t y = (lv_coord_t)(GRID_Y0 + v * ROW_H);
        lv_color_t row_bg = lv_color_hex((v & 1) ? C_EMPTY_ODD : C_EMPTY_EVEN);
        s_rows[v] = make_row(parent, y, row_bg);
        s_name_lbls[v] = add_name_label(s_rows[v], looper_drum_names[v],
                                        lv_color_hex(C_NAME_NORM));
        for (int c = 0; c < 16; c++) {
            s_cells[v][c] = make_cell(parent, (lv_coord_t)(GRID_X + c * COL_W), y, ROW_H, v, c);
        }
    }

    lv_coord_t line_h = (lv_coord_t)(LOOPER_VOICES * ROW_H);
    for (int g = 1; g < 4; g++) {
        lv_obj_t *vl = lv_obj_create(parent);
        lv_obj_set_size(vl, 1, line_h);
        lv_obj_set_pos(vl, (lv_coord_t)(GRID_X + g * 4 * COL_W - 1), GRID_Y0);
        lv_obj_set_style_bg_color(vl, lv_color_hex(0xCCCCCC), 0);
        lv_obj_set_style_bg_opa(vl, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(vl, 0, 0);
        lv_obj_set_style_pad_all(vl, 0, 0);
        lv_obj_set_style_radius(vl, 0, 0);
    }
}

static int cell_color_hex(int v, int c, uint8_t cur_step, uint8_t cur_voice)
{
    extern uint8_t looper_get_step(uint8_t step);
    bool on = (looper_get_step((uint8_t)c) & (1U << v)) != 0;
    if (on && c == cur_step) return C_CUR_ACTIVE;
    if (on)                  return C_ACTIVE;
    if (c == cur_step)       return C_CURRENT_BG;
    if (v == cur_voice)      return C_ROW_SEL;
    return (v & 1) ? C_EMPTY_ODD : C_EMPTY_EVEN;
}

static void update_column(int col, uint8_t cur_step, uint8_t cur_voice)
{
    if (col >= 16) return;
    for (int v = 0; v < LOOPER_VOICES; v++) {
        cell_set_color(v, col, (uint32_t)cell_color_hex(v, col, cur_step, cur_voice));
        lv_obj_invalidate(s_cells[v][col]);
    }
}

void sequencer_page_refresh(void)
{
    /* Try-lock: if LVGL is busy rendering, skip this refresh — retry next tick.
     * All callers (timer, button dispatch, mode switch, note handlers) are safe. */
    if (!lvgl_port_lock(0)) return;

    uint8_t cur_step  = looper_get_cur_step();
    uint8_t cur_voice = looper_get_cur_voice();
    looper_mode_t mode = looper_get_mode();

    /* Status + Step + BPM — 3 fixed labels, no shifting */
    if (s_status_lbl) {
        static looper_mode_t lm = 0xFF;
        if (mode != lm) {
            lm = mode;
            const char *ms = (mode == LOOPER_MODE_PLAY) ? "PLAY" : "PAUSE";
            lv_label_set_text(s_status_lbl, ms);
            lv_obj_set_style_text_color(s_status_lbl,
                lv_color_hex((mode == LOOPER_MODE_PLAY) ? 0x00FF44 : 0xFF3333), 0);
        }
    }
    if (s_step_lbl) {
        static uint8_t ls = 0xFF;
        if (cur_step != ls) {
            ls = cur_step;
            char buf[16]; snprintf(buf, sizeof(buf), "%d", cur_step + 1);
            lv_label_set_text(s_step_lbl, buf);
        }
    }
    if (s_bpm_val_lbl) {
        static uint16_t lb = 0;
        uint16_t bpm = looper_get_bpm();
        if (bpm != lb) {
            lb = bpm;
            char buf[8]; snprintf(buf, sizeof(buf), "%d", bpm);
            lv_label_set_text(s_bpm_val_lbl, buf);
        }
    }

    /* Voice rows — update all on entry (s_prev_voice == 0xFF) or on voice change */
    if (cur_voice != s_prev_voice) {
        for (int v = 0; v < LOOPER_VOICES; v++) {
            if (s_name_lbls[v]) {
                lv_label_set_text(s_name_lbls[v], looper_drum_names[v]);
                lv_obj_set_style_text_color(s_name_lbls[v],
                    lv_color_hex((v==cur_voice)?C_NAME_SEL:C_NAME_NORM), 0);
            }
            if (s_rows[v]) lv_obj_set_style_bg_color(s_rows[v],
                lv_color_hex((v==cur_voice)?C_ROW_SEL:((v&1)?C_EMPTY_ODD:C_EMPTY_EVEN)), 0);
        }
        s_prev_voice = cur_voice;
    }

    /* Columns — full paint on first call (s_prev_step == 0xFF), incremental otherwise */
    if (s_prev_step == 0xFF) {
        /* First paint: colour all 16 columns with current pattern state */
        for (int c = 0; c < 16; c++) {
            update_column(c, cur_step, cur_voice);
        }
        s_prev_step = cur_step;
    } else {
        /* Incremental — only 2 changed columns, not all 112 cells */
        if (cur_step != s_prev_step) {
            update_column(s_prev_step, cur_step, cur_voice);
            s_prev_step = cur_step;
        }
        update_column(cur_step, cur_step, cur_voice);
    }

    lvgl_port_unlock();

    /* Wake LVGL task immediately — it sleeps up to 500ms when idle.
     * Without this, dirty cells wait until the next periodic wake. */
    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);

    extern void led_refresh(void);
    led_refresh();
}

/* ── Called when the sequencer page is shown — forces a full grid repaint ── */
void sequencer_page_enter(void)
{
    /* Reset sentinels so next refresh paints everything from scratch */
    s_prev_step  = 0xFF;
    s_prev_voice = 0xFF;
    sequencer_page_refresh();
}
