/*
 * ui_sequencer_mode.c — 4-track sequencer page (428x142)
 *
 * Layout:
 *   y 0-17   header — SEQUENCER, transport chip, M0 chip, BPM/TS/mode
 *   y 19-123 four track rows (26 px each):
 *              [T#] [type / patch / octave]  [16-cell loop grid]
 *              [LOOP n BARS / m ST]
 *   y 126    legend line
 *
 * The loop grid is one cell per slice of the track's loop (a cell can
 * span several steps for long loops).  Cells light with the track's
 * colour when the slice holds events; while REC is active the selected
 * track's recorded cells turn RED.  The current head sits under a
 * white (rolling) / ice (stopped) border.
 *
 * One popup panel is reused by all three popups (2x AUX1 = FX,
 * 2x AUX2 = track settings, 2x AUX3 = master settings): M0 picks the
 * item, M1 changes the value.
 */
#include "ui_sequencer_mode.h"
#include "modes/mode_sequencer.h"
#include "esp_lvgl_port.h"
#include <stdio.h>
#include <string.h>
#include <stdbool.h>

static volatile bool s_refresh_requested = false;

void seq_page_refresh_locked(void);   /* defined below */

void seq_page_request_refresh(void) { s_refresh_requested = true; }

void seq_page_process_deferred(void)
{
    if (!s_refresh_requested) return;
    /* Try-lock: on failure keep the request pending and retry next tick —
     * this is what keeps the playhead glitch-free at speed. */
    if (!lvgl_port_lock(0)) return;
    s_refresh_requested = false;
    seq_page_refresh_locked();
    lvgl_port_unlock();
}

/* ── Colors ── */
#define C_BG          0x0A0A0E
#define C_TITLE       0x00FFCC
#define C_CHIP_BG     0x141B2A
#define C_PLAY        0x00FF44
#define C_REC         0xFF3333
#define C_GRAY        0x7A7F8C
#define C_DIM         0x42506A
#define C_WHITE       0xF2F5F7
#define C_NOTE_COL    0x00FFCC
#define C_SMPL_COL    0xFFAA00
#define C_SMPL_DIM    0x7A5600
#define C_CELL_EMPTY  0x101720
#define C_CELL_BORDER 0x223040
#define C_CELL_L1     0x0B5A4A
#define C_CELL_L2     0x0AA07F
#define C_SEL_BORDER  0xFFFFFF
#define C_ICE         0x55CCFF
#define C_PANEL_BG    0x0D1420
#define C_PANEL_BRD   0x2A3A55

/* ── Geometry ── */
#define ROW_Y0     19
#define ROW_H      26
#define GRID_X     150
#define GRID_CELLS 16
#define CELL_W     16
#define CELL_H     22
#define CELL_Y_OFF 2

/* ── Widgets ── */
static lv_obj_t *s_play_chip;
static lv_obj_t *s_play_lbl;
static lv_obj_t *s_m0_chip;
static lv_obj_t *s_m0_lbl;
static lv_obj_t *s_master_lbl;

static lv_obj_t *s_row_chip[SEQ_TRACKS];
static lv_obj_t *s_row_info[SEQ_TRACKS];
static lv_obj_t *s_row_loop[SEQ_TRACKS];
static lv_obj_t *s_cell[SEQ_TRACKS][GRID_CELLS];

/* Single popup panel — rows are reused by every popup (the LVGL pool is
 * too tight for three separate panel trees). */
static lv_obj_t *s_pop_panel;
static lv_obj_t *s_pop_title;
static lv_obj_t *s_pop_name[6];
static lv_obj_t *s_pop_value[6];
static lv_obj_t *s_pop_hint;

/* Repaint caches */
static char s_t_play[8]     = "";
static char s_t_m0[24]      = "";
static char s_t_master[40]  = "";
static char s_t_info[SEQ_TRACKS][48] = {""};
static char s_t_loop[SEQ_TRACKS][40] = {""};
static char s_t_pop_title[32] = "";
static char s_t_pop_name[6][16] = {""};
static char s_t_pop_value[6][40] = {""};
static char s_t_pop_hint[48] = "";
static uint32_t s_cell_cache[SEQ_TRACKS][GRID_CELLS];
static uint8_t s_c_play = 0xFF;
static uint8_t s_c_m0 = 0xFF;
static uint8_t s_sel_row_cache[SEQ_TRACKS] = {0xFF, 0xFF, 0xFF, 0xFF};
static uint8_t s_sel_popup_cache = 0;

