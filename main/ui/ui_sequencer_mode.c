/*
 * ui_sequencer_mode.c — 4-track sequencer page (428x142)
 *
 * Layout:
 *   y  0-19  header — track/FX chip, transport chip (STOP/PLAY/REC), the M1
 *              readout (step / loop length) and the BPM/TS/mode clock
 *   y 22-141 four track rows at 30 px pitch:
 *              [N/S/D #] [#patch  ·  ±n  or  n KEYS] [N BARS] [steps]
 *
 * The chip names the track by what it plays — N1, S2, D3 — so the row never
 * has to spell the type out.
 *
 * Colour carries the meaning, so the text can stay short: every track has
 * its own hue, borrowed from the Drum Looper's voice palette so T1..T4 look
 * the same on both pages.  A track's chip, row text, bars text and strip
 * cells all use that one colour, so the four rows read apart at a glance.
 * The grid follows the Drum Looper: rounded bordered cells on black, mid
 * brightness for one event and full for several, and the step under the
 * head lit in that track's brighter highlight hue — the way the looper
 * marks its current step, no frame needed.  While recording, steps that
 * already hold notes stay in that same bright hue rather than turning
 * white, so the grid keeps the track's colour under the player.  The loop length is never printed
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
#include "ui/ui_paint.h"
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
#define C_REC         0xFF4A66   /* record state: chip and status text    */
#define C_ARM         0xFFB43D
#define C_GRAY        0x93A0B8   /* secondary text — readable, not dim    */
#define C_DIM         0x5A6A88
#define C_WHITE       0xF6FAFF
#define C_SEL_BORDER  0xFFFFFF
/* Grid, copied from the Drum Looper: cells are black with a border and the
 * step under the head is a dark green bed, or the brighter highlight hue
 * when it holds notes (ui_drum_looper.c C_EMPTY / C_BORDER / C_CURRENT_BG). */
#define C_CELL_BED    0x000000   /* empty step                            */
#define C_CELL_BRD    0x334455   /* cell border                           */
#define C_HEAD_BED    0x1E3A2E   /* empty step under the head             */
#define C_BAR_LINE    0xCCCCCC   /* bar separators                        */
#define C_MUTE        0x5A6A88   /* muted track: its hue, drained to grey */
#define C_PANEL_BG    0x0A1120
#define C_PANEL_BRD   0x2E3F5E

/** Keep `t`/255 of a colour (mixes it towards the black background). */
static uint32_t col_dim(uint32_t c, uint8_t t)
{
    uint32_t r = ((c >> 16) & 0xFF) * t / 255;
    uint32_t g = ((c >> 8)  & 0xFF) * t / 255;
    uint32_t b = ( c        & 0xFF) * t / 255;
    return (r << 16) | (g << 8) | b;
}

/* The hues themselves live in mode_sequencer.c: the key LEDs paint with the
 * same table, so a track's colour is the same on screen and on the strip. */
static uint32_t track_colour(int t)
{
    if (t < 0 || t >= SEQ_TRACKS) return C_GRAY;
    return seq_get_track_colour((uint8_t)t);
}

static uint32_t track_light(int t)
{
    if (t < 0 || t >= SEQ_TRACKS) return C_WHITE;
    return seq_get_track_highlight((uint8_t)t);
}

/** One letter for what the track plays — Notes, Sampler, Drums — so the row
 *  only needs "#000" instead of spelling the type out. */
static char track_letter(int t)
{
    switch (seq_get_track_kind((uint8_t)t)) {
    case SEQ_TRACK_KIND_SAMPLER: return 'S';
    case SEQ_TRACK_KIND_DRUM:    return 'D';
    default:                     return 'N';
    }
}

static const char *track_kind_word(int t)
{
    switch (seq_get_track_kind((uint8_t)t)) {
    case SEQ_TRACK_KIND_SAMPLER: return "SAMPLER";
    case SEQ_TRACK_KIND_DRUM:    return "DRUM";
    default:                     return "NOTES";
    }
}

