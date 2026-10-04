/*
 * ui_sequencer_mode.c — 4-track sequencer page (428x142)
 *
 * Layout:
 *   y 0-17   header — SEQUENCER, transport chip, M0 chip, BPM/TS/mode
 *   y 18-101 four track rows, always visible at once:
 *              [T#] [type · patch/octave or key count]  [N BARS · M STEPS]
 *              and, right under the text, that track's own step strip
 *   y 104-126 readout for the track the M1 wheel is on: big STEP n / total,
 *              bar position and track summary
 *   y 128    status line — events at the cursor + key hints
 *
 * Each strip is what the M1 wheel moves through for that track: one cell =
 * one step, so a 1-bar 4/4 track shows four cells, never sixteen.  Loops
 * longer than BAR_MAX steps are drawn with BAR_MAX cells (the row text then
 * carries a xN marker showing how many steps a cell covers).  Cells light
 * with the track's colour when the step holds events and turn RED while
 * that step is being recorded; the head is drawn as a white (rolling) or
 * ice (stopped) frame so the step's own colour stays readable underneath.
 * Every track has its own head, so the four cursors move independently and
 * a track switch simply moves the wheel to that track's position.
 *
 * One popup panel is reused by all three popups (2x AUX1 = FX,
 * 2x AUX2 = track settings, 2x AUX3 = master settings): M0 picks the
 * item, M1 changes the value, and a single AUX tap closes the popup
 * again (double-tapping another AUX switches straight to that popup).
 */
#include "ui_sequencer_mode.h"
#include "modes/mode_sequencer.h"
#include "esp_lvgl_port.h"
#include "esp_log.h"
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
#define C_CELL_EMPTY  0x1B2534   /* visible slot against the panel */
#define C_CELL_L1     0x0B5A4A
#define C_CELL_L2     0x0AA07F
#define C_SEL_BORDER  0xFFFFFF
#define C_ICE         0x55CCFF
#define C_PANEL_BG    0x0D1420
#define C_PANEL_BRD   0x2A3A55

/* ── Geometry ── */
#define ROW_Y0      18
#define ROW_PITCH   21
#define STRIP_X     30
#define STRIP_W     394          /* all four strips share this track  */
#define STRIP_DY    12
#define STRIP_H     9
#define BAR_MAX     32           /* cells per strip (scaled beyond)   */
#define READOUT_Y   104

/* ── Widgets ── */
static lv_obj_t *s_play_chip;
static lv_obj_t *s_play_lbl;
static lv_obj_t *s_m0_chip;
static lv_obj_t *s_m0_lbl;
static lv_obj_t *s_master_lbl;

static lv_obj_t *s_row_chip[SEQ_TRACKS];
static lv_obj_t *s_row_what[SEQ_TRACKS];
static lv_obj_t *s_row_loop[SEQ_TRACKS];
static lv_obj_t *s_strip[SEQ_TRACKS];    /* custom-drawn step strips    */

static lv_obj_t *s_head_step;      /* big STEP n                    */
static lv_obj_t *s_head_total;     /* / total + bar + track summary  */
static lv_obj_t *s_status;
static lv_obj_t *s_hint;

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
static char s_t_what[SEQ_TRACKS][40] = {""};
static char s_t_loop[SEQ_TRACKS][24] = {""};
static char s_t_step[8]     = "";
static char s_t_total[56]   = "";
static char s_t_status[48]  = "";
static char s_t_hint[48]    = "";
static char s_t_pop_title[32] = "";
static char s_t_pop_name[6][16] = {""};
static char s_t_pop_value[6][40] = {""};
static char s_t_pop_hint[48] = "";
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
 *  Step strip painting
 * ═══════════════════════════════════════════════ */

/** Cell layout for a loop: one cell per step, capped at BAR_MAX cells
 *  (a cell then covers `span` steps and the row text shows xN). */