/* ── Helpers ── */

static void label_set(lv_obj_t *lbl, char *cache, size_t cache_sz, const char *text)
{
    if (strncmp(cache, text, cache_sz) == 0) return;
    snprintf(cache, cache_sz, "%s", text);
    lv_label_set_text(lbl, cache);
}

static lv_obj_t *make_chip(lv_obj_t *parent, lv_coord_t x, lv_coord_t y,
                           lv_coord_t w, lv_coord_t h)
{
    lv_obj_t *chip = lv_obj_create(parent);
    lv_obj_set_size(chip, w, h);
    lv_obj_set_pos(chip, x, y);
    lv_obj_set_style_bg_color(chip, lv_color_hex(C_CHIP_BG), 0);
    lv_obj_set_style_bg_opa(chip, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(chip, 1, 0);
    lv_obj_set_style_border_color(chip, lv_color_hex(C_GRAY), 0);
    lv_obj_set_style_radius(chip, 4, 0);
    lv_obj_set_style_pad_all(chip, 0, 0);
    lv_obj_clear_flag(chip, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(chip, LV_SCROLLBAR_MODE_OFF);
    return chip;
}

static lv_obj_t *make_label(lv_obj_t *parent, lv_coord_t x, lv_coord_t y,
                            uint32_t color, const char *text)
{
    lv_obj_t *lbl = lv_label_create(parent);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_color(lbl, lv_color_hex(color), 0);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_pos(lbl, x, y);
    return lbl;
}

/* ═══════════════════════════════════════════════
 *  Page construction
 * ═══════════════════════════════════════════════ */

void sequencer_mode_page_create(lv_obj_t *parent)
{
    lv_obj_set_scrollbar_mode(parent, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_bg_color(parent, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(parent, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(parent, 0, 0);

    /* ── Header ── */
    make_label(parent, 5, 3, C_TITLE, "SEQUENCER");

    s_play_chip = make_chip(parent, 84, 1, 66, 16);
    s_play_lbl  = make_label(s_play_chip, 14, 0, C_GRAY, "STOP");

    s_m0_chip = make_chip(parent, 154, 1, 92, 16);
    s_m0_lbl  = make_label(s_m0_chip, 4, 0, C_GRAY, "M0: T1");

    s_master_lbl = make_label(parent, 252, 3, C_GRAY, "120 BPM  4/4  QNT");

    /* ── Track rows ── */
    for (int t = 0; t < SEQ_TRACKS; t++) {
        lv_coord_t y = ROW_Y0 + t * ROW_H;

        s_row_chip[t] = make_chip(parent, 4, y, 20, 20);
        char nbuf[4];
        snprintf(nbuf, sizeof(nbuf), "T%d", t + 1);
        make_label(s_row_chip[t], 3, 2, C_WHITE, nbuf);

        s_row_info[t] = make_label(parent, 28, y, C_GRAY, "");
        s_row_loop[t] = make_label(parent, 28, y + 12, C_DIM, "");

        for (int c = 0; c < GRID_CELLS; c++) {
            lv_obj_t *cell = lv_obj_create(parent);
            lv_obj_set_size(cell, CELL_W - 1, CELL_H);
            lv_obj_set_pos(cell, GRID_X + c * CELL_W, y + CELL_Y_OFF);
            lv_obj_set_style_bg_color(cell, lv_color_hex(C_CELL_EMPTY), 0);
            lv_obj_set_style_bg_opa(cell, LV_OPA_COVER, 0);
            lv_obj_set_style_border_width(cell, 1, 0);
            lv_obj_set_style_border_color(cell, lv_color_hex(C_CELL_BORDER), 0);
            lv_obj_set_style_radius(cell, 3, 0);
            lv_obj_set_style_pad_all(cell, 0, 0);
            lv_obj_clear_flag(cell, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_set_scrollbar_mode(cell, LV_SCROLLBAR_MODE_OFF);
            s_cell[t][c] = cell;
            s_cell_cache[t][c] = 0xFFFFFFFF;
        }
    }

    /* ── Legend ── */
    lv_obj_t *hint = make_label(parent, 6, 126, C_GRAY,
        "M0 TRACK/FX  M1 HEAD  AUX2 PLAY/STOP  AUX3 REC  "
        "2x AUX1/2/3 FX/TRK/MASTER");
    lv_obj_set_width(hint, 420);
    lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_CENTER, 0);

    /* ── Popup (created last → on top) ── */
    lv_obj_t *p = lv_obj_create(parent);
    lv_obj_set_size(p, 352, 118);
    lv_obj_set_pos(p, 38, 12);
    lv_obj_set_style_bg_color(p, lv_color_hex(C_PANEL_BG), 0);
    lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(p, 2, 0);
    lv_obj_set_style_border_color(p, lv_color_hex(C_PANEL_BRD), 0);
    lv_obj_set_style_radius(p, 8, 0);
    lv_obj_set_style_pad_all(p, 0, 0);
    lv_obj_clear_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(p, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(p, LV_OBJ_FLAG_HIDDEN);

    s_pop_panel = p;
    s_pop_title = make_label(p, 8, 2, C_TITLE, "");
    for (int i = 0; i < 6; i++) {
        s_pop_name[i]  = make_label(p, 14, 20 + i * 13, C_GRAY, "");
        s_pop_value[i] = make_label(p, 120, 20 + i * 13, C_WHITE, "");
    }
    s_pop_hint = make_label(p, 8, 100, C_DIM, "");

    seq_page_request_refresh();
}

/* ═══════════════════════════════════════════════
 *  Popup rendering
 * ═══════════════════════════════════════════════ */

static void popup_row_show(int row, const char *name, const char *value,
                           bool selected)
{
    if (selected) {
        char sel[24];
        snprintf(sel, sizeof(sel), "> %s", name);
        label_set(s_pop_name[row], s_t_pop_name[row],
                  sizeof(s_t_pop_name[row]), sel);
    } else {
        label_set(s_pop_name[row], s_t_pop_name[row],
                  sizeof(s_t_pop_name[row]), name);
    }
    label_set(s_pop_value[row], s_t_pop_value[row],
              sizeof(s_t_pop_value[row]), value);
    lv_obj_set_style_text_color(s_pop_name[row],
        lv_color_hex(selected ? C_TITLE : C_GRAY), 0);
    lv_obj_set_style_text_color(s_pop_value[row],
        lv_color_hex(selected ? C_WHITE : C_GRAY), 0);
}

static void popup_hide_row(int row)
{
    lv_obj_add_flag(s_pop_name[row], LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_pop_value[row], LV_OBJ_FLAG_HIDDEN);
}

static void popup_row_active(int row)
{
    lv_obj_remove_flag(s_pop_name[row], LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_pop_value[row], LV_OBJ_FLAG_HIDDEN);
}

static void refresh_popups(void)
{
    seq_popup_t pop = seq_get_popup();
    uint8_t item = seq_get_popup_item();

    if (pop == SEQ_POPUP_NONE) {
        if (s_sel_popup_cache != 0) {
            lv_obj_add_flag(s_pop_panel, LV_OBJ_FLAG_HIDDEN);
            s_sel_popup_cache = 0;
        }
        return;
    }
    lv_obj_remove_flag(s_pop_panel, LV_OBJ_FLAG_HIDDEN);
    if (s_sel_popup_cache != (uint8_t)pop) lv_obj_move_foreground(s_pop_panel);
    s_sel_popup_cache = (uint8_t)pop;

    uint8_t t = seq_get_selected_track();
    bool notes = (seq_get_track_type(t) == 0 /* SEQ_TRACK_NOTES */);
    char val[40];

    if (pop == SEQ_POPUP_FX) {
        char title[32];
        snprintf(title, sizeof(title), "FX - TRACK %u (%s)", t + 1,
                 notes ? "NOTES" : "SAMPLER");
        label_set(s_pop_title, s_t_pop_title, sizeof(s_t_pop_title), title);
        for (int i = 0; i < SEQ_FX_COUNT; i++) {
            if (i == SEQ_FX_PITCH)
                snprintf(val, sizeof(val), "%+d ST", seq_get_fx_pitch_semi(t));
            else
                snprintf(val, sizeof(val), "%u",
                         (unsigned)seq_get_fx_value(t, i));
            popup_row_active(i);
            popup_row_show(i, seq_fx_name(i), val, i == item);
        }
        label_set(s_pop_hint, s_t_pop_hint, sizeof(s_t_pop_hint),
                  notes ? "M0: FX type  M1: value  2x AUX1 closes"
                        : "FX applies to NOTES tracks  2x AUX1 closes");
    } else if (pop == SEQ_POPUP_TRACK) {
        char title[32];
        snprintf(title, sizeof(title), "TRACK %u", t + 1);
        label_set(s_pop_title, s_t_pop_title, sizeof(s_t_pop_title), title);
        int row = 0;
        popup_row_active(row);
        snprintf(val, sizeof(val), "%s", notes ? "NOTES" : "SAMPLER");
        popup_row_show(row++, "TYPE", val, item == 0);
        popup_row_active(row);
        snprintf(val, sizeof(val), "%u", (unsigned)seq_get_track_bars(t));
        popup_row_show(row++, "LOOP BARS", val, item == 1);
        if (notes) {
            popup_row_active(row);
            snprintf(val, sizeof(val), "%u",
                     (unsigned)seq_get_track_patch(t));
            popup_row_show(row++, "PATCH #", val, item == 2);
            popup_row_active(row);
            snprintf(val, sizeof(val), "%+d", (int)seq_get_track_octave(t));
            popup_row_show(row++, "OCTAVE", val, item == 3);
        } else {
            popup_row_active(row);
            int8_t ak = seq_get_assign_key();
            if (ak >= 0) {
                char snd[24], keyname[8];
                static const char *pc[12] = {"C","C#","D","D#","E","F",
                                             "F#","G","G#","A","A#","B"};
                seq_get_key_sound_name(t, (uint8_t)ak, snd, sizeof(snd));
                snprintf(keyname, sizeof(keyname), "%s%d",
                         pc[ak % 12], 4 + ak / 12);
                snprintf(val, sizeof(val), "%s: %s", keyname, snd);
            } else {
                snprintf(val, sizeof(val), "press a key");
            }
            popup_row_show(row++, "KEYS", val, item == 2);
        }
        for (; row < 6; row++) popup_hide_row(row);
        label_set(s_pop_hint, s_t_pop_hint, sizeof(s_t_pop_hint),
                  notes ? "M0: item  M1: value  2x AUX2 closes"
                        : "KEYS: press a key, M1 scrolls sounds");
    } else if (pop == SEQ_POPUP_MASTER) {
        label_set(s_pop_title, s_t_pop_title, sizeof(s_t_pop_title),
                  "MASTER SETTINGS");
        char ts[8];
        snprintf(val, sizeof(val), "%u", (unsigned)seq_get_bpm());
        popup_row_show(0, "BPM (50-180)", val, item == 0);
        seq_get_ts_str(ts, sizeof(ts));
        popup_row_show(1, "TIME SIGNATURE", ts, item == 1);
        snprintf(val, sizeof(val), "%s",
                 seq_sampling_is_free() ? "FREE PLAY" : "QUANTIZED");
        popup_row_show(2, "SAMPLING", val, item == 2);
        for (int row = 3; row < 6; row++) popup_hide_row(row);
        label_set(s_pop_hint, s_t_pop_hint, sizeof(s_t_pop_hint),
                  "M0: item  M1: value  2x AUX3 closes");
    }
}

/* ═══════════════════════════════════════════════
 *  Refresh (LVGL lock held by caller)
 * ═══════════════════════════════════════════════ */

void seq_page_refresh_locked(void)
{
    seq_transport_t tr = seq_get_transport();
    uint8_t sel = seq_get_selected_track();

    /* ── Transport chip ── */
    const char *ptxt = (tr == SEQ_TRANSPORT_REC) ? "REC" :
                       (tr == SEQ_TRANSPORT_PLAY) ? "PLAY" : "STOP";
    uint8_t pcol = (tr == SEQ_TRANSPORT_REC) ? C_REC :
                   (tr == SEQ_TRANSPORT_PLAY) ? C_PLAY : C_GRAY;
    label_set(s_play_lbl, s_t_play, sizeof(s_t_play), ptxt);
    if (pcol != s_c_play) {
        s_c_play = pcol;
        lv_obj_set_style_border_color(s_play_chip, lv_color_hex(pcol), 0);
        lv_obj_set_style_text_color(s_play_lbl, lv_color_hex(pcol), 0);
    }

    /* ── M0 chip ── */
    char m0[24];
    if (seq_m0_in_fx_zone())
        snprintf(m0, sizeof(m0), "M0: FX %s", seq_fx_name(seq_get_selected_fx()));
    else
        snprintf(m0, sizeof(m0), "M0: TRACK %u", sel + 1);
    label_set(s_m0_lbl, s_t_m0, sizeof(s_t_m0), m0);
    uint8_t mcol = seq_m0_in_fx_zone() ? C_SMPL_COL : C_TITLE;
    if (mcol != s_c_m0) {
        s_c_m0 = mcol;
        lv_obj_set_style_border_color(s_m0_chip, lv_color_hex(mcol), 0);
        lv_obj_set_style_text_color(s_m0_lbl, lv_color_hex(mcol), 0);
    }

    /* ── Master line ── */
    char tsbuf[8], mast[40];
    seq_get_ts_str(tsbuf, sizeof(tsbuf));
    snprintf(mast, sizeof(mast), "%u BPM  %s  %s", (unsigned)seq_get_bpm(),
             tsbuf, seq_sampling_is_free() ? "FREE" : "QNT");
    label_set(s_master_lbl, s_t_master, sizeof(s_t_master), mast);

    /* ── Track rows ── */
    for (int t = 0; t < SEQ_TRACKS; t++) {
        bool notes = (seq_get_track_type(t) == 0);
        uint32_t tcol = notes ? C_NOTE_COL : C_SMPL_COL;

        uint8_t row_sel = (t == sel) ? 1 : 0;
        if (s_sel_row_cache[t] != row_sel) {
            s_sel_row_cache[t] = row_sel;
            lv_obj_set_style_border_color(s_row_chip[t],
                lv_color_hex(row_sel ? C_SEL_BORDER : C_GRAY), 0);
            lv_obj_set_style_border_width(s_row_chip[t], row_sel ? 2 : 1, 0);
        }

        char info[48], loopbuf[40];
        uint16_t loop = seq_get_track_loop_steps((uint8_t)t);
        if (notes) {
            snprintf(info, sizeof(info), "NOTES P%u OCT%+d",
                     (unsigned)seq_get_track_patch((uint8_t)t),
                     (int)seq_get_track_octave((uint8_t)t));
        } else {
            snprintf(info, sizeof(info), "SAMPLER");
        }
        snprintf(loopbuf, sizeof(loopbuf), "LOOP %u BARS / %u ST",
                 (unsigned)seq_get_track_bars((uint8_t)t), (unsigned)loop);
        label_set(s_row_info[t], s_t_info[t], sizeof(s_t_info[t]), info);
        lv_obj_set_style_text_color(s_row_info[t], lv_color_hex(tcol), 0);
        label_set(s_row_loop[t], s_t_loop[t], sizeof(s_t_loop[t]), loopbuf);

        /* Loop grid — 16 cells over the track's loop. */
        uint16_t head = seq_get_track_head((uint8_t)t);
        if (loop == 0) loop = 1;
        int head_cell = (int)(((uint32_t)head * GRID_CELLS) / loop);
        if (head_cell >= GRID_CELLS) head_cell = GRID_CELLS - 1;

        for (int c = 0; c < GRID_CELLS; c++) {
            uint16_t s0 = (uint16_t)(((uint32_t)c * loop) / GRID_CELLS);
            uint16_t s1 = (uint16_t)(((uint32_t)(c + 1) * loop) / GRID_CELLS);
            if (s1 <= s0) s1 = s0 + 1;
            uint8_t act = 0;
            bool red = false;
            for (uint16_t s = s0; s < s1 && s < loop; s++) {
                uint8_t a = seq_track_step_activity((uint8_t)t, s);
                if (a > act) act = a;
                if (seq_track_step_red((uint8_t)t, s)) red = true;
            }
            uint32_t col;
            if (red) {
                col = C_REC;
            } else if (act == 0) {
                col = C_CELL_EMPTY;
            } else if (notes) {
                col = (act >= 2) ? C_CELL_L2 : C_CELL_L1;
            } else {
                col = (act >= 2) ? C_SMPL_COL : C_SMPL_DIM;
            }
            if (s_cell_cache[t][c] != col) {
                s_cell_cache[t][c] = col;
                lv_obj_set_style_bg_color(s_cell[t][c], lv_color_hex(col), 0);
            }
            /* Head marker: white while rolling, ice when stopped. */
            if (c == head_cell) {
                lv_obj_set_style_border_color(s_cell[t][c],
                    lv_color_hex(tr == SEQ_TRANSPORT_STOP ? C_ICE : C_SEL_BORDER), 0);
                lv_obj_set_style_border_width(s_cell[t][c], 2, 0);
            } else if (lv_obj_get_style_border_width(s_cell[t][c], 0) != 1) {
                lv_obj_set_style_border_color(s_cell[t][c],
                                              lv_color_hex(C_CELL_BORDER), 0);
                lv_obj_set_style_border_width(s_cell[t][c], 1, 0);
            }
        }
    }

    refresh_popups();
}
