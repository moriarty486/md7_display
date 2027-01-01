/*
 * ui_drum_looper.c — Drum Sequencer LVGL page (16-step × 7-voice, 3-mode)
 *
 * Visual grid with colored block cells (no text for status):
 *   Green block  = note active
 *   Dark block   = empty
 *   Bright green = active + current step
 */
#include "ui_drum_looper.h"
#include "modes/mode_drum_looper.h"
#include "lvgl.h"
#include "esp_lvgl_port.h"
#include "esp_log.h"
#include "hw/lcd_nv3007.h"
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
    /* Paint the changed step.  If LVGL is busy (try-lock failed), keep the
     * request pending and retry next tick — clearing the flag before the
     * paint is what made the step highlight skip at high BPM. */
    if (!sequencer_page_refresh()) return;
    s_refresh_requested = false;
}

#define NAME_W   54
#define ROW_H    17
#define COL_W    23
#define GRID_X   (NAME_W + 4)
#define GRID_Y0  23

static lv_obj_t *s_title       = NULL;
static lv_obj_t *s_title_right = NULL;  /* "Drum Looper", or the swing */
static lv_obj_t *s_status_lbl  = NULL;  /* [PLAY] / [PAUSE] */
static lv_obj_t *s_step_lbl    = NULL;  /* Step:1/16 */
static lv_obj_t *s_bpm_val_lbl  = NULL;  /* "120" */
static lv_obj_t *s_bpm_unit_lbl = NULL;  /* "BPM" */
static lv_obj_t *s_rows[LOOPER_VOICES]     = {NULL};
static lv_obj_t *s_name_lbls[LOOPER_VOICES] = {NULL};
static lv_obj_t *s_cells[LOOPER_VOICES][16] = {{NULL}};

/* ── AUX1 sound menu: shown in the title bar ─────
 * No overlay — the title bar carries the browsed sound and the selected
 * track's row is outlined, so the grid stays visible. */
static lv_obj_t *s_menu_hl   = NULL;   /* highlight box on the track name */
static lv_obj_t *s_m_hdr = NULL, *s_m_trk = NULL;
static lv_obj_t *s_m_num = NULL, *s_m_name = NULL;
static lv_obj_t *s_m_fx1 = NULL, *s_m_fx2 = NULL, *s_m_vol = NULL;
static int       s_menu_hi   = -1;     /* track currently outlined        */
static bool      s_menu_was  = false;

static void menu_create(lv_obj_t *parent);
static void menu_render(void);

/* ── Private style per cell — colour mutated in-place, invalidation batched ── */
static lv_style_t s_cell_styles[LOOPER_VOICES][16];

static void cell_set_color(int v, int c, uint32_t hex)
{
    lv_style_set_bg_color(&s_cell_styles[v][c], lv_color_hex((int)hex));
}

