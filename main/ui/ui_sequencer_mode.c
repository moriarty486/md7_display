/*
 * ui_sequencer_mode.c — 4-track sequencer page (428x142)
 *
 * Layout:
 *   y  0-19  header — transport chip (STOP/PLAY/REC), M0 chip, BPM/TS/mode
 *   y 20-119 four track rows, always visible at once, 25 px apart:
 *              [T#] [type · #patch octave  or  key sounds]      [N BARS]
 *              and, right under the text, that track's own step strip
 *   y 122-141 M1 readout — big step number, loop length, bar position and
 *              what sits on the step under the wheel
 *
 * Colour carries the meaning, so the text can stay short: every track has
 * its own hue and the hue family says what the track is — COOL = NOTES,
 * WARM = SAMPLER (see the two colour tables).  A track's chip, row text,
 * bars text and strip cells all use that one colour, so the four rows read
 * apart at a glance.  Cell brightness is the step's event count (dark =
 * empty, mid = one event, full = several); the head is a frame in white
 * (rolling) or ice (stopped) so the step's own colour stays readable under
 * it, and a step being recorded is red.  The loop length is never printed
 * twice: the strip *is* the step count, so the row only names the bars.
 * A muted track (AUX1 tap) drops its hue for grey — chip, row text and
 * strip cells — and says MUTE next to its bars.
 *
 * One popup panel is reused by all three popups (2x AUX1 = FX,
 * 2x AUX2 = track settings, 2x AUX3 = master settings): M0 picks the
 * item, M1 changes the value, and a single AUX tap closes the popup
 * again (double-tapping another AUX switches straight to that popup).
 */
#include "ui_sequencer_mode.h"
#include "modes/mode_sequencer.h"
#include "modes/mode_sfx.h"          /* sfx_get_patch_name */
#include "esp_lvgl_port.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <stdio.h>
#include <string.h>
#include <stdbool.h>

static volatile bool s_refresh_requested = false;

void seq_page_refresh_locked(void);   /* defined below */

void seq_page_request_refresh(void) { s_refresh_requested = true; }

/* ── Refresh health (seq_ui_stats) ── */
static uint32_t s_ui_calls;        /* refreshes that made it to the panel   */
static uint32_t s_ui_deferrals;    /* times the LVGL lock was busy          */
static int64_t  s_ui_last_us;      /* end of the previous refresh           */
static uint32_t s_ui_max_gap_ms;   /* worst wait between two refreshes      */
static uint32_t s_ui_busy_ms;      /* total time spent inside refresh       */
static uint32_t s_ui_sec_us[5];    /* hdr, rows, strips, readout, popups    */
#define UI_SEC_HDR    0
#define UI_SEC_ROWS   1
#define UI_SEC_STRIP  2
#define UI_SEC_READ   3
#define UI_SEC_POP    4
static uint16_t s_paint_head[SEQ_TRACKS];   /* what the strips last showed   */
static uint16_t s_paint_sig[SEQ_TRACKS];
static uint32_t s_ui_strip_us;     /* strip invalidation                    */
static uint32_t s_ui_pop_us;       /* popup labels                          */

void seq_page_process_deferred(void)
{
    if (!s_refresh_requested) return;
    /* 1 ms, never 0: in esp_lvgl_port a timeout of 0 means portMAX_DELAY, so
     * the old "try-lock" actually parked this task behind the renderer for
     * ~14 ms per refresh — which is what made popup values lag the wheel.
     * On a miss the request stays pending and we retry next tick. */
    if (!lvgl_port_lock(1)) { s_ui_deferrals++; return; }
    s_refresh_requested = false;
    int64_t t0 = esp_timer_get_time();
    seq_page_refresh_locked();
    lvgl_port_unlock();
    int64_t t1 = esp_timer_get_time();
    if (s_ui_last_us) {
        uint32_t gap = (uint32_t)((t0 - s_ui_last_us) / 1000);
        if (gap > s_ui_max_gap_ms) s_ui_max_gap_ms = gap;
    }
    s_ui_last_us = t1;
    s_ui_busy_ms += (uint32_t)((t1 - t0) / 1000);
    s_ui_calls++;
}