/* ── Geometry ─────────────────────────────────────────────
 * House style, as the Turntable, Looper and MIDI pages do it: an accent
 * title at the top-left with the live state beside it, then the data.  Each
 * track is one row with its text on the LEFT and its step strip on the
 * right, the way the Looper puts voice names beside its grid — that is what
 * lets the strip be 16 px tall instead of the 8 px it was when the text sat
 * above it.  M1's readout keeps the bottom band for the big step number. */
#define HDR_CHIP_Y  2
#define HDR_CHIP_H  18
#define M0_X        2            /* track/FX chip leads the header      */
#define M0_W        76
#define PLAY_X      82
#define PLAY_W      64
#define STEP_X      150          /* step under the wheel, "1" of "1/4"  */
#define STEP_W      30           /* three digits: a 99-bar loop is "/891" */
#define TOTAL_X     182          /* "/4"                                */
#define MASTER_X    300          /* right-aligned master clock          */
#define MASTER_W    126          /* "120 BPM 4/4 QNT" is ~110 px wide   */

#define ROW_Y0      22
#define ROW_PITCH   30           /* four rows now fill 22..141          */
#define ROW_CHIP_X  2
#define ROW_CHIP_W  22
#define ROW_CHIP_H  20
#define ROW_CHIP_DY 5            /* centred in the taller row           */
#define ROW_NAME_X  30
#define ROW_NAME_W  64           /* "#000" (43) / "13 KEYS" (62) at m16  */
/* The octave only shows on NOTES tracks, where the patch column is just
 * "#000" (43 px) — so it starts right after that.  Sampler tracks show
 * "13 KEYS" there and leave the octave column blank. */
#define ROW_OCT_X   76           /* "+0" / "-2" at m16 (20 px)           */
#define ROW_BAR_X   104          /* "1 BAR" (46) / "4 BARS" (60) / "MUTE" at m16 */
#define ROW_BAR_W   62
#define STRIP_X     168
#define STRIP_W     258          /* all four strips share this track     */
#define STRIP_DY    5            /* spans the T-chip, as the looper row  */
#define STRIP_H     20
#define STRIP_MAX_CW 30          /* a short loop keeps cell size, not slugs */
#define BAR_MAX     32           /* cells per strip (scaled beyond)      */
#define STRIP_BARS  4            /* bars the strip shows at once         */

#define POP_W       372
#define POP_H       140          /* y 1..141: the most this screen has  */
#define POP_X       28
#define POP_Y       1
#define POP_ROW_Y0  22           /* popup rows: 6 x 19 px at m16         */
#define POP_ROW_DY  19
#define POP_ROW_H   20           /* one montserrat_16 line               */
#define POP_VAL_X   140          /* value column, room for "PATCH" names */
#define POP_VAL_W   222          /* longer names ellipsise here          */

/* ── Widgets ── */
static lv_obj_t *s_play_chip;
static lv_obj_t *s_play_lbl;
static lv_obj_t *s_m0_chip;
static lv_obj_t *s_m0_lbl;
static lv_obj_t *s_master_lbl;

static lv_obj_t *s_row_chip[SEQ_TRACKS];
static lv_obj_t *s_row_chip_lbl[SEQ_TRACKS];   /* "N1" / "S2" / "D3"      */
static lv_obj_t *s_row_what[SEQ_TRACKS];
static lv_obj_t *s_row_oct[SEQ_TRACKS];
static lv_obj_t *s_row_loop[SEQ_TRACKS];
static lv_obj_t *s_strip[SEQ_TRACKS];    /* custom-drawn step strips    */

static lv_obj_t *s_head_step;      /* big STEP n                    */
static lv_obj_t *s_head_total;     /* / total + bar + track summary  */

/* Single popup panel — rows are reused by every popup (the LVGL pool is
 * too tight for three separate panel trees). */