/* ── Color palette ── */
#define C_EMPTY       0x000000
#define C_CURRENT_BG  0x1E3A2E
#define C_BORDER      0x334455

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
    lv_obj_set_style_radius(cell, 5, 0);
    lv_obj_clear_flag(cell, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(cell, LV_SCROLLBAR_MODE_OFF);
    /* Private style — colour mutated in-place, no remove/add */
    lv_style_init(&s_cell_styles[v][c]);
    lv_style_set_bg_color(&s_cell_styles[v][c], lv_color_hex(C_EMPTY));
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
    lv_obj_set_style_text_font(s_title_right, &lv_font_montserrat_16, 0);
    lv_obj_set_pos(s_title_right,0, 2);

    s_bpm_val_lbl = lv_label_create(parent);
    lv_label_set_text(s_bpm_val_lbl, "120");
    lv_obj_set_style_text_color(s_bpm_val_lbl, lv_color_hex(0xCCCCCC), 0);
    lv_obj_set_style_text_font(s_bpm_val_lbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_align(s_bpm_val_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(s_bpm_val_lbl, 42);
    lv_obj_set_pos(s_bpm_val_lbl, 232, 2);

    s_bpm_unit_lbl = lv_label_create(parent);
    lv_label_set_text(s_bpm_unit_lbl, "BPM");
    lv_obj_set_style_text_color(s_bpm_unit_lbl, lv_color_hex(0xCCCCCC), 0);
    lv_obj_set_style_text_font(s_bpm_unit_lbl, &lv_font_montserrat_16, 0);
    lv_obj_set_pos(s_bpm_unit_lbl, 270, 2);

    /* Sound-menu segments: spread across the bar (SOUND | T3 | <sound>). */
    s_m_hdr = lv_label_create(parent);
    lv_label_set_text(s_m_hdr, "SOUND");
    lv_obj_set_style_text_color(s_m_hdr, lv_color_hex(0x8899AA), 0);
    lv_obj_set_style_text_font(s_m_hdr, &lv_font_montserrat_16, 0);
    lv_obj_set_pos(s_m_hdr, 2, 2);
    lv_obj_add_flag(s_m_hdr, LV_OBJ_FLAG_HIDDEN);

    s_m_trk = lv_label_create(parent);
    lv_label_set_text(s_m_trk, "T1");
    lv_obj_set_style_text_color(s_m_trk, lv_color_hex(0x00FF66), 0);
    lv_obj_set_style_text_font(s_m_trk, &lv_font_montserrat_16, 0);
    lv_obj_set_pos(s_m_trk, 84, 2);
    lv_obj_add_flag(s_m_trk, LV_OBJ_FLAG_HIDDEN);

    /* Patch number and name have their own fixed columns so the name never
     * moves when the number changes width ("#D1" vs "#D12"). */
    s_m_num = lv_label_create(parent);
    lv_label_set_text(s_m_num, "");
    lv_obj_set_style_text_color(s_m_num, lv_color_hex(0xFFAA00), 0);
    lv_obj_set_style_text_font(s_m_num, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_align(s_m_num, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(s_m_num, 128, 2);
    lv_obj_set_width(s_m_num, 54);
    lv_obj_add_flag(s_m_num, LV_OBJ_FLAG_HIDDEN);

    s_m_name = lv_label_create(parent);
    lv_label_set_text(s_m_name, "");
    lv_obj_set_style_text_color(s_m_name, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(s_m_name, &lv_font_montserrat_16, 0);
    lv_obj_set_pos(s_m_name, 190, 2);
    lv_obj_set_width(s_m_name, 140);         /* VOL readout starts at x=336 */
    lv_label_set_long_mode(s_m_name, LV_LABEL_LONG_CLIP);   /* never wrap */
    lv_obj_add_flag(s_m_name, LV_OBJ_FLAG_HIDDEN);

    /* Menu page 2 (AUX2): per-voice pitch and pan, plus the volume readout
     * that both pages show. */
    s_m_fx1 = lv_label_create(parent);
    lv_label_set_text(s_m_fx1, "");
    lv_obj_set_style_text_color(s_m_fx1, lv_color_hex(0xFFAA00), 0);
    lv_obj_set_style_text_font(s_m_fx1, &lv_font_montserrat_16, 0);
    lv_obj_set_pos(s_m_fx1, 128, 2);
    lv_obj_set_width(s_m_fx1, 100);
    lv_label_set_long_mode(s_m_fx1, LV_LABEL_LONG_CLIP);
    lv_obj_add_flag(s_m_fx1, LV_OBJ_FLAG_HIDDEN);

    s_m_fx2 = lv_label_create(parent);
    lv_label_set_text(s_m_fx2, "");
    lv_obj_set_style_text_color(s_m_fx2, lv_color_hex(0x00CCFF), 0);
    lv_obj_set_style_text_font(s_m_fx2, &lv_font_montserrat_16, 0);
    lv_obj_set_pos(s_m_fx2, 232, 2);
    lv_obj_set_width(s_m_fx2, 100);
    lv_label_set_long_mode(s_m_fx2, LV_LABEL_LONG_CLIP);
    lv_obj_add_flag(s_m_fx2, LV_OBJ_FLAG_HIDDEN);

    s_m_vol = lv_label_create(parent);
    lv_label_set_text(s_m_vol, "VOL 100");
    lv_obj_set_style_text_color(s_m_vol, lv_color_hex(0x00FF66), 0);
    lv_obj_set_style_text_font(s_m_vol, &lv_font_montserrat_16, 0);
    lv_obj_set_pos(s_m_vol, 336, 2);
    lv_obj_set_width(s_m_vol, 90);
    lv_label_set_long_mode(s_m_vol, LV_LABEL_LONG_CLIP);
    lv_obj_add_flag(s_m_vol, LV_OBJ_FLAG_HIDDEN);

    s_step_lbl = lv_label_create(parent);
    lv_label_set_text(s_step_lbl, "Step 1");
    lv_obj_set_style_text_color(s_step_lbl, lv_color_hex(0xCCCCCC), 0);
    lv_obj_set_style_text_font(s_step_lbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_align(s_step_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(s_step_lbl, 26);   /* fixed width → no shift */
    lv_obj_set_pos(s_step_lbl, 320, 2);

    s_status_lbl = lv_label_create(parent);
    lv_label_set_text(s_status_lbl, "PAUSE");
    lv_obj_set_style_text_color(s_status_lbl, lv_color_hex(0xFF3333), 0);
    lv_obj_set_style_text_font(s_status_lbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_align(s_status_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(s_status_lbl, 70);   /* fixed width → no shift */
    lv_obj_set_pos(s_status_lbl, 345, 2);



    for (int v = 0; v < LOOPER_VOICES; v++) {
        lv_coord_t y = (lv_coord_t)(GRID_Y0 + v * ROW_H);
        lv_color_t row_bg = lv_color_hex(C_EMPTY);
        s_rows[v] = make_row(parent, y, row_bg);
        s_name_lbls[v] = add_name_label(s_rows[v], looper_drum_names[v],
                                        lv_color_hex(0xFFFFFF));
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

    /* Created last so the highlight box paints over the row and its name. */
    menu_create(parent);
}

/* ── AUX1 sound menu (title bar + track highlight) ── */

static void menu_create(lv_obj_t *parent)
{
    s_menu_hl = lv_obj_create(parent);
    lv_obj_set_size(s_menu_hl, NAME_W, ROW_H - 2);
    lv_obj_set_pos(s_menu_hl, 0, GRID_Y0);
    lv_obj_set_style_bg_opa(s_menu_hl, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_menu_hl, 2, 0);
    lv_obj_set_style_border_color(s_menu_hl, lv_color_hex(0x00FFCC), 0);
    lv_obj_set_style_radius(s_menu_hl, 4, 0);
    lv_obj_set_style_pad_all(s_menu_hl, 0, 0);
    lv_obj_clear_flag(s_menu_hl, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_menu_hl, LV_OBJ_FLAG_HIDDEN);
}

static void menu_render(void)
{
    bool open = looper_assign_is_open();

    if (open != s_menu_was) {
        s_menu_was = open;
        /* The menu borrows the whole bar: BPM, step and the page title step
         * aside while its three segments are up. */
        lv_obj_t *off[5] = { s_bpm_val_lbl, s_bpm_unit_lbl, s_step_lbl,
                             s_title_right, s_status_lbl };
        lv_obj_t *on[4]  = { s_m_hdr, s_m_trk, s_m_num, s_m_name };
        for (int i = 0; i < 5; i++) {
            if (!off[i]) continue;
            if (open) lv_obj_add_flag(off[i], LV_OBJ_FLAG_HIDDEN);
            else      lv_obj_remove_flag(off[i], LV_OBJ_FLAG_HIDDEN);
        }
        for (int i = 0; i < 4; i++) {
            if (!on[i]) continue;
            if (open) lv_obj_remove_flag(on[i], LV_OBJ_FLAG_HIDDEN);
            else      lv_obj_add_flag(on[i], LV_OBJ_FLAG_HIDDEN);
        }
        if (open) {
            lv_obj_remove_flag(s_menu_hl, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_menu_hl, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(s_m_fx1, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(s_m_fx2, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(s_m_vol, LV_OBJ_FLAG_HIDDEN);
            s_menu_hi = -1;
            s_prev_step = 0xFF;      /* grid repaint after the menu */
            return;
        }
    }
    if (!open) return;

    bool mix = looper_assign_mix_open();
    uint8_t v = looper_assign_voice();

    /* Page 1 = sound list (number + name), page 2 = pitch/pan for that voice.
     * The volume readout shows on both. */
    lv_label_set_text(s_m_hdr, mix ? "MIX" : "SOUND");
    if (mix) {
        lv_obj_add_flag(s_m_num, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_m_name, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_m_fx1, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_m_fx2, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_remove_flag(s_m_num, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_m_name, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_m_fx1, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_m_fx2, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_remove_flag(s_m_vol, LV_OBJ_FLAG_HIDDEN);

    char buf[64];
    snprintf(buf, sizeof(buf), "T%u", (unsigned)v + 1);
    lv_label_set_text(s_m_trk, buf);

    if (mix) {
        snprintf(buf, sizeof(buf), "PITCH %+d", (int)looper_voice_pitch(v));
        lv_label_set_text(s_m_fx1, buf);
        unsigned pan = looper_voice_pan(v);
        if (pan == 64)     snprintf(buf, sizeof(buf), "PAN C");
        else if (pan < 64) snprintf(buf, sizeof(buf), "PAN L%u", 64u - pan);
        else               snprintf(buf, sizeof(buf), "PAN R%u", pan - 64u);
        lv_label_set_text(s_m_fx2, buf);
    } else {
        snprintf(buf, sizeof(buf), "#%s",
                 looper_assign_item_tag(looper_assign_sel()));
        lv_label_set_text(s_m_num, buf);
        lv_label_set_text(s_m_name,
                          looper_assign_item_name(looper_assign_sel()));
    }
    snprintf(buf, sizeof(buf), "VOL %u", (unsigned)looper_voice_volume(v));
    lv_label_set_text(s_m_vol, buf);

    int t = (int)v;
    if (t != s_menu_hi) {
        s_menu_hi = t;
        lv_obj_set_y(s_menu_hl, (lv_coord_t)(GRID_Y0 + t * ROW_H + 1));
    }
}

static int cell_color_hex(int v, int c, uint8_t cur_step, uint8_t cur_voice)
{
    extern uint8_t looper_get_step(uint8_t step);
    bool on = (looper_get_step((uint8_t)c) & (1U << v)) != 0;
    if (on && c == cur_step) {
        extern uint32_t looper_get_drum_highlight(uint8_t voice_idx);
        return (int)looper_get_drum_highlight((uint8_t)v);
    }
    if (on) {
        extern uint32_t looper_get_drum_color(uint8_t voice_idx);
        return (int)looper_get_drum_color((uint8_t)v);
    }
    if (c == cur_step)       return C_CURRENT_BG;
    return C_EMPTY;
}

static void update_column(int col, uint8_t cur_step, uint8_t cur_voice)
{
    if (col >= 16) return;
    for (int v = 0; v < LOOPER_VOICES; v++) {
        cell_set_color(v, col, (uint32_t)cell_color_hex(v, col, cur_step, cur_voice));
        lv_obj_invalidate(s_cells[v][col]);
    }
}

bool sequencer_page_refresh(void)
{
    /* Try-lock: if LVGL is busy rendering, skip this refresh — the caller
     * retries next tick.  All callers (timer, button dispatch, mode switch,
     * note handlers) are safe. */
    if (!lvgl_port_lock(0)) return false;

    /* Sound menu lives in the title bar; the grid keeps painting. */
    menu_render();

    uint8_t cur_step  = looper_get_cur_step();
    uint8_t cur_voice = looper_get_cur_voice();
    looper_mode_t mode = looper_get_mode();

    /* Swing takes the title's place while it is being set. */
    if (s_title_right) {
        static uint8_t ls = 0;               /* 0 = the title */
        uint8_t swing = looper_swing_is_shown() ? looper_get_swing() : 0;
        if (swing != ls) {
            ls = swing;
            if (swing) lv_label_set_text_fmt(s_title_right, "SWING %u%%", (unsigned)swing);
            else       lv_label_set_text(s_title_right, "Drum Looper");
            lv_obj_set_style_text_color(s_title_right,
                lv_color_hex(swing ? 0xFFAA00 : 0x00FFCC), 0);
        }
    }

    /* Status + Step + BPM — 3 fixed labels, no shifting */
    if (s_status_lbl) {
        static looper_mode_t lm = 0xFF;
        static bool le = false;
        bool edit = looper_is_bpm_edit();
        if (mode != lm || edit != le) {
            lm = mode;
            le = edit;
            if (edit) {
                lv_label_set_text(s_status_lbl, "BPM");
                lv_obj_set_style_text_color(s_status_lbl, lv_color_hex(0xFFAA00), 0);
            } else {
                const char *ms = (mode == LOOPER_MODE_PLAY) ? "PLAY" : "PAUSE";
                lv_label_set_text(s_status_lbl, ms);
                lv_obj_set_style_text_color(s_status_lbl,
                    lv_color_hex((mode == LOOPER_MODE_PLAY) ? 0x00FF44 : 0xFF3333), 0);
            }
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
        static bool le = false;
        uint16_t bpm = looper_get_bpm();
        bool edit = looper_is_bpm_edit();
        if (bpm != lb) {
            lb = bpm;
            char buf[8]; snprintf(buf, sizeof(buf), "%d", bpm);
            lv_label_set_text(s_bpm_val_lbl, buf);
        }
        if (edit != le) {
            le = edit;
            lv_obj_set_style_text_color(s_bpm_val_lbl,
                lv_color_hex(edit ? 0xFFAA00 : 0xCCCCCC), 0);
        }
    }

    /* Voice row names — only repaint when the name or colour actually
     * changed.  Re-setting all 7 labels on every refresh doubled the dirty
     * area at high BPM and starved the render task. */
    s_prev_voice = cur_voice;
    extern uint32_t looper_get_drum_color(uint8_t voice_idx);
    static const char *s_prev_name_txt[LOOPER_VOICES] = {NULL};
    static uint32_t    s_prev_name_col[LOOPER_VOICES] = {0};
    for (int v = 0; v < LOOPER_VOICES; v++) {
        if (!s_name_lbls[v]) continue;
        const char *nm  = looper_drum_names[v];
        uint32_t    col = looper_get_drum_color((uint8_t)v);
        if (nm == s_prev_name_txt[v] && col == s_prev_name_col[v]) continue;
        s_prev_name_txt[v] = nm;
        s_prev_name_col[v] = col;
        lv_label_set_text(s_name_lbls[v], nm);
        lv_obj_set_style_text_color(s_name_lbls[v], lv_color_hex((int)col), 0);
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

    return true;
}

/* ── Called when the sequencer page is shown — forces a full grid repaint ── */
void sequencer_page_enter(void)
{
    s_prev_step  = 0xFF;
    s_prev_voice = 0xFF;
    sequencer_page_refresh();
}

/* ── Force full repaint (voice reassign, pattern change, etc.) ── */
void sequencer_force_full_refresh(void)
{
    s_prev_step  = 0xFF;
    sequencer_page_refresh();
}

/* Repaint one step after an edit away from the current one. */
void sequencer_column_refresh(uint8_t col)
{
    if (!lvgl_port_lock(0)) {
        s_prev_step = 0xFF;          /* the next refresh paints everything */
        s_refresh_requested = true;
        return;
    }
    update_column(col, looper_get_cur_step(), looper_get_cur_voice());
    lvgl_port_unlock();
    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
}

/* Repaint just the title-bar menu (knob turns). */
void sequencer_assign_refresh(void)
{
    if (!lvgl_port_lock(0)) return;
    menu_render();
    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}