static void strip_layout(uint16_t loop, lv_coord_t strip_w,
                         int *cells, int *span, int *cw)
{
    if (loop == 0) loop = 1;
    int n = (loop <= BAR_MAX) ? (int)loop : BAR_MAX;
    int sp = (int)((loop + n - 1) / n);
    int gap = (n > 20) ? 2 : 4;
    int w = (strip_w - gap * (n - 1)) / n;
    if (w > 30) w = 30;
    if (w < 3)  w = 3;
    *cells = n;
    *span  = sp;
    *cw    = w;
}

static int strip_gap(int cells) { return (cells > 20) ? 2 : 4; }

/** Paint one track's strip straight from the live sequencer state. */
static void strip_draw_event(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_target(e);
    lv_layer_t *layer = lv_event_get_layer(e);
    uint8_t t = (uint8_t)(uintptr_t)lv_obj_get_user_data(obj);
    if (t >= SEQ_TRACKS) return;

    uint16_t loop = seq_get_track_loop_steps(t);
    lv_area_t coords;
    lv_obj_get_coords(obj, &coords);         /* draw coords are absolute */
    lv_coord_t strip_w = lv_area_get_width(&coords);

    int n, span, cw;
    strip_layout(loop, strip_w, &n, &span, &cw);
    if (n <= 0) return;

    uint16_t head = seq_get_track_head(t);
    if (head >= loop) head = (uint16_t)(loop - 1);
    int cursor = (int)(head / span);
    bool rolling = (seq_get_transport() != SEQ_TRANSPORT_STOP);

    int gap = strip_gap(n);
    int total = n * cw + gap * (n - 1);
    if (total > strip_w) total = strip_w;
    int x0 = coords.x1 + (strip_w - total) / 2;   /* centred in the row */

    lv_draw_rect_dsc_t dsc;
    lv_draw_rect_dsc_init(&dsc);
    dsc.bg_opa       = LV_OPA_COVER;
    dsc.border_width = 0;
    dsc.radius       = 0;

    for (int c = 0; c < n; c++) {
        uint16_t s0 = (uint16_t)(c * span);
        uint16_t s1 = (uint16_t)(s0 + span);
        if (s1 > loop) s1 = loop;
        uint8_t act = 0;
        bool red = false;
        for (uint16_t st = s0; st < s1; st++) {
            uint8_t a = seq_track_step_activity(t, st);
            if (a > act) act = a;
            if (seq_track_step_red(t, st)) red = true;
        }

        uint32_t col;
        if (red)           col = C_REC;
        else if (act == 0) col = C_CELL_EMPTY;
        else if (act == 1) col = C_CELL_L1;
        else               col = C_CELL_L2;

        bool cursor_here = (c == cursor);
        if (cursor_here) col = rolling ? C_SEL_BORDER : C_ICE;
        dsc.bg_color = lv_color_hex(col);

        lv_area_t a;
        a.x1 = (lv_coord_t)(x0 + c * (cw + gap));
        a.x2 = a.x1 + cw - 1;
        a.y1 = coords.y1;
        a.y2 = coords.y2;
        lv_draw_rect(layer, &dsc, &a);

        /* Cursor is drawn as a frame: the step's own colour stays readable
         * in the middle, so editing does not hide an existing note. */
        if (cursor_here && (red || act > 0)) {
            dsc.bg_color = lv_color_hex(red ? C_REC
                                            : (act == 1 ? C_CELL_L1 : C_CELL_L2));
            lv_area_t inner = a;
            inner.y1 = a.y1 + 3;
            inner.y2 = a.y2 - 3;
            lv_draw_rect(layer, &dsc, &inner);
        }
    }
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

    /* ── Track rows: text + the track's own step strip ── */
    for (int t = 0; t < SEQ_TRACKS; t++) {
        lv_coord_t y = ROW_Y0 + t * ROW_PITCH;

        s_row_chip[t] = make_chip(parent, 4, y, 22, 15);
        char nbuf[4];
        snprintf(nbuf, sizeof(nbuf), "T%d", t + 1);
        make_label(s_row_chip[t], 4, 1, C_WHITE, nbuf);

        s_row_what[t] = make_label(parent, STRIP_X, y + 1, C_GRAY, "");
        s_row_loop[t] = make_label(parent, 240, y + 1, C_DIM, "");
        lv_obj_set_width(s_row_loop[t], 180);
        lv_obj_set_style_text_align(s_row_loop[t], LV_TEXT_ALIGN_RIGHT, 0);

        s_strip[t] = lv_obj_create(parent);
        lv_obj_set_size(s_strip[t], STRIP_W, STRIP_H);
        lv_obj_set_pos(s_strip[t], STRIP_X, y + STRIP_DY);
        /* A visible bed is required: LVGL skips objects that are fully
         * transparent, which would also skip the draw event. */
        lv_obj_set_style_bg_color(s_strip[t], lv_color_hex(C_PANEL_BG), 0);
        lv_obj_set_style_bg_opa(s_strip[t], LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(s_strip[t], 0, 0);
        lv_obj_set_style_radius(s_strip[t], 0, 0);
        lv_obj_set_style_pad_all(s_strip[t], 0, 0);
        lv_obj_clear_flag(s_strip[t], LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(s_strip[t], LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_scrollbar_mode(s_strip[t], LV_SCROLLBAR_MODE_OFF);
        lv_obj_set_user_data(s_strip[t], (void *)(uintptr_t)t);
        lv_obj_add_event_cb(s_strip[t], strip_draw_event,
                            LV_EVENT_DRAW_MAIN, NULL);
    }

    /* ── Readout for the track the M1 wheel is on ── */
    make_label(parent, 6, READOUT_Y + 4, C_DIM, "M1");
    s_head_step = make_label(parent, 26, READOUT_Y, C_WHITE, "");
    lv_obj_set_style_text_font(s_head_step, &lv_font_montserrat_22, 0);
    s_head_total = make_label(parent, 74, READOUT_Y + 5, C_GRAY, "");

    /* ── Status + hints ── */
    s_status = make_label(parent, 6, 128, C_TITLE, "");
    s_hint   = make_label(parent, 200, 128, C_DIM, "");
    lv_obj_set_width(s_hint, 224);
    lv_obj_set_style_text_align(s_hint, LV_TEXT_ALIGN_RIGHT, 0);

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
                  notes ? "M0: FX type  M1: value  AUX1 tap closes"
                        : "FX applies to NOTES tracks  AUX1 tap closes");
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
                  notes ? "M0: item  M1: value  AUX2 tap closes"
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
                  "M0: item  M1: value  AUX3 tap closes");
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

    /* ── Track rows: type + loop length only ── */
    for (int t = 0; t < SEQ_TRACKS; t++) {
        bool notes = (seq_get_track_type(t) == 0);
        uint32_t tcol = notes ? C_NOTE_COL : C_SMPL_COL;

        uint8_t row_sel = (t == sel) ? 1 : 0;
        if (s_sel_row_cache[t] != row_sel) {
            s_sel_row_cache[t] = row_sel;
            lv_obj_set_style_border_color(s_row_chip[t],
                lv_color_hex(row_sel ? C_SEL_BORDER : C_GRAY), 0);
            lv_obj_set_style_border_width(s_row_chip[t], row_sel ? 2 : 1, 0);
            lv_obj_set_style_text_color(s_row_chip[t],
                lv_color_hex(row_sel ? C_WHITE : C_GRAY), 0);
        }

        char what[48], loopbuf[32];
        if (notes) {
            snprintf(what, sizeof(what), "NOTES   PATCH %u   OCT %+d",
                     (unsigned)seq_get_track_patch((uint8_t)t),
                     (int)seq_get_track_octave((uint8_t)t));
        } else {
            snprintf(what, sizeof(what), "SAMPLER   %u KEY SOUNDS",
                     (unsigned)seq_get_kit_count((uint8_t)t));
        }
        uint8_t bars = seq_get_track_bars((uint8_t)t);
        uint16_t loop = seq_get_track_loop_steps((uint8_t)t);
        int span = (int)((loop + BAR_MAX - 1) / BAR_MAX);
        if (loop <= BAR_MAX) span = 1;
        if (span > 1) {
            snprintf(loopbuf, sizeof(loopbuf), "%u BAR%s · %u STEP%s  x%u",
                     (unsigned)bars, (bars == 1) ? "" : "S", (unsigned)loop,
                     (loop == 1) ? "" : "S", (unsigned)span);
        } else {
            snprintf(loopbuf, sizeof(loopbuf), "%u BAR%s · %u STEP%s",
                     (unsigned)bars, (bars == 1) ? "" : "S", (unsigned)loop,
                     (loop == 1) ? "" : "S");
        }
        label_set(s_row_what[t], s_t_what[t], sizeof(s_t_what[t]), what);
        lv_obj_set_style_text_color(s_row_what[t], lv_color_hex(tcol), 0);
        label_set(s_row_loop[t], s_t_loop[t], sizeof(s_t_loop[t]), loopbuf);
    }

    /* ═══ Strips: every track's own head repaints from live state ═══ */
    for (int t = 0; t < SEQ_TRACKS; t++) lv_obj_invalidate(s_strip[t]);

    /* ═══ Readout for the track the M1 wheel is on ═══ */
    {
        uint16_t loop = seq_get_track_loop_steps(sel);
        if (loop == 0) loop = 1;
        uint16_t head = seq_get_track_head(sel);
        if (head >= loop) head = (uint16_t)(loop - 1);

        char stepbuf[10], totbuf[64];
        snprintf(stepbuf, sizeof(stepbuf), "%u", (unsigned)(head + 1));
        label_set(s_head_step, s_t_step, sizeof(s_t_step), stepbuf);

        uint8_t bars = seq_get_track_bars(sel);
        uint8_t spb  = (uint8_t)(loop / (bars ? bars : 1));
        if (spb < 1) spb = 1;
        int span = (loop > BAR_MAX) ? (int)((loop + BAR_MAX - 1) / BAR_MAX) : 1;
        if (span > 1) {
            snprintf(totbuf, sizeof(totbuf),
                     "/ %u STEP%s   BAR %u/%u   T%u %s   x%u",
                     (unsigned)loop, loop == 1 ? "" : "S",
                     (unsigned)(head / spb + 1), (unsigned)bars,
                     (unsigned)(sel + 1),
                     seq_get_track_type(sel) == 0 ? "NOTES" : "SAMPLER",
                     (unsigned)span);
        } else {
            snprintf(totbuf, sizeof(totbuf),
                     "/ %u STEP%s   BAR %u/%u   T%u %s",
                     (unsigned)loop, loop == 1 ? "" : "S",
                     (unsigned)(head / spb + 1), (unsigned)bars,
                     (unsigned)(sel + 1),
                     seq_get_track_type(sel) == 0 ? "NOTES" : "SAMPLER");
        }
        label_set(s_head_total, s_t_total, sizeof(s_t_total), totbuf);
        lv_obj_set_style_text_color(s_head_step,
            lv_color_hex(tr == SEQ_TRANSPORT_STOP ? C_ICE : C_WHITE), 0);

        char stbuf[48];
        if (tr == SEQ_TRANSPORT_REC) {
            snprintf(stbuf, sizeof(stbuf), "REC - press keys");
        } else if (tr == SEQ_TRANSPORT_PLAY) {
            snprintf(stbuf, sizeof(stbuf), "PLAY");
        } else {
            char info[32];
            seq_format_step_info(info, sizeof(info));
            snprintf(stbuf, sizeof(stbuf), "AT STEP: %s", info);
        }
        label_set(s_status, s_t_status, sizeof(s_t_status), stbuf);
        lv_obj_set_style_text_color(s_status,
            lv_color_hex(tr == SEQ_TRANSPORT_REC ? C_REC : C_TITLE), 0);
        label_set(s_hint, s_t_hint, sizeof(s_t_hint),
                  "AUX2 PLAY  AUX3 REC  2xAUX1/2/3 FX/TRK/MST");
    }

    refresh_popups();
}
