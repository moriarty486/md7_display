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

#define NAME_W   48
#define ROW_H    17
#define COL_W    23
#define GRID_X   (NAME_W + 6)
#define GRID_Y0  15

static lv_obj_t *s_title       = NULL;
static lv_obj_t *s_header_row  = NULL;
static lv_obj_t *s_header_cells[16] = {NULL};
static lv_obj_t *s_rows[LOOPER_VOICES]     = {NULL};
static lv_obj_t *s_name_lbls[LOOPER_VOICES] = {NULL};
static lv_obj_t *s_cells[LOOPER_VOICES][16] = {{NULL}};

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
    lv_obj_set_size(row, LV_PCT(100), ROW_H);
    lv_obj_set_pos(row, 1, y);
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

/* ── Create a colored cell block ── */
static lv_obj_t *make_cell(lv_obj_t *parent, lv_coord_t x, lv_coord_t y,
                           lv_color_t bg)
{
    lv_obj_t *cell = lv_obj_create(parent);
    lv_obj_set_size(cell, COL_W, ROW_H);
    lv_obj_set_pos(cell, x, y);
    lv_obj_set_style_bg_color(cell, bg, 0);
    lv_obj_set_style_bg_opa(cell, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(cell, 1, 0);
    lv_obj_set_style_border_color(cell, lv_color_hex(C_BORDER), 0);
    lv_obj_set_style_pad_all(cell, 0, 0);
    lv_obj_set_style_radius(cell, 0, 0);
    lv_obj_clear_flag(cell, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(cell, LV_SCROLLBAR_MODE_OFF);
    return cell;
}

static void cell_set_color(lv_obj_t *cell, lv_color_t bg)
{
    if (!cell) return;
    lv_obj_set_style_bg_color(cell, bg, 0);
}

/* ── Name label inside row ── */
static lv_obj_t *add_name_label(lv_obj_t *row, const char *text, lv_color_t c)
{
    lv_obj_t *lbl = lv_label_create(row);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_color(lbl, c, 0);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_pos(lbl, 2, 0);
    lv_obj_set_style_pad_all(lbl, 0, 0);
    return lbl;
}

void sequencer_page_create(lv_obj_t *parent)
{
    /* Disable scrollbars on the page itself */
    lv_obj_set_scrollbar_mode(parent, LV_SCROLLBAR_MODE_OFF);

    /* Title */
    s_title = lv_label_create(parent);
    lv_label_set_text(s_title, "Drum EDIT");
    lv_obj_set_style_text_color(s_title, lv_color_hex(0xCCCCCC), 0);
    lv_obj_set_pos(s_title, 2, 0);

    /* Header row */
    s_header_row = make_row(parent, GRID_Y0, lv_color_hex(C_HEADER_BG));
    for (int c = 0; c < 16; c++) {
        lv_coord_t x = (lv_coord_t)(GRID_X + c * COL_W);
        s_header_cells[c] = make_cell(parent, x, GRID_Y0,
                                      lv_color_hex(C_HEADER_BG));
    }
    /* "Step" label inside header row */
    lv_obj_t *hdr_lbl = lv_label_create(s_header_row);
    lv_label_set_text(hdr_lbl, "Step");
    lv_obj_set_style_text_color(hdr_lbl, lv_color_hex(0x88AACC), 0);
    lv_obj_set_style_text_font(hdr_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_pos(hdr_lbl, 2, 0);
    lv_obj_set_style_pad_all(hdr_lbl, 0, 0);

    /* 7 voice rows + 16 colored cells each */
    for (int v = 0; v < LOOPER_VOICES; v++) {
        lv_coord_t y = (lv_coord_t)(GRID_Y0 + ROW_H + v * ROW_H);
        lv_color_t row_bg = (v & 1) ? lv_color_hex(C_EMPTY_ODD)
                                    : lv_color_hex(C_EMPTY_EVEN);
        s_rows[v] = make_row(parent, y, row_bg);
        s_name_lbls[v] = add_name_label(s_rows[v], looper_drum_names[v],
                                        lv_color_hex(C_NAME_NORM));

        for (int c = 0; c < 16; c++) {
            lv_coord_t cx = (lv_coord_t)(GRID_X + c * COL_W);
            lv_color_t cell_bg = (v & 1) ? lv_color_hex(C_EMPTY_ODD)
                                         : lv_color_hex(C_EMPTY_EVEN);
            s_cells[v][c] = make_cell(parent, cx, y, cell_bg);
        }
    }

    /* Title now carries step/BPM info — no separate bottom line */
}

void sequencer_page_refresh(void)
{
    if (!lvgl_port_lock(0)) return;

    uint8_t cur_step = looper_get_cur_step();
    looper_mode_t mode = looper_get_mode();

    /* ── Title with mode + step/BPM ── */
    if (s_title) {
        const char *ms = (mode == LOOPER_MODE_EDIT)  ? "EDIT" :
                         (mode == LOOPER_MODE_PLAY)  ? "PLAY" : "PAUSE";
        lv_color_t mc = (mode == LOOPER_MODE_EDIT)  ? lv_color_hex(0xFFAA00) :
                        (mode == LOOPER_MODE_PLAY)  ? lv_color_hex(0x00FF44) :
                                                      lv_color_hex(0x8888FF);
        char buf[64];
        snprintf(buf, sizeof(buf), "%s  S:%d %s  %dBPM",
                 ms, cur_step,
                 looper_drum_names[looper_get_cur_voice()],
                 looper_get_bpm());
        lv_label_set_text(s_title, buf);
        lv_obj_set_style_text_color(s_title, mc, 0);
    }

    /* ── Header cells ── */
    for (int c = 0; c < 16; c++) {
        if (s_header_cells[c]) {
            bool has = (looper_get_step((uint8_t)c) != 0);
            lv_color_t bg;
            if (c == cur_step)      bg = lv_color_hex(0x00FF88);
            else if (has)           bg = lv_color_hex(0x338844);
            else                    bg = lv_color_hex(C_HEADER_BG);
            cell_set_color(s_header_cells[c], bg);
        }
    }

    /* ── Voice rows + cells ── */
    for (int v = 0; v < LOOPER_VOICES; v++) {
        bool is_sel = (v == looper_get_cur_voice());

        /* Name label */
        if (s_name_lbls[v]) {
            lv_label_set_text(s_name_lbls[v], looper_drum_names[v]);
            lv_obj_set_style_text_color(s_name_lbls[v],
                is_sel ? lv_color_hex(C_NAME_SEL) : lv_color_hex(C_NAME_NORM), 0);
        }

        /* Row bg */
        if (s_rows[v]) {
            lv_color_t bg = is_sel ? lv_color_hex(C_ROW_SEL)
                          : (v & 1) ? lv_color_hex(C_EMPTY_ODD)
                                    : lv_color_hex(C_EMPTY_EVEN);
            lv_obj_set_style_bg_color(s_rows[v], bg, 0);
        }

        /* 16 step cells */
        for (int c = 0; c < 16; c++) {
            if (!s_cells[v][c]) continue;
            bool on = (looper_get_step((uint8_t)c) & (1U << v)) != 0;
            bool is_cur = (c == cur_step);

            lv_color_t bg;
            if (on && is_cur)       bg = lv_color_hex(C_CUR_ACTIVE);
            else if (on)            bg = lv_color_hex(C_ACTIVE);
            else if (is_cur)        bg = lv_color_hex(C_CURRENT_BG);
            else if (is_sel)        bg = lv_color_hex(C_ROW_SEL);
            else if (v & 1)         bg = lv_color_hex(C_EMPTY_ODD);
            else                    bg = lv_color_hex(C_EMPTY_EVEN);

            cell_set_color(s_cells[v][c], bg);
        }
    }

    lvgl_port_unlock();
}