void seq_ui_stats(uint32_t *calls, uint32_t *deferrals, uint32_t *max_gap_ms,
                  uint32_t *busy_ms, bool reset)
{
    if (calls)     *calls     = s_ui_calls;
    if (deferrals) *deferrals = s_ui_deferrals;
    if (max_gap_ms) *max_gap_ms = s_ui_max_gap_ms;
    if (busy_ms)   *busy_ms   = s_ui_busy_ms;
    if (reset) {
        s_ui_calls = 0; s_ui_deferrals = 0;
        s_ui_max_gap_ms = 0; s_ui_busy_ms = 0;
        for (int i = 0; i < 5; i++) s_ui_sec_us[i] = 0;
        s_ui_last_us = 0;
    }
}

void seq_ui_section_stats(uint32_t (*sec_us)[5])
{
    if (sec_us) {
        for (int i = 0; i < 5; i++) (*sec_us)[i] = s_ui_sec_us[i];
    }
}

/* ── Colors ── */
#define C_BG          0x060912
#define C_TITLE       0x36F1D0   /* bright mint: what the eye should catch */
#define C_CHIP_BG     0x111A2C
#define C_PLAY        0x54FF8A
#define C_REC         0xFF4A66
#define C_ARM         0xFFB43D
#define C_GRAY        0x93A0B8   /* secondary text — readable, not dim    */
#define C_DIM         0x5A6A88
#define C_WHITE       0xF6FAFF
#define C_SEL_BORDER  0xFFFFFF
#define C_ICE         0x6FD8FF
#define C_CELL_BED    0x121C2E   /* empty step against the panel          */
#define C_MUTE        0x5A6A88   /* muted track: its hue, drained to grey */
#define C_PANEL_BG    0x0A1120
#define C_PANEL_BRD   0x2E3F5E

/* Track colours: one hue per track number, hue family per track type —
 * cool = NOTES (synth), warm = SAMPLER (drum kit). */
static const uint32_t s_trk_notes[SEQ_TRACKS] = {
    0x2BE2FF,   /* T1 cyan   */
    0x8BFF57,   /* T2 lime   */
    0x7C93FF,   /* T3 indigo */
    0xD06BFF,   /* T4 violet */
};
static const uint32_t s_trk_smpl[SEQ_TRACKS] = {
    0xFFC63D,   /* T1 amber  */
    0xFF8A3D,   /* T2 orange */
    0xFF5C7A,   /* T3 rose   */
    0xFF6BD6,   /* T4 pink   */
};

/** Keep `t`/255 of a colour (mixes it towards the black background). */
static uint32_t col_dim(uint32_t c, uint8_t t)
{
    uint32_t r = ((c >> 16) & 0xFF) * t / 255;
    uint32_t g = ((c >> 8)  & 0xFF) * t / 255;
    uint32_t b = ( c        & 0xFF) * t / 255;
    return (r << 16) | (g << 8) | b;
}

static uint32_t track_colour(int t, bool notes)
{
    if (t < 0 || t >= SEQ_TRACKS) return C_GRAY;
    return notes ? s_trk_notes[t] : s_trk_smpl[t];
}

/* ── Geometry ── */
#define HDR_CHIP_Y  1
#define HDR_CHIP_H  19
#define ROW_Y0      20
#define ROW_PITCH   24           /* text + strip + slack, never touching */
#define STRIP_X     32
#define STRIP_W     392          /* all four strips share this track  */
#define STRIP_DY    16
#define STRIP_H     8
#define BAR_MAX     32           /* cells per strip (scaled beyond)   */
#define READOUT_Y   120          /* big digit sits at READOUT_Y - 4    */
#define POP_ROW_Y0  18           /* popup rows: 6 x 16 px               */
#define POP_ROW_DY  16
#define POP_VAL_X   132          /* value column, room for "PATCH" names */
#define POP_VAL_W   212          /* longer names ellipsise here          */
#define POP_HINT_Y  112          /* below the last row, inside the frame */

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
static uint32_t s_row_what_col[SEQ_TRACKS];
static uint32_t s_row_loop_col[SEQ_TRACKS];
static char s_t_what[SEQ_TRACKS][40] = {""};
static char s_t_loop[SEQ_TRACKS][24] = {""};
static uint32_t s_head_step_col;
static uint32_t s_status_col;
static char s_t_step[8]     = "";
static char s_t_total[56]   = "";
static char s_t_status[48]  = "";
static char s_t_pop_title[32] = "";
static uint32_t s_pop_name_col[6];
static uint32_t s_pop_value_col[6];
static char s_t_pop_name[6][16] = {""};
static char s_t_pop_value[6][40] = {""};
static char s_t_pop_hint[48] = "";
static uint32_t s_c_play = 0xFFFFFFFF;
static uint32_t s_c_m0 = 0xFFFFFFFF;
static uint8_t s_sel_row_cache[SEQ_TRACKS] = {0xFF, 0xFF, 0xFF, 0xFF};
static uint8_t s_sel_popup_cache = 0;

