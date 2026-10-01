/*
 * ui_sequencer_mode.c — Sequencer page (Figma "Sequencer UI" design)
 *
 * Layout is a 1:1 mapping of the Figma frames at 428×142:
 *   y 0-17  header   — title, PLAY/STOP chip, role chip, BAR/BEAT/STEP, BPM
 *   y 19-33 step map — 16 squares, brightness = step activity, cyan border
 *                       marks the playhead square
 *   y 34-48 step numbers 1..16
 *   y 49-69 NOTE row (teal cells)
 *   y 73-93 DRUM row (amber cells)
 *   y 98-112 footer — "S9: E4 G4 B4" left, "LEN 1 BAR" right
 *   y 124-138 legend line
 *
 * 2px white border on a NOTE/DRUM cell = playhead (cyan while stopped).
 */
#include "ui_sequencer_mode.h"
#include "modes/mode_sequencer.h"
#include "esp_lvgl_port.h"
#include <stdio.h>
#include <string.h>
#include <stdbool.h>

static volatile bool s_refresh_requested = false;

/* Paint body — defined below; loads its own LVGL lock */
void seq_page_refresh_locked(void);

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

/* ── Colors (from Figma) ── */
#define C_BG          0x0A0A0E
#define C_TITLE       0x00FFCC
#define C_CHIP_BG     0x141B2A
#define C_PLAY        0x00FF44
#define C_GRAY        0x7A7F8C
#define C_WHITE       0xF2F5F7
#define C_STEPNUM     0x42506A
#define C_TEAL        0x00FFCC
#define C_AMBER       0xFFAA00
#define C_RED         0xFF3333
#define C_ICE         0x55CCFF
#define C_CELL_BORDER 0x334455
#define C_CELL_EMPTY  0x05070A
#define C_MAP_BORDER  0x223040
#define C_MAP_EMPTY   0x101720
#define C_MAP_L1      0x05856B   /* 0.5 alpha teal on bg  */
#define C_MAP_L2      0x03B592   /* 0.7 alpha teal on bg  */
#define C_MAP_L3      0x02DAAF   /* 0.85 alpha teal on bg */
#define C_DRUM_ROLE   0xFFAA00
#define C_SAMPLE_ROLE 0x55CCFF

/* ── Geometry (Figma) ── */
static const lv_coord_t s_cell_x[16] = {
    41, 64, 87, 110, 136, 159, 182, 205, 231, 254, 277, 300, 326, 349, 372, 395
};
static const lv_coord_t s_map_x[16] = {
    5, 21, 37, 53, 73, 89, 105, 121, 141, 157, 173, 189, 209, 225, 241, 257
};
#define CELL_W   21
#define CELL_H   20
#define NOTE_Y   49
#define DRUM_Y   73
#define MAP_Y    19
#define MAP_SZ   14

/* ── Widgets ── */
static lv_obj_t *s_play_chip   = NULL;
static lv_obj_t *s_play_lbl    = NULL;
static lv_obj_t *s_role_chip   = NULL;
static lv_obj_t *s_role_lbl    = NULL;
static lv_obj_t *s_bar_lbl     = NULL;
static lv_obj_t *s_bpm_lbl     = NULL;
static lv_obj_t *s_map_sq[16]  = {NULL};
static lv_obj_t *s_num_lbl[16] = {NULL};
static lv_obj_t *s_note_cell[16] = {NULL};
static lv_obj_t *s_drum_cell[16] = {NULL};
static lv_obj_t *s_foot_idx    = NULL;
static lv_obj_t *s_foot_info   = NULL;
static lv_obj_t *s_foot_len    = NULL;

/* ── Private bg styles (mutated in place, no remove/add) ── */
static lv_style_t s_map_styles[16];
static lv_style_t s_note_styles[16];
static lv_style_t s_drum_styles[16];

/* ── Repaint caches — avoid pointless invalidations ── */
static uint32_t s_c_map[16];
static uint32_t s_c_note[16];
static uint32_t s_c_drum[16];
static char     s_t_play[8]  = "";
static char     s_t_role[20] = "";
static char     s_t_bar[28]  = "";
static char     s_t_bpm[12]  = "";
static char     s_t_idx[8]   = "";
static char     s_t_info[64] = "";
static char     s_t_len[16]  = "";
static uint32_t s_c_play_border = 0;
static uint32_t s_c_role_border = 0;
static uint32_t s_c_role_text   = 0;
static int      s_prev_marker   = -1;
static uint32_t s_prev_marker_col = 0;

/* ── Helpers ── */

static void label_set(lv_obj_t *lbl, char *cache, size_t cache_sz, const char *text)
{
    if (strncmp(cache, text, cache_sz) == 0) return;
    snprintf(cache, cache_sz, "%s", text);
    lv_label_set_text(lbl, cache);
}