static lv_obj_t *s_pop_panel;
/* The popup is painted in the colour of the track it belongs to (mint for
 * the master page), so it opens looking like part of that row rather than
 * like a generic dialog. */
static lv_obj_t *s_pop_sel;         /* fill behind the row M0 is on      */
static uint32_t s_pop_accent;       /* = the track's colour              */
static uint32_t s_pop_accent_lit;   /* = its highlight                    */
static uint32_t s_pop_title_col;
static uint32_t s_pop_paint = 0xFFFFFFFFu;   /* accent the panel was styled with */
static lv_obj_t *s_pop_title;
static lv_obj_t *s_pop_name[6];
static lv_obj_t *s_pop_value[6];

/* Repaint caches */
static char s_t_play[8]     = "";
static char s_t_m0[24]      = "";
static char s_t_master[40]  = "";
static uint32_t s_row_what_col[SEQ_TRACKS];
static uint32_t s_row_loop_col[SEQ_TRACKS];
static char s_t_chip[SEQ_TRACKS][4]  = {""};
static char s_t_what[SEQ_TRACKS][40] = {""};
static char s_t_oct[SEQ_TRACKS][12]  = {""};
static char s_t_loop[SEQ_TRACKS][24] = {""};
static uint32_t s_row_oct_col[SEQ_TRACKS];
static uint32_t s_head_step_col;
static char s_t_step[8]     = "";
static char s_t_total[56]   = "";
static char s_t_pop_title[32] = "";
static uint32_t s_pop_name_col[6];
static uint32_t s_pop_value_col[6];
static char s_t_pop_name[6][16] = {""};
static char s_t_pop_value[6][40] = {""};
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
    /* Cells touch, as they do on the Drum Looper's grid — the 1 px border
     * does the separating.  A short loop would otherwise stretch into slabs,
     * so the cell width is capped and the row simply ends sooner. */
    int w = strip_w / n;
    if (w > STRIP_MAX_CW) w = STRIP_MAX_CW;
    if (w < 3) w = 3;
    *cells = n;
    *span  = sp;
    *cw    = w;
}