/* ── Helpers ── */

/** Stock patch names carry register/pitch notes — "Juno A83 Drum Booms*
 *  (1 oct. down)" — which do not fit a popup row.  Drop the annotation and
 *  let anything still too long ellipsise. */
static void patch_name_short(uint16_t patch, char *buf, size_t n)
{
    snprintf(buf, n, "%s", sfx_get_patch_name(patch));
    char *cut = strstr(buf, " (");
    if (cut) *cut = '\0';
    size_t len = strlen(buf);
    while (len > 0 && (buf[len - 1] == '*' || buf[len - 1] == ' '))
        buf[--len] = '\0';
}

/** Set a label's text colour only when it actually changes: LVGL invalidates
 *  and re-renders the label on every style write, identical or not, and those
 *  writes were costing milliseconds on every refresh. */
static void label_colour(lv_obj_t *lbl, uint32_t *cache, uint32_t colour)
{
    if (*cache == colour) return;
    *cache = colour;
    lv_obj_set_style_text_color(lbl, lv_color_hex(colour), 0);
}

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

static lv_obj_t *make_label_f(lv_obj_t *parent, lv_coord_t x, lv_coord_t y,
                              uint32_t color, const lv_font_t *font,
                              const char *text)
{
    lv_obj_t *lbl = lv_label_create(parent);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_color(lbl, lv_color_hex(color), 0);
    lv_obj_set_style_text_font(lbl, font ? font : &lv_font_montserrat_12, 0);
    lv_obj_set_pos(lbl, x, y);
    return lbl;
}