static lv_obj_t *make_chip(lv_obj_t *parent, lv_coord_t x, lv_coord_t w)
{
    lv_obj_t *chip = lv_obj_create(parent);
    lv_obj_set_size(chip, w, 16);
    lv_obj_set_pos(chip, x, 1);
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

static lv_obj_t *make_chip_label(lv_obj_t *chip, lv_coord_t x)
{
    lv_obj_t *lbl = lv_label_create(chip);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(C_GRAY), 0);
    lv_obj_set_pos(lbl, x, 0);
    return lbl;
}

static lv_obj_t *make_square(lv_obj_t *parent, lv_coord_t x, lv_coord_t y,
                             lv_coord_t w, lv_coord_t h, lv_style_t *style,
                             uint32_t fill)
{
    lv_obj_t *sq = lv_obj_create(parent);
    lv_obj_set_size(sq, w, h);
    lv_obj_set_pos(sq, x, y);
    lv_obj_set_style_bg_opa(sq, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(sq, 1, 0);
    lv_obj_set_style_border_color(sq, lv_color_hex(C_CELL_BORDER), 0);
    lv_obj_set_style_radius(sq, 4, 0);
    lv_obj_set_style_pad_all(sq, 0, 0);
    lv_obj_clear_flag(sq, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(sq, LV_SCROLLBAR_MODE_OFF);
    lv_style_init(style);
    lv_style_set_bg_color(style, lv_color_hex(fill));
    lv_style_set_bg_opa(style, LV_OPA_COVER);
    lv_obj_add_style(sq, style, 0);
    return sq;
}

/* Set the playhead/normal border on a grid cell */
static void cell_set_border(lv_obj_t *cell, uint32_t col, lv_coord_t width)
{
    lv_obj_set_style_border_color(cell, lv_color_hex(col), 0);
    lv_obj_set_style_border_width(cell, width, 0);
}

/* ═══════════════════════════════════════════════
 *  Page construction
 * ═══════════════════════════════════════════════ */

void sequencer_mode_page_create(lv_obj_t *parent)
{
    lv_obj_set_scrollbar_mode(parent, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_bg_color(parent, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(parent, LV_OPA_COVER, 0);
    /* The page root inherits theme padding unless cleared — without this
     * the whole layout rendered ~14 px right/down: the bottom legend fell
     * off-screen and the right-edge labels were clipped. */
    lv_obj_set_style_pad_all(parent, 0, 0);

    /* ── Header ── */
    lv_obj_t *title = lv_label_create(parent);
    lv_label_set_text(title, "SEQUENCER");
    lv_obj_set_style_text_color(title, lv_color_hex(C_TITLE), 0);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_12, 0);
    lv_obj_set_pos(title, 5, 4);

    s_play_chip = make_chip(parent, 84, 66);
    lv_obj_set_style_border_color(s_play_chip, lv_color_hex(C_PLAY), 0);
    s_play_lbl  = make_chip_label(s_play_chip, 12);

    s_role_chip = make_chip(parent, 156, 80);
    s_role_lbl  = make_chip_label(s_role_chip, 5);

    s_bar_lbl = lv_label_create(parent);
    lv_label_set_text(s_bar_lbl, "STEP 1/16");
    lv_obj_set_style_text_color(s_bar_lbl, lv_color_hex(C_WHITE), 0);
    lv_obj_set_style_text_font(s_bar_lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_pos(s_bar_lbl, 239, 4);

    s_bpm_lbl = lv_label_create(parent);
    lv_label_set_text(s_bpm_lbl, "120 BPM");
    lv_obj_set_style_text_color(s_bpm_lbl, lv_color_hex(C_GRAY), 0);
    lv_obj_set_style_text_font(s_bpm_lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_pos(s_bpm_lbl, 362, 5);

    /* ── Step map (16 squares, brightness = activity) ── */
    for (int i = 0; i < 16; i++) {
        s_map_sq[i] = make_square(parent, s_map_x[i], MAP_Y, MAP_SZ, MAP_SZ,
                                  &s_map_styles[i], C_MAP_EMPTY);
        lv_obj_set_style_radius(s_map_sq[i], 3, 0);
        lv_obj_set_style_border_color(s_map_sq[i], lv_color_hex(C_MAP_BORDER), 0);
        s_c_map[i] = 0xFFFFFFFF;   /* force first paint */
    }

    /* ── Step numbers 1..16 ── */
    for (int i = 0; i < 16; i++) {
        char num[4];
        snprintf(num, sizeof(num), "%d", i + 1);
        s_num_lbl[i] = lv_label_create(parent);
        lv_label_set_text(s_num_lbl[i], num);
        lv_obj_set_style_text_color(s_num_lbl[i], lv_color_hex(C_STEPNUM), 0);
        lv_obj_set_style_text_font(s_num_lbl[i], &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_align(s_num_lbl[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_width(s_num_lbl[i], CELL_W);
        lv_obj_set_pos(s_num_lbl[i], s_cell_x[i], 34);
    }

    /* ── Row labels ── */
    lv_obj_t *lbl_note = lv_label_create(parent);
    lv_label_set_text(lbl_note, "NOTE");
    lv_obj_set_style_text_color(lbl_note, lv_color_hex(C_GRAY), 0);
    lv_obj_set_style_text_font(lbl_note, &lv_font_montserrat_12, 0);
    lv_obj_set_pos(lbl_note, 5, 52);

    lv_obj_t *lbl_drum = lv_label_create(parent);
    lv_label_set_text(lbl_drum, "DRUM");
    lv_obj_set_style_text_color(lbl_drum, lv_color_hex(C_GRAY), 0);
    lv_obj_set_style_text_font(lbl_drum, &lv_font_montserrat_12, 0);
    lv_obj_set_pos(lbl_drum, 5, 76);

    /* ── Grid cells ── */
    for (int i = 0; i < 16; i++) {
        s_note_cell[i] = make_square(parent, s_cell_x[i], NOTE_Y, CELL_W, CELL_H,
                                     &s_note_styles[i], C_CELL_EMPTY);
        s_drum_cell[i] = make_square(parent, s_cell_x[i], DRUM_Y, CELL_W, CELL_H,
                                     &s_drum_styles[i], C_CELL_EMPTY);
        s_c_note[i] = 0xFFFFFFFF;
        s_c_drum[i] = 0xFFFFFFFF;
    }

    /* ── Footer ── */
    s_foot_idx = lv_label_create(parent);
    lv_label_set_text(s_foot_idx, "S1:");
    lv_obj_set_style_text_color(s_foot_idx, lv_color_hex(C_GRAY), 0);
    lv_obj_set_style_text_font(s_foot_idx, &lv_font_montserrat_12, 0);
    lv_obj_set_pos(s_foot_idx, 5, 100);

    s_foot_info = lv_label_create(parent);
    lv_label_set_text(s_foot_info, "EMPTY");
    lv_obj_set_style_text_color(s_foot_info, lv_color_hex(C_WHITE), 0);
    lv_obj_set_style_text_font(s_foot_info, &lv_font_montserrat_12, 0);
    lv_obj_set_pos(s_foot_info, 33, 100);

    s_foot_len = lv_label_create(parent);
    lv_label_set_text(s_foot_len, "LEN 1 BAR");
    lv_obj_set_style_text_color(s_foot_len, lv_color_hex(C_GRAY), 0);
    lv_obj_set_style_text_font(s_foot_len, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_align(s_foot_len, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_width(s_foot_len, 122);
    lv_obj_set_pos(s_foot_len, 299, 100);

    /* ── Legend ── */
    lv_obj_t *hint = lv_label_create(parent);
    lv_label_set_text(hint,
        "AUX1=ROLE/LEN AUX2=PLAY/BPM AUX3=REC/STOP/CLR");
    lv_obj_set_style_text_color(hint, lv_color_hex(C_GRAY), 0);
    lv_obj_set_style_text_font(hint, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(hint, 416);
    lv_obj_set_pos(hint, 6, 124);

    seq_page_request_refresh();
}

/* ═══════════════════════════════════════════════
 *  Refresh (LVGL lock held by caller)
 * ═══════════════════════════════════════════════ */

void seq_page_refresh_locked(void)
{
    uint8_t step    = seq_get_step();
    uint8_t len     = seq_get_len();
    uint8_t page    = (uint8_t)((step / 16) * 16);   /* 16-step grid page */
    bool    playing = seq_is_playing();
    bool    rec     = seq_is_recording();
    bool    rec_arm = seq_is_rec_armed();
    uint16_t bpm    = seq_get_bpm();

    /* ── Transport chip (REC / REC-arm take over while recording) ── */
    const char *ptxt = rec_arm ? "ARMED" : (rec ? "REC" : (playing ? "PLAY" : "STOP"));
    uint32_t pcol = rec ? C_RED : (playing ? C_PLAY : C_GRAY);
    label_set(s_play_lbl, s_t_play, sizeof(s_t_play), ptxt);
    if (s_c_play_border != pcol) {
        s_c_play_border = pcol;
        lv_obj_set_style_border_color(s_play_chip, lv_color_hex(pcol), 0);
        lv_obj_set_style_text_color(s_play_lbl, lv_color_hex(pcol), 0);
    }

    /* ── Role chip ── */
    char role_buf[20];
    uint32_t rcol;
    switch (seq_get_role()) {
    case SEQ_ROLE_SAMPLE:
        snprintf(role_buf, sizeof(role_buf), "M0:SLOT %u",
                 (unsigned)seq_get_sample_slot());
        rcol = C_SAMPLE_ROLE;
        break;
    case SEQ_ROLE_DRUM:
        snprintf(role_buf, sizeof(role_buf), "M0: DRUM");
        rcol = C_DRUM_ROLE;
        break;
    default:
        snprintf(role_buf, sizeof(role_buf), "M0:OCT %d",
                 (int)seq_get_octave());
        rcol = C_TITLE;
        break;
    }
    label_set(s_role_lbl, s_t_role, sizeof(s_t_role), role_buf);
    if (s_c_role_border != rcol) {
        s_c_role_border = rcol;
        s_c_role_text   = rcol;
        lv_obj_set_style_border_color(s_role_chip, lv_color_hex(rcol), 0);
        lv_obj_set_style_text_color(s_role_lbl, lv_color_hex(rcol), 0);
    }

    /* ── STEP position (single timeline: no bar/beat split) + BPM ── */
    char bar_buf[28];
    snprintf(bar_buf, sizeof(bar_buf), "STEP %u/%u",
             (unsigned)(step + 1), (unsigned)len);
    label_set(s_bar_lbl, s_t_bar, sizeof(s_t_bar), bar_buf);

    char bpm_buf[12];
    snprintf(bpm_buf, sizeof(bpm_buf), "%u BPM", (unsigned)bpm);
    label_set(s_bpm_lbl, s_t_bpm, sizeof(s_t_bpm), bpm_buf);

    /* ── Step map + grid cells (the visible 16-step page) ── */
    for (int i = 0; i < 16; i++) {
        uint8_t s   = (uint8_t)(page + i);
        uint8_t act = seq_step_activity(s);
        uint32_t mcol = (act == 3) ? C_MAP_L3 :
                        (act == 2) ? C_MAP_L2 :
                        (act == 1) ? C_MAP_L1 : C_MAP_EMPTY;
        if (s_c_map[i] != mcol) {
            s_c_map[i] = mcol;
            lv_style_set_bg_color(&s_map_styles[i], lv_color_hex(mcol));
            lv_obj_invalidate(s_map_sq[i]);
        }

        uint32_t ncol = seq_step_has_note(s) ? C_TEAL : C_CELL_EMPTY;
        if (s_c_note[i] != ncol) {
            s_c_note[i] = ncol;
            lv_style_set_bg_color(&s_note_styles[i], lv_color_hex(ncol));
            lv_obj_invalidate(s_note_cell[i]);
        }

        uint32_t dcol = seq_step_has_drum(s) ? C_AMBER : C_CELL_EMPTY;
        if (s_c_drum[i] != dcol) {
            s_c_drum[i] = dcol;
            lv_style_set_bg_color(&s_drum_styles[i], lv_color_hex(dcol));
            lv_obj_invalidate(s_drum_cell[i]);
        }
    }

    /* ── Playhead border (white while rolling, ice while stopped) ──
     * The grid always shows the page the playhead/cursor is in; the
     * marker cell is step %% 16. ── */
    uint32_t mkc = playing ? 0xFFFFFF : C_ICE;
    int cell_now  = (int)(step % 16);
    int cell_prev = (s_prev_marker >= 0) ? (s_prev_marker % 16) : -1;
    if (s_prev_marker != (int)step || s_prev_marker_col != mkc) {
        if (cell_prev >= 0) {
            cell_set_border(s_note_cell[cell_prev], C_CELL_BORDER, 1);
            cell_set_border(s_drum_cell[cell_prev], C_CELL_BORDER, 1);
            lv_obj_set_style_border_color(s_map_sq[cell_prev],
                                          lv_color_hex(C_MAP_BORDER), 0);
        }
        cell_set_border(s_note_cell[cell_now], mkc, 2);
        cell_set_border(s_drum_cell[cell_now], mkc, 2);
        lv_obj_set_style_border_color(s_map_sq[cell_now], lv_color_hex(C_ICE), 0);
        s_prev_marker     = (int)step;
        s_prev_marker_col = mkc;
    }

    /* ── Footer ── */
    char idx_buf[8];
    snprintf(idx_buf, sizeof(idx_buf), "S%u:", (unsigned)(step + 1));
    label_set(s_foot_idx, s_t_idx, sizeof(s_t_idx), idx_buf);

    char info[64];
    seq_format_step_info(info, sizeof(info));
    label_set(s_foot_info, s_t_info, sizeof(s_t_info), info);

    char len_buf[16];
    snprintf(len_buf, sizeof(len_buf), "%u STEPS", (unsigned)len);
    label_set(s_foot_len, s_t_len, sizeof(s_t_len), len_buf);
}