/** Paint one track's strip straight from the live sequencer state. */
static void strip_paint(lv_obj_t *obj, ui_paint_rect_t rect, void *ctx)
{
    uint8_t t = (uint8_t)(uintptr_t)lv_obj_get_user_data(obj);
    if (t >= SEQ_TRACKS) return;

    uint16_t loop = seq_get_track_loop_steps(t);
    if (loop == 0) loop = 1;
    lv_area_t coords;
    lv_obj_get_coords(obj, &coords);         /* draw coords are absolute */
    lv_coord_t strip_w = lv_area_get_width(&coords);

    uint8_t bars = seq_get_track_bars(t);
    int per_bar = (bars > 0) ? (int)(loop / bars) : (int)loop;
    if (per_bar < 1) per_bar = 1;

    uint16_t head = seq_get_track_head(t);
    if (head >= loop) head = (uint16_t)(loop - 1);

    /* A long loop is shown STRIP_BARS bars at a time, paging with the head:
     * squeezing 99 bars into one strip leaves nothing readable, and the bar
     * under the wheel is the one being edited anyway. */
    int first = 0;
    int win_steps = (int)loop;
    if (bars > STRIP_BARS) {
        first = ((int)(head / per_bar) / STRIP_BARS) * STRIP_BARS * per_bar;
        win_steps = STRIP_BARS * per_bar;
    }

    int n, span, cw;
    strip_layout((uint16_t)win_steps, strip_w, &n, &span, &cw);
    if (n <= 0) return;
    int cursor = (int)((head - first) / span);
    bool muted = seq_track_is_muted(t);

    /* Left-aligned, like the looper's grid: step 1 of every track lands in
     * the same column, so the strips line up across the four rows. */
    int x0 = coords.x1;

    uint32_t base = muted ? C_MUTE : track_colour(t);
    uint32_t light = muted ? C_MUTE : track_light(t);

    lv_draw_rect_dsc_t dsc;
    lv_draw_rect_dsc_init(&dsc);
    dsc.bg_opa       = LV_OPA_COVER;
    dsc.border_width = 1;
    dsc.border_color = lv_color_hex(C_CELL_BRD);
    /* Same rounded-cell look as the Drum Looper's grid, softened as the
     * cells get narrow so a 16-step loop does not turn into pills. */
    dsc.radius       = (cw >= 18) ? 5 : (cw >= 14) ? 3 : 2;

    for (int c = 0; c < n; c++) {
        uint16_t s0 = (uint16_t)(first + c * span);
        uint16_t s1 = (uint16_t)(s0 + span);
        if (s1 > first + win_steps) s1 = (uint16_t)(first + win_steps);
        uint8_t act = 0;
        bool red = false;
        for (uint16_t st = s0; st < s1; st++) {
            uint8_t a = seq_track_step_activity(t, st);
            if (a > act) act = a;
            if (seq_track_step_red(t, st)) red = true;
        }

        /* A muted track keeps its shape but loses the hue (and the record
         * cue): the row then looks as silent as the track sounds. */
        if (muted) red = false;

        /* Brightness is the step's event count, so the strip reads like a
         * little meter; the step under the head takes the looper's brighter
         * highlight hue instead of a frame, which keeps a note visible.
         * While recording, every step holding notes takes that same bright
         * hue: the grid stays the track's colour instead of turning white
         * under the player, and the steps just recorded stand out. */
        bool here = (c == cursor);
        uint32_t col;
        if (red)          col = light;
        else if (act)     col = here ? light : col_dim(base, (act == 1) ? 168 : 255);
        else              col = here ? C_HEAD_BED : C_CELL_BED;

        dsc.bg_color = lv_color_hex(col);

        lv_area_t a;
        a.x1 = (lv_coord_t)(x0 + c * cw);
        a.x2 = a.x1 + cw - 1;
        a.y1 = coords.y1;
        a.y2 = coords.y2;
        rect(ctx, &dsc, &a);
    }

    /* One bright line per bar, exactly as the looper marks its boundaries.
     * The bar length follows the time signature, so it is derived from the
     * loop rather than assumed to be four steps. */
    int bar_cells = per_bar / span;
    if (bar_cells > 0) {
        lv_draw_rect_dsc_t line;
        lv_draw_rect_dsc_init(&line);
        line.bg_color     = lv_color_hex(C_BAR_LINE);
        line.bg_opa       = LV_OPA_COVER;
        line.border_width = 0;
        line.radius       = 0;
        for (int c = bar_cells; c < n; c += bar_cells) {
            lv_area_t a;
            a.x1 = (lv_coord_t)(x0 + c * cw - 1);
            a.x2 = a.x1;
            a.y1 = coords.y1;
            a.y2 = coords.y2;
            rect(ctx, &line, &a);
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

    /* ── Header: the track the wheel is on, transport state, master clock.
     *    No page title: the mode's own name is on the nav screen, and the
     *    space it took is better used by the chips. ── */
    s_m0_chip = make_chip(parent, M0_X, HDR_CHIP_Y, M0_W, HDR_CHIP_H);
    s_m0_lbl  = make_label_f(s_m0_chip, 0, 0, C_TITLE,
                             &lv_font_montserrat_14, "TRACK 1");
    lv_obj_center(s_m0_lbl);

    s_play_chip = make_chip(parent, PLAY_X, HDR_CHIP_Y, PLAY_W, HDR_CHIP_H);
    s_play_lbl  = make_label_f(s_play_chip, 0, 0, C_GRAY,
                               &lv_font_montserrat_14, "STOP");
    lv_obj_center(s_play_lbl);

    s_master_lbl = make_label_f(parent, MASTER_X, 3, C_WHITE,
                                &lv_font_montserrat_14, "120 BPM 4/4 QNT");
    lv_obj_set_width(s_master_lbl, MASTER_W);
    lv_obj_set_style_text_align(s_master_lbl, LV_TEXT_ALIGN_RIGHT, 0);
    /* One line, never wrapped: a fixed width with the default wrap mode
     * pushed "QNT" onto a second line that had no room and got clipped. */
    lv_obj_set_height(s_master_lbl, 18);
    lv_label_set_long_mode(s_master_lbl, LV_LABEL_LONG_MODE_CLIP);

    /* ── Track rows: text + the track's own step strip ── */
    for (int t = 0; t < SEQ_TRACKS; t++) {
        lv_coord_t y = ROW_Y0 + t * ROW_PITCH;

        s_row_chip[t] = make_chip(parent, ROW_CHIP_X, y + ROW_CHIP_DY,
                                  ROW_CHIP_W, ROW_CHIP_H);
        char nbuf[4];
        snprintf(nbuf, sizeof(nbuf), "%c%d", track_letter(t), t + 1);
        s_row_chip_lbl[t] = make_label_f(s_row_chip[t], 0, 0, C_WHITE,
                                         &lv_font_montserrat_14, nbuf);
        lv_obj_center(s_row_chip_lbl[t]);

        /* One row per track, read left to right: which track, what it plays,
         * the octave it is transposed by, how long its loop is, and the loop
         * itself.  The step count is not printed: the strip *is* the count. */
        s_row_what[t] = make_label_f(parent, ROW_NAME_X, y + 6, C_GRAY,
                                     &lv_font_montserrat_16, "");
        lv_obj_set_width(s_row_what[t], ROW_NAME_W);
        /* CLIP alone let "NOTES #000" paint past its box into the octave
         * column; DOT reserves the width and ellipsises the rare long one. */
        lv_label_set_long_mode(s_row_what[t], LV_LABEL_LONG_MODE_DOTS);
        s_row_oct[t] = make_label_f(parent, ROW_OCT_X, y + 6, C_DIM,
                                    &lv_font_montserrat_16, "");
        s_row_loop[t] = make_label_f(parent, ROW_BAR_X, y + 6, C_DIM,
                                     &lv_font_montserrat_16, "");
        lv_obj_set_width(s_row_loop[t], ROW_BAR_W);
        lv_label_set_long_mode(s_row_loop[t], LV_LABEL_LONG_MODE_DOTS);

        s_strip[t] = lv_obj_create(parent);
        lv_obj_set_size(s_strip[t], STRIP_W, STRIP_H);
        lv_obj_set_pos(s_strip[t], STRIP_X, y + STRIP_DY);
        /* The bed is opaque but in the page colour, so the row reads as
         * nothing but its cells: black = a step that is off, page = past the
         * end of the loop.  It cannot be transparent — LVGL skips drawing a
         * fully transparent object, which would skip this draw event. */
        lv_obj_set_style_bg_color(s_strip[t], lv_color_hex(C_BG), 0);
        lv_obj_set_style_bg_opa(s_strip[t], LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(s_strip[t], 0, 0);
        lv_obj_set_style_radius(s_strip[t], 0, 0);
        lv_obj_set_style_pad_all(s_strip[t], 0, 0);
        lv_obj_clear_flag(s_strip[t], LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(s_strip[t], LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_scrollbar_mode(s_strip[t], LV_SCROLLBAR_MODE_OFF);
        lv_obj_set_user_data(s_strip[t], (void *)(uintptr_t)t);
        ui_paint_attach(s_strip[t], strip_paint);
    }

    /* ── M1 readout, on the header line: the step under the wheel, how long
     *    the loop is, and what that step holds (in the track's colour).  It
     *    used to own the bottom band; moving it up gives the four rows the
     *    whole panel, 30 px each instead of 22. ── */
    s_head_step  = make_label_f(parent, STEP_X, 3, C_WHITE,
                                &lv_font_montserrat_14, "");
    lv_obj_set_width(s_head_step, STEP_W);
    lv_obj_set_style_text_align(s_head_step, LV_TEXT_ALIGN_RIGHT, 0);
    /* One line, always: in the default wrap mode a three-digit step broke
     * mid-number and the last digit dropped onto the first track row. */
    lv_obj_set_height(s_head_step, 17);
    lv_label_set_long_mode(s_head_step, LV_LABEL_LONG_MODE_CLIP);
    s_head_total = make_label_f(parent, TOTAL_X, 3, C_DIM,
                                &lv_font_montserrat_14, "");
    lv_obj_set_height(s_head_total, 17);
    lv_label_set_long_mode(s_head_total, LV_LABEL_LONG_MODE_CLIP);

    /* ── Popup (created last → on top) ── */
    lv_obj_t *p = lv_obj_create(parent);
    lv_obj_set_size(p, POP_W, POP_H);
    lv_obj_set_pos(p, POP_X, POP_Y);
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

    /* Selection fill, created before the labels so it stays behind them. */
    s_pop_sel = lv_obj_create(p);
    lv_obj_set_size(s_pop_sel, POP_W - 16, POP_ROW_H - 1);
    lv_obj_set_pos(s_pop_sel, 6, POP_ROW_Y0 - 1);
    lv_obj_set_style_bg_opa(s_pop_sel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_pop_sel, 0, 0);
    lv_obj_set_style_radius(s_pop_sel, 5, 0);
    lv_obj_set_style_pad_all(s_pop_sel, 0, 0);
    lv_obj_clear_flag(s_pop_sel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(s_pop_sel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(s_pop_sel, LV_SCROLLBAR_MODE_OFF);

    s_pop_title = make_label_f(p, 10, 2, C_TITLE, &lv_font_montserrat_16, "");
    /* Every row is 16 px text now that the instruction line is gone: the
     * panel is read at arm's length while turning the wheels, and the hints
     * ("M0: item, M1: value") were on screen permanently. */
    for (int i = 0; i < 6; i++) {
        s_pop_name[i]  = make_label_f(p, 10, POP_ROW_Y0 + i * POP_ROW_DY,
                                      C_GRAY, &lv_font_montserrat_16, "");
        /* A width, or a long row label paints straight over its value. */
        lv_obj_set_width(s_pop_name[i], POP_VAL_X - 14);
        lv_obj_set_height(s_pop_name[i], POP_ROW_H);
        lv_label_set_long_mode(s_pop_name[i], LV_LABEL_LONG_MODE_DOTS);
        s_pop_value[i] = make_label_f(p, POP_VAL_X, POP_ROW_Y0 + i * POP_ROW_DY,
                                      C_WHITE, &lv_font_montserrat_16, "");
        lv_obj_set_width(s_pop_value[i], POP_VAL_W);
        /* LONG_DOT only clips and dots a line when the height is fixed: with
         * an auto height a long patch/sample name wraps into a second line
         * and prints over the row below. */
        lv_obj_set_height(s_pop_value[i], POP_ROW_H);
        lv_label_set_long_mode(s_pop_value[i], LV_LABEL_LONG_DOT);
    }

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
    label_set(s_pop_name[row], s_t_pop_name[row],
              sizeof(s_t_pop_name[row]), name);
    label_set(s_pop_value[row], s_t_pop_value[row],
              sizeof(s_t_pop_value[row]), value);
    /* The row M0 is on reads white-on-colour; the rest stay secondary. */
    label_colour(s_pop_name[row], &s_pop_name_col[row],
                 selected ? C_WHITE : C_GRAY);
    label_colour(s_pop_value[row], &s_pop_value_col[row],
                 selected ? s_pop_accent_lit : C_WHITE);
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

    /* Accent = the track the popup belongs to; the master page has no track
     * of its own and keeps the house mint. */
    bool master = (pop == SEQ_POPUP_MASTER);
    s_pop_accent     = master ? C_TITLE : track_colour(t);
    s_pop_accent_lit = master ? C_TITLE : track_light(t);
    if (s_pop_paint != s_pop_accent) {
        s_pop_paint = s_pop_accent;
        lv_obj_set_style_border_color(s_pop_panel,
                                      lv_color_hex(s_pop_accent), 0);
        lv_obj_set_style_bg_color(s_pop_sel,
            lv_color_hex(col_dim(s_pop_accent, 72)), 0);
    }
    label_colour(s_pop_title, &s_pop_title_col, s_pop_accent_lit);

    /* One fill marks the row M0 is on, so the rows need no ">" marker. */
    lv_coord_t sel_y = (lv_coord_t)(POP_ROW_Y0 + item * POP_ROW_DY - 1);
    if (lv_obj_get_y(s_pop_sel) != sel_y) lv_obj_set_y(s_pop_sel, sel_y);

    if (pop == SEQ_POPUP_FX) {
        char title[32];
        snprintf(title, sizeof(title), "FX - %c%u (%s)", track_letter(t), t + 1,
                 track_kind_word(t));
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
    } else if (pop == SEQ_POPUP_TRACK) {
        char title[32];
        snprintf(title, sizeof(title), "TRACK %c%u", track_letter(t), t + 1);
        label_set(s_pop_title, s_t_pop_title, sizeof(s_t_pop_title), title);
        int row = 0;
        popup_row_active(row);
        snprintf(val, sizeof(val), "%s", track_kind_word(t));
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
            /* Always a real pad: naming it is what makes the row's value
             * readable, and it is the pad M1 is about to change. */
            uint8_t ak = (uint8_t)seq_get_assign_key();
            char snd[48], keyname[8];
            static const char *pc[12] = {"C","C#","D","D#","E","F",
                                         "F#","G","G#","A","A#","B"};
            seq_get_key_sound_desc(t, ak, snd, sizeof(snd));
            snprintf(keyname, sizeof(keyname), "%s%d", pc[ak % 12], 4 + ak / 12);
            snprintf(val, sizeof(val), "%s: %s", keyname, snd);
            popup_row_show(row++, "KEYS", val, item == 2);
            popup_row_active(row);
            snprintf(val, sizeof(val), "%u", (unsigned)seq_get_track_volume(t));
            popup_row_show(row++, "VOLUME", val, item == 3);
        }
        for (; row < 6; row++) popup_hide_row(row);
    } else if (pop == SEQ_POPUP_MASTER) {
        label_set(s_pop_title, s_t_pop_title, sizeof(s_t_pop_title),
                  "MASTER SETTINGS");
        char ts[8];
        snprintf(val, sizeof(val), "%u", (unsigned)seq_get_bpm());
        popup_row_show(0, "BPM 50-180", val, item == 0);
        seq_get_ts_str(ts, sizeof(ts));
        popup_row_show(1, "TIME SIG", ts, item == 1);
        snprintf(val, sizeof(val), "%s",
                 seq_sampling_is_free() ? "FREE PLAY" : "QUANTIZED");
        popup_row_show(2, "SAMPLING", val, item == 2);
        for (int row = 3; row < 6; row++) popup_hide_row(row);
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

    /* ── Track / FX chip: what the M0 wheel is pointing at ── */
    char m0[24];
    if (seq_m0_in_fx_zone())
        snprintf(m0, sizeof(m0), "FX %s", seq_fx_name(seq_get_selected_fx()));
    else
        snprintf(m0, sizeof(m0), "TRACK %u", sel + 1);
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
    snprintf(mast, sizeof(mast), "%u BPM %s %s", (unsigned)seq_get_bpm(),
             tsbuf, seq_sampling_is_free() ? "FREE" : "QNT");
    label_set(s_master_lbl, s_t_master, sizeof(s_t_master), mast);

    int64_t t_hdr = esp_timer_get_time();
    s_ui_sec_us[UI_SEC_HDR] += (uint32_t)(t_hdr - t_watch);

    /* ── Track rows: type + loop length only ── */
    for (int t = 0; t < SEQ_TRACKS; t++) {
        bool notes = (seq_get_track_type(t) == 0);
        bool muted = seq_track_is_muted((uint8_t)t);
        uint32_t tcol = track_colour(t);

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

        /* The chip says what the track plays ("N1"), so the row itself only
         * carries the number — the type word would just repeat it. */
        char chipbuf[4], what[40], octbuf[12], barbuf[24], loopbuf[32];
        snprintf(chipbuf, sizeof(chipbuf), "%c%d", track_letter(t), t + 1);
        label_set(s_row_chip_lbl[t], s_t_chip[t], sizeof(s_t_chip[t]), chipbuf);

        if (notes) {
            snprintf(what, sizeof(what), "#%03u",
                     (unsigned)seq_get_track_patch((uint8_t)t));
            snprintf(octbuf, sizeof(octbuf), "%+d",
                     (int)seq_get_track_octave((uint8_t)t));
        } else {
            /* Sampler and drum tracks have no patch number or transpose, so
             * the column carries the one number they do have. */
            snprintf(what, sizeof(what), "%u KEYS",
                     (unsigned)seq_get_kit_count((uint8_t)t));
            octbuf[0] = '\0';
        }
        uint8_t bars = seq_get_track_bars((uint8_t)t);
        /* Past STRIP_BARS the grid pages four bars at a time, so the column
         * becomes a position: "4/24" is bar 4 of 24, stepping through 5/24,
         * 6/24 … as M1 walks the head.  Shorter loops fit whole and keep
         * naming their length instead. */
        if (bars > STRIP_BARS) {
            uint16_t loop = seq_get_track_loop_steps((uint8_t)t);
            int per_bar = (bars > 0) ? (int)(loop / bars) : (int)loop;
            if (per_bar < 1) per_bar = 1;
            unsigned bar = (unsigned)(seq_get_track_head((uint8_t)t) / per_bar) + 1u;
            snprintf(barbuf, sizeof(barbuf), "%u/%u", bar, (unsigned)bars);
        } else {
            snprintf(barbuf, sizeof(barbuf), "%u BAR%s",
                     (unsigned)bars, (bars == 1) ? "" : "S");
        }
        snprintf(loopbuf, sizeof(loopbuf), "%s", muted ? "MUTE" : barbuf);
        label_set(s_row_what[t], s_t_what[t], sizeof(s_t_what[t]), what);
        label_colour(s_row_what[t], &s_row_what_col[t],
                     muted ? C_MUTE : tcol);
        label_set(s_row_oct[t], s_t_oct[t], sizeof(s_t_oct[t]), octbuf);
        label_colour(s_row_oct[t], &s_row_oct_col[t],
                     muted ? C_MUTE : C_GRAY);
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

        uint32_t tcol = track_colour(sel);

        char stepbuf[10], totbuf[48];
        snprintf(stepbuf, sizeof(stepbuf), "%u", (unsigned)(head + 1));
        label_set(s_head_step, s_t_step, sizeof(s_t_step), stepbuf);
        label_colour(s_head_step, &s_head_step_col, tcol);

        /* Loop length only: the header has one line, and the bar you are in
         * is on the row's bars column.  No "xN" any more — the strip pages
         * four bars at a time, so nothing is compressed to need it. */
        snprintf(totbuf, sizeof(totbuf), "/%u", (unsigned)loop);
        label_set(s_head_total, s_t_total, sizeof(s_t_total), totbuf);

    }

    int64_t t_read = esp_timer_get_time();
    s_ui_sec_us[UI_SEC_READ] += (uint32_t)(t_read - t_strip);

    refresh_popups();
    s_ui_sec_us[UI_SEC_POP] += (uint32_t)(esp_timer_get_time() - t_read);
}