static lv_obj_t *make_label(lv_obj_t *parent, lv_coord_t x, lv_coord_t y,
                            uint32_t color, const char *text)
{
    return make_label_f(parent, x, y, color, NULL, text);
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
    if (w < 3) w = 3;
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
    bool muted = seq_track_is_muted(t);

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

        /* One hue per track (cool = NOTES, warm = SAMPLER); brightness is
         * the step's event count, so the strip reads like a little meter.
         * A muted track keeps its shape but loses the hue (and the record
         * red): the row then looks as silent as the track sounds. */
        if (muted) red = false;
        uint32_t base = muted ? C_MUTE
                              : track_colour(t, seq_get_track_type(t) == 0);
        uint32_t step_col = red ? C_REC
                                : col_dim(base, (act == 1) ? 168 : 255);
        uint32_t col = (act == 0 && !red) ? C_CELL_BED : step_col;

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
            dsc.bg_color = lv_color_hex(step_col);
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

    /* ── Header: transport state, what M0 is on, master clock ── */
    s_play_chip = make_chip(parent, 5, HDR_CHIP_Y, 74, HDR_CHIP_H);
    s_play_lbl  = make_label_f(s_play_chip, 0, 0, C_GRAY,
                               &lv_font_montserrat_14, "STOP");
    lv_obj_center(s_play_lbl);

    s_m0_chip = make_chip(parent, 85, HDR_CHIP_Y, 130, HDR_CHIP_H);
    s_m0_lbl  = make_label_f(s_m0_chip, 0, 0, C_TITLE,
                             &lv_font_montserrat_14, "M0 TRACK 1");
    lv_obj_center(s_m0_lbl);

    s_master_lbl = make_label_f(parent, 224, 3, C_WHITE,
                                &lv_font_montserrat_14, "120 BPM 4/4 QNT");

    /* ── Track rows: text + the track's own step strip ── */
    for (int t = 0; t < SEQ_TRACKS; t++) {
        lv_coord_t y = ROW_Y0 + t * ROW_PITCH;

        s_row_chip[t] = make_chip(parent, 4, y, 24, 17);
        char nbuf[4];
        snprintf(nbuf, sizeof(nbuf), "T%d", t + 1);
        lv_obj_t *num = make_label_f(s_row_chip[t], 0, 0, C_WHITE,
                                     &lv_font_montserrat_12, nbuf);
        lv_obj_center(num);

        /* Type · patch · octave on the left, loop length on the right.  The
         * step count is not printed: the strip below *is* the step count. */
        s_row_what[t] = make_label_f(parent, STRIP_X, y, C_GRAY,
                                     &lv_font_montserrat_14, "");
        s_row_loop[t] = make_label_f(parent, 300, y + 2, C_DIM,
                                     &lv_font_montserrat_12, "");
        lv_obj_set_width(s_row_loop[t], 124);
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

    /* ── M1 readout: the step under the wheel, how long the loop is, and
     *    what that step holds (printed in the selected track's colour) ── */
    s_head_step  = make_label_f(parent, 8, READOUT_Y - 4, C_WHITE,
                                &lv_font_montserrat_22, "");
    s_head_total = make_label_f(parent, 46, READOUT_Y + 4, C_GRAY,
                                &lv_font_montserrat_12, "");
    s_status     = make_label_f(parent, 250, READOUT_Y + 4, C_TITLE,
                                &lv_font_montserrat_12, "");
    lv_obj_set_width(s_status, 170);
    lv_obj_set_style_text_align(s_status, LV_TEXT_ALIGN_RIGHT, 0);
    /* A step can hold all 13 keys, so the key list must not wrap out of the
     * panel: one fixed line, ellipsised like the popup values. */
    lv_obj_set_height(s_status, 15);          /* one montserrat_12 line */
    lv_label_set_long_mode(s_status, LV_LABEL_LONG_DOT);

    /* ── Popup (created last → on top) ── */
    lv_obj_t *p = lv_obj_create(parent);
    lv_obj_set_size(p, 352, 132);
    lv_obj_set_pos(p, 38, 6);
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
    s_pop_title = make_label_f(p, 8, 2, C_TITLE, &lv_font_montserrat_14, "");
    /* Rows are read while turning M0, so they use the same 14 px text as the
     * main page instead of the old cramped 12 px. */
    for (int i = 0; i < 6; i++) {
        s_pop_name[i]  = make_label_f(p, 10, POP_ROW_Y0 + i * POP_ROW_DY,
                                      C_GRAY, &lv_font_montserrat_14, "");
        s_pop_value[i] = make_label_f(p, POP_VAL_X, POP_ROW_Y0 + i * POP_ROW_DY,
                                      C_WHITE, &lv_font_montserrat_14, "");
        lv_obj_set_width(s_pop_value[i], POP_VAL_W);
        /* LONG_DOT only clips and dots a line when the height is fixed: with
         * an auto height a long patch/sample name wraps into a second line
         * and prints over the row below. */
        lv_obj_set_height(s_pop_value[i], 16);   /* one montserrat_14 line */
        lv_label_set_long_mode(s_pop_value[i], LV_LABEL_LONG_DOT);
    }
    /* The hint is read as often as the rows, so it gets the same 14 px text
     * and the secondary (not dim) colour. */
    s_pop_hint = make_label_f(p, 10, POP_HINT_Y, C_GRAY,
                              &lv_font_montserrat_14, "");

    for (int t = 0; t < SEQ_TRACKS; t++) {
        s_paint_head[t] = 0xFFFF;      /* nothing drawn yet */
        s_paint_sig[t]  = 0xFF;
    }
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
    label_colour(s_pop_name[row], &s_pop_name_col[row],
                 selected ? C_TITLE : C_GRAY);
    label_colour(s_pop_value[row], &s_pop_value_col[row],
                 selected ? C_WHITE : C_GRAY);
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
    char val[64];          /* "#007 <patch name>" / "C4: WAV 270 <sample>" */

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
                        : "NOTES tracks only  AUX1 tap closes");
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
            /* Number *and* name: "#007 Juno A18 Piano I" — the stock AMY
             * patches are named, so show what the number means. */
            uint16_t patch = seq_get_track_patch(t);
            char pname[48];
            patch_name_short(patch, pname, sizeof(pname));
            snprintf(val, sizeof(val), "#%03u %s", (unsigned)patch, pname);
            popup_row_show(row++, "PATCH", val, item == 2);
            popup_row_active(row);
            snprintf(val, sizeof(val), "%+d", (int)seq_get_track_octave(t));
            popup_row_show(row++, "OCTAVE", val, item == 3);
            popup_row_active(row);
            snprintf(val, sizeof(val), "%u", (unsigned)seq_get_track_volume(t));
            popup_row_show(row++, "VOLUME", val, item == 4);
        } else {
            popup_row_active(row);
            int8_t ak = seq_get_assign_key();
            if (ak >= 0) {
                char snd[48], keyname[8];
                static const char *pc[12] = {"C","C#","D","D#","E","F",
                                             "F#","G","G#","A","A#","B"};
                seq_get_key_sound_desc(t, (uint8_t)ak, snd, sizeof(snd));
                snprintf(keyname, sizeof(keyname), "%s%d",
                         pc[ak % 12], 4 + ak / 12);
                snprintf(val, sizeof(val), "%s: %s", keyname, snd);
            } else {
                snprintf(val, sizeof(val), "press a key");
            }
            popup_row_show(row++, "KEYS", val, item == 2);
            popup_row_active(row);
            snprintf(val, sizeof(val), "%u", (unsigned)seq_get_track_volume(t));
            popup_row_show(row++, "VOLUME", val, item == 3);
        }
        for (; row < 6; row++) popup_hide_row(row);
        label_set(s_pop_hint, s_t_pop_hint, sizeof(s_t_pop_hint),
                  notes ? "M0: item  M1: value  AUX2 tap closes"
                        : "KEYS: a key selects  M1: sounds  AUX2 closes");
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
    int64_t t_watch = esp_timer_get_time();
    seq_transport_t tr = seq_get_transport();
    uint8_t sel = seq_get_selected_track();

    /* ── Transport chip ── */
    bool armed = seq_rec_is_armed();
    const char *ptxt = armed ? "ARMED" :
                       (tr == SEQ_TRANSPORT_REC) ? "REC" :
                       (tr == SEQ_TRANSPORT_PLAY) ? "PLAY" : "STOP";
    uint32_t pcol = armed ? C_ARM :
                    (tr == SEQ_TRANSPORT_REC) ? C_REC :
                    (tr == SEQ_TRANSPORT_PLAY) ? C_PLAY : C_GRAY;
    label_set(s_play_lbl, s_t_play, sizeof(s_t_play), ptxt);
    if (pcol != s_c_play) {
        s_c_play = pcol;
        /* State colour on the chip, near-white text: loud enough to read
         * from across the desk, which the old grey-on-grey was not. */
        lv_obj_set_style_border_color(s_play_chip, lv_color_hex(pcol), 0);
        lv_obj_set_style_border_width(s_play_chip, 2, 0);
        lv_obj_set_style_bg_color(s_play_chip,
            lv_color_hex(tr == SEQ_TRANSPORT_STOP ? C_CHIP_BG
                                                  : col_dim(pcol, 70)), 0);
        lv_obj_set_style_text_color(s_play_lbl, lv_color_hex(C_WHITE), 0);
    }

    /* ── M0 chip ── */
    char m0[24];
    if (seq_m0_in_fx_zone())
        snprintf(m0, sizeof(m0), "M0 FX %s",
                 seq_fx_name(seq_get_selected_fx()));
    else
        snprintf(m0, sizeof(m0), "M0 TRACK %u", sel + 1);
    label_set(s_m0_lbl, s_t_m0, sizeof(s_t_m0), m0);
    /* Mint while the knob picks tracks, warm amber while it picks an FX
     * parameter — the two zones read apart without extra words. */
    uint32_t mcol = seq_m0_in_fx_zone() ? 0xFFB43D : C_TITLE;
    if (mcol != s_c_m0) {
        s_c_m0 = mcol;
        lv_obj_set_style_border_color(s_m0_chip, lv_color_hex(mcol), 0);
        lv_obj_set_style_border_width(s_m0_chip, 2, 0);
        lv_obj_set_style_bg_color(s_m0_chip, lv_color_hex(col_dim(mcol, 55)), 0);
        lv_obj_set_style_text_color(s_m0_lbl, lv_color_hex(mcol), 0);
    }

    /* ── Master line ── */
    char tsbuf[8], mast[40];
    seq_get_ts_str(tsbuf, sizeof(tsbuf));
    snprintf(mast, sizeof(mast), "%u BPM  %s  %s", (unsigned)seq_get_bpm(),
             tsbuf, seq_sampling_is_free() ? "FREE" : "QNT");
    label_set(s_master_lbl, s_t_master, sizeof(s_t_master), mast);

    int64_t t_hdr = esp_timer_get_time();
    s_ui_sec_us[UI_SEC_HDR] += (uint32_t)(t_hdr - t_watch);

    /* ── Track rows: type + loop length only ── */
    for (int t = 0; t < SEQ_TRACKS; t++) {
        bool notes = (seq_get_track_type(t) == 0);
        bool muted = seq_track_is_muted((uint8_t)t);
        uint32_t tcol = track_colour(t, notes);

        uint8_t row_sel = (t == sel) ? 1 : 0;
        uint8_t row_sig = (uint8_t)(row_sel | (muted ? 2 : 0));
        if (s_sel_row_cache[t] != row_sig) {
            s_sel_row_cache[t] = row_sig;
            /* The chip carries the track's own hue: filled + white border
             * while the wheel is on that track, hollow otherwise.  Muting
             * drains the hue so the row reads as silent before any text. */
            uint32_t chip_col = muted ? C_MUTE : tcol;
            lv_obj_set_style_border_color(s_row_chip[t],
                lv_color_hex(row_sel ? C_SEL_BORDER
                                     : col_dim(chip_col, 150)), 0);
            lv_obj_set_style_border_width(s_row_chip[t], row_sel ? 2 : 1, 0);
            lv_obj_set_style_bg_color(s_row_chip[t],
                lv_color_hex(col_dim(chip_col, row_sel ? 90 : 45)), 0);
            lv_obj_set_style_text_color(s_row_chip[t],
                                        lv_color_hex(chip_col), 0);
        }

        char what[40], barbuf[24], loopbuf[32];
        if (notes) {
            snprintf(what, sizeof(what), "NOTES #%03u OCT%+d",
                     (unsigned)seq_get_track_patch((uint8_t)t),
                     (int)seq_get_track_octave((uint8_t)t));
        } else {
            snprintf(what, sizeof(what), "SAMPLER %u KEYS",
                     (unsigned)seq_get_kit_count((uint8_t)t));
        }
        uint8_t bars = seq_get_track_bars((uint8_t)t);
        uint16_t loop = seq_get_track_loop_steps((uint8_t)t);
        int span = (loop > BAR_MAX) ? (int)((loop + BAR_MAX - 1) / BAR_MAX) : 1;
        if (span > 1) {
            snprintf(barbuf, sizeof(barbuf), "%u BARS x%u",
                     (unsigned)bars, (unsigned)span);
        } else {
            snprintf(barbuf, sizeof(barbuf), "%u BAR%s",
                     (unsigned)bars, (bars == 1) ? "" : "S");
        }
        snprintf(loopbuf, sizeof(loopbuf), "%s%s", barbuf, muted ? "  MUTE" : "");
        label_set(s_row_what[t], s_t_what[t], sizeof(s_t_what[t]), what);
        label_colour(s_row_what[t], &s_row_what_col[t],
                     muted ? C_MUTE : tcol);
        label_set(s_row_loop[t], s_t_loop[t], sizeof(s_t_loop[t]), loopbuf);
        label_colour(s_row_loop[t], &s_row_loop_col[t],
                     muted ? C_MUTE : col_dim(tcol, 190));
    }

    int64_t t_rows = esp_timer_get_time();
    s_ui_sec_us[UI_SEC_ROWS] += (uint32_t)(t_rows - t_hdr);

    /* ═══ Strips: repaint a track only when its picture can have changed —
     * head, loop, type or selection.  Invalidating all four on every refresh
     * kept the panel (and the SPI bus) busy for no visible reason. ═══ */
    for (int t = 0; t < SEQ_TRACKS; t++) {
        uint16_t head = seq_get_track_head(t);
        uint16_t sig = (uint16_t)(((uint16_t)seq_get_track_bars(t) << 6) |
                                  (seq_get_track_type(t) << 5) |
                                  (seq_track_is_muted((uint8_t)t) ? 16 : 0) |
                                  (t == sel ? 1 : 0));
        if (head != s_paint_head[t] || sig != s_paint_sig[t] ||
            tr != SEQ_TRANSPORT_STOP) {
            s_paint_head[t] = head;
            s_paint_sig[t]  = sig;
            lv_obj_invalidate(s_strip[t]);
        }
    }
    int64_t t_strip = esp_timer_get_time();
    s_ui_sec_us[UI_SEC_STRIP] += (uint32_t)(t_strip - t_rows);

    /* ═══ Readout for the track the M1 wheel is on ═══ */
    {
        uint16_t loop = seq_get_track_loop_steps(sel);
        if (loop == 0) loop = 1;
        uint16_t head = seq_get_track_head(sel);
        if (head >= loop) head = (uint16_t)(loop - 1);

        uint32_t tcol = track_colour(sel, seq_get_track_type(sel) == 0);

        char stepbuf[10], totbuf[48];
        snprintf(stepbuf, sizeof(stepbuf), "%u", (unsigned)(head + 1));
        label_set(s_head_step, s_t_step, sizeof(s_t_step), stepbuf);
        label_colour(s_head_step, &s_head_step_col, tcol);

        /* Loop length and, on longer loops, where in it we are — the track's
         * type and its bars already stand in its own row above. */
        uint8_t bars = seq_get_track_bars(sel);
        uint8_t spb  = (uint8_t)(loop / (bars ? bars : 1));
        if (spb < 1) spb = 1;
        int span = (loop > BAR_MAX) ? (int)((loop + BAR_MAX - 1) / BAR_MAX) : 1;
        if (bars > 1) {
            snprintf(totbuf, sizeof(totbuf), "/ %u   BAR %u/%u%s",
                     (unsigned)loop, (unsigned)(head / spb + 1),
                     (unsigned)bars, span > 1 ? "   xN" : "");
        } else {
            snprintf(totbuf, sizeof(totbuf), "/ %u%s", (unsigned)loop,
                     span > 1 ? "   xN" : "");
        }
        label_set(s_head_total, s_t_total, sizeof(s_t_total), totbuf);

        /* What is stored on the step under the wheel. */
        char stbuf[48], info[32];
        seq_format_step_info(info, sizeof(info));
        if (armed)
            snprintf(stbuf, sizeof(stbuf), "ARMED - KEY STARTS REC");
        else if (tr == SEQ_TRANSPORT_REC)
            snprintf(stbuf, sizeof(stbuf), "REC");
        else if (info[0] == '\0' || info[0] == '-')
            snprintf(stbuf, sizeof(stbuf), "empty");
        else
            snprintf(stbuf, sizeof(stbuf), "%s", info);
        label_set(s_status, s_t_status, sizeof(s_t_status), stbuf);
        label_colour(s_status, &s_status_col,
                     armed ? C_ARM : tr == SEQ_TRANSPORT_REC ? C_REC : tcol);
    }

    int64_t t_read = esp_timer_get_time();
    s_ui_sec_us[UI_SEC_READ] += (uint32_t)(t_read - t_strip);

    refresh_popups();
    s_ui_sec_us[UI_SEC_POP] += (uint32_t)(esp_timer_get_time() - t_read);
}
