/*
 * ui_mode_nav.c — Fn mode-navigation overlay
 *
 * Semi-transparent overlay stacked above all pages. A teal selection bar
 * glides between rows as M0 turns (eased, not a per-notch jump); releasing
 * Fn makes synthesizer_app.c jump to the highlighted mode.
 */
#include "ui_mode_nav.h"
#include "comm/sound_comm.h"
#include "esp_lvgl_port.h"
#include "esp_log.h"
#include "esp_timer.h"

#include <math.h>

static const char *TAG = "MODE_NAV";

/* Modes offered in the menu, in row order.  Chord mode keeps its enum
 * value, state and motor table, but is not reachable from the menu — the
 * M0 detent count and home angles follow this list, never SYNTH_MODE_COUNT. */
static const synth_mode_t s_nav_modes[] = {
    SYNTH_MODE_FREE_PLAY,
    SYNTH_MODE_LOOPER,
    SYNTH_MODE_BEAT_SAMPLER,
    SYNTH_MODE_SEQUENCER,
    SYNTH_MODE_DJ_MIXER,
    SYNTH_MODE_MIDI,
    SYNTH_MODE_SETTINGS,
};
#define NAV_MODE_COUNT ((int)(sizeof(s_nav_modes) / sizeof(s_nav_modes[0])))

/* All rows must fit the 142 px screen: 7 x 20 = 140 px, so the list starts at
 * the very top edge and the 2 px that remain fall at the bottom, under the
 * last row's descenders where they cannot read as padding.  Starting at y=1
 * left one row of page background above the selection bar, which looks like a
 * black border around the menu. */
#define NAV_ROW_H    20
#define NAV_ROW_Y0   0
#define NAV_ROW_W    190
#define NAV_ROW_X    8
/* Montserrat 22 — 7 rows still fit the panel at a 20 px pitch because the
 * line box (24 px) only overhangs into empty leading. */
#define NAV_ROW_FONT (&lv_font_montserrat_22)

/* Right-hand volume dial, drawn with the same idiom as the turntable platter
 * and the MIDI page's knobs: a ring, an lv_line needle and a hub.  It fills the
 * free half of the panel: the ring is 116 px across (radius 58), which is the
 * largest that still leaves a caption line with room for descenders underneath,
 * centred on x 321 — the middle of the 214..428 area the mode list does not
 * use. */
#define VOL_CX         321
#define VOL_CY         61
#define VOL_R          58
#define VOL_NEEDLE     46
#define VOL_HUB        15
/* One caption line under the circle: the output ("Speaker" / "Headphones" /
 * "USB-Audio") with the percentage beside it. */
#define VOL_FONT       (&lv_font_montserrat_14)
#define VOL_LABEL_Y    (VOL_CY + VOL_R + 3)
#define VOL_LABEL_GAP  7
/* M1's 101 detents span a whole turn, so the needle uses the same full-scale
 * representation: its angle IS the disc's angle.  nav_m1_snap() places the
 * disc at 356 centideg per volume step, i.e. 3.56 degrees per percent. */
#define VOL_DEG_PER_PCT 3.56f
/* Biggest needle step per tick.  A larger step means a bigger box to repaint
 * (the old tip, the new tip and the pivot), and paint cost scales with that
 * box: 40 deg peaked at 70 ms/frame (~15 fps) while 15 deg holds 15 ms
 * (~65 fps) and still covers a whole turn in ~0.25 s. */
#define VOL_NEEDLE_MAX_STEP 15.0f

#define C_ROW_SEL_BG   0x123A2C   /* selection bar fill */
#define C_ROW_SEL_BOR  0x00FFCC   /* selection bar border */
#define C_TEXT_IDLE    0x7A7F8C
#define C_TEXT_SEL     0x00FFCC

/* Selection-bar tracking.  The bar follows M0's continuous angle, so it
 * moves with the disc between detents instead of hopping row by row; only
 * the wrap (last row -> first row) is animated, because the list is linear
 * on screen and a 6-row teleport would just look like a glitch. */
/* The LVGL task sleeps in CONFIG_FREERTOS_HZ ticks (1 tick = 10 ms at 100 Hz),
 * so a 16 ms request is served on 20 ms boundaries.  10 ms is the task's own
 * tick: it is the fastest an LVGL timer can fire here, and it lifts the bar and
 * the needle from ~50 to ~95 updates/s. */
#define NAV_GLIDE_PERIOD_MS  10
/* Row distance that can only be a wrap (never a real drag between frames) */
#define NAV_WRAP_JUMP        ((float)NAV_MODE_COUNT * 0.5f)
/* Wrap ("teleport" last row <-> first row): the list is linear on screen, so
 * the bar has to cross every row.  A fixed-duration smoothstep gives that
 * crossing a proper ease-in/ease-out — an exponential chase lurches off the
 * line at full speed and then crawls.  Duration grows with the distance so a
 * one-row wrap is still snappy. */
#define NAV_WRAP_MIN_MS      120
#define NAV_WRAP_MS_PER_ROW  26
/* Ignore sub-pixel wobble (0.36 px): a disc held on a detent jitters by a
 * few hundredths of a degree, which would otherwise shimmer the bar. */
#define NAV_TRACK_DEADBAND   0.02f

static const char *const s_mode_names[SYNTH_MODE_COUNT] = {
    "Free Play", "Chord", "Drum Looper", "Beat & Sampler",
    "Sequencer", "Turntable", "MIDI / USB", "Settings"
};

static bool         s_active     = false;
static synth_mode_t s_selection  = SYNTH_MODE_FREE_PLAY;
static lv_obj_t    *s_page       = NULL;
static lv_obj_t    *s_hl         = NULL;   /* gliding selection bar */
static lv_obj_t    *s_labels[NAV_MODE_COUNT] = { NULL };
static lv_timer_t  *s_glide      = NULL;
/* Live M0 angle, written from the octave-poll task and consumed by the
 * render timer (LVGL task).  Only plain floats/flags cross the boundary, so
 * no lock is needed for the hand-off. */
static float        s_m0_deg       = 0.0f;
static bool         s_m0_deg_valid = false;
static float        s_glide_pos    = 0.0f;   /* bar position, in rows */
static bool         s_reposition   = true;   /* land on the disc on 1st tick */
static bool         s_wrapping     = false;  /* running a wrap animation */
static float        s_wrap_from    = 0.0f;
static float        s_wrap_to      = 0.0f;
static uint32_t     s_wrap_start   = 0;      /* lv_tick_get() at wrap start */
static uint32_t     s_wrap_ms      = NAV_WRAP_MIN_MS;
static uint16_t     s_glide_log    = 0;      /* harness: samples left to log */
static uint16_t     s_needle_log   = 0;      /* harness: needle timing samples */
static uint16_t     s_needle_n     = 0;      /* updates in the current window */
static uint32_t     s_needle_prev  = 0;      /* lv_tick_get() of the last tick */
static uint32_t     s_needle_start = 0;      /* lv_tick_get() of the first sample */
static uint32_t     s_needle_max_dt = 0;
static uint32_t     s_bar_moves    = 0;      /* bar repositioning inside window */

/* Harness hook (Board A console `nv<n>`): log the next `samples` updates so
 * the tracking can be verified without turning M0 by hand. */
void mode_nav_debug_glide(uint16_t samples)
{
    s_glide_log = samples;
}

/* Harness hook (`nl<n>`): log the next `samples` glide ticks as
 * "needle dt=<ms> deg=<angle>" so the needle's real update rate can be
 * measured on the panel. */
void mode_nav_debug_needle(uint16_t samples)
{
    if (samples < 2) samples = 2;
    s_needle_n     = 0;
    s_bar_moves    = 0;
    s_needle_log   = samples;
}

/* Live position of the M0 disc (degrees, 0..360).  Called ~50 Hz from the
 * octave-poll task with every status frame, snapped or not. */
void mode_nav_track_angle(float m0_deg)
{
    if (!(m0_deg >= 0.0f && m0_deg < 360.0f)) {
        /* Written so a NaN (bad frame) cannot poison the bar position. */
        s_m0_deg_valid = false;
        return;
    }
    s_m0_deg       = m0_deg;
    s_m0_deg_valid = true;
}

uint8_t mode_nav_visible_count(void)
{
    return (uint8_t)NAV_MODE_COUNT;
}

synth_mode_t mode_nav_mode_at(uint8_t index)
{
    if (index >= NAV_MODE_COUNT) return s_nav_modes[0];
    return s_nav_modes[index];
}

int8_t mode_nav_index_of(synth_mode_t mode)
{
    for (int i = 0; i < NAV_MODE_COUNT; i++) {
        if (s_nav_modes[i] == mode) return (int8_t)i;
    }
    return -1;
}

/* Right-side volume dial */
static lv_obj_t *s_vol_ring   = NULL;
static lv_obj_t *s_vol_needle = NULL;
static lv_obj_t *s_vol_hub    = NULL;
static lv_obj_t *s_vol_kind   = NULL;  /* Speaker / Headphones / USB-Audio */
static lv_obj_t *s_vol_val    = NULL;  /* "80%" */
static lv_point_precise_t s_vol_pts[2];
/* Needle angles in degrees from 12 o'clock; written by the poll task (a plain
 * float hand-off, no lock) and chased by the glide timer inside the LVGL
 * task, so a fast M1 sweep reads as one motion instead of discrete steps. */
static bool  s_vol_track  = false;   /* the highlighted mode has a volume */
static float s_vol_target = 0.0f;
static float s_vol_drawn  = -1000.0f;

/* Point the needle at `deg` (0 = straight up).
 *
 * Only the pixels the needle leaves and enters are invalidated.  Repainting
 * the whole dial every tick meant invalidating 116x116 px — 22 % of the
 * panel — and with the 80 MHz blocking flush the LVGL task could only manage
 * one needle frame per 55-80 ms (~15 fps), which is what made the sweep look
 * frozen.  The union of the old tip, the new tip and the pivot is a few
 * hundred px, and the ring underneath is only redrawn inside that box.
 *
 * Coordinates are absolute: this page is created at (0,0) and fills the
 * screen, so dial-local + (VOL_CX - VOL_R, VOL_CY - VOL_R) is page space. */
#define VOL_NEEDLE_PAD  3   /* 4 px stroke (2 px each side) + 1 px AA */

static lv_coord_t s_tip_x = VOL_R;             /* last drawn tip, local */
static lv_coord_t s_tip_y = VOL_R - VOL_NEEDLE;

static void vol_needle_place(float deg)
{
    if (!s_vol_needle) return;

    float rad = deg * 0.017453293f;
    lv_coord_t tip_x = (lv_coord_t)lroundf(VOL_R + sinf(rad) * VOL_NEEDLE);
    lv_coord_t tip_y = (lv_coord_t)lroundf(VOL_R - cosf(rad) * VOL_NEEDLE);

    lv_coord_t x0 = LV_MIN(VOL_R, LV_MIN(tip_x, s_tip_x));
    lv_coord_t x1 = LV_MAX(VOL_R, LV_MAX(tip_x, s_tip_x));
    lv_coord_t y0 = LV_MIN(VOL_R, LV_MIN(tip_y, s_tip_y));
    lv_coord_t y1 = LV_MAX(VOL_R, LV_MAX(tip_y, s_tip_y));

    lv_area_t a;
    a.x1 = VOL_CX - VOL_R + x0 - VOL_NEEDLE_PAD;
    a.y1 = VOL_CY - VOL_R + y0 - VOL_NEEDLE_PAD;
    a.x2 = VOL_CX - VOL_R + x1 + VOL_NEEDLE_PAD;
    a.y2 = VOL_CY - VOL_R + y1 + VOL_NEEDLE_PAD;
    lv_obj_invalidate_area(s_page, &a);

    s_tip_x = tip_x;
    s_tip_y = tip_y;
    s_vol_pts[1].x = tip_x;
    s_vol_pts[1].y = tip_y;
    /* set_points invalidates the line's own (shrunken) bounds; the area above
     * covers the pixels it is vacating. */
    lv_line_set_points_mutable(s_vol_needle, s_vol_pts, 2);
}

/* Point the needle at `deg` without touching existing pixels (first paint). */
static void vol_needle_seat(float deg)
{
    if (!s_vol_needle) return;
    float rad = deg * 0.017453293f;
    s_tip_x = (lv_coord_t)lroundf(VOL_R + sinf(rad) * VOL_NEEDLE);
    s_tip_y = (lv_coord_t)lroundf(VOL_R - cosf(rad) * VOL_NEEDLE);
    s_vol_pts[1].x = s_tip_x;
    s_vol_pts[1].y = s_tip_y;
    lv_line_set_points_mutable(s_vol_needle, s_vol_pts, 2);
    lv_obj_invalidate(s_vol_ring);
}

/* Follow M1's own angle.  The nav disc maps volume to angle linearly
 * (nav_m1_snap() drives vol * 356 centideg), so the needle can ride the
 * encoder instead of waiting for the next whole notch — turning M1 then moves
 * the needle the way the platter's bar follows M0. */
/* Aim the needle at `deg` without letting it teleport across the dial.  100 %
 * sits at 356° and 0 % at 0°/360°, so the two ends are neighbours on the disc
 * but opposite ends of the needle's travel: taking the raw angle would swing
 * the needle a full turn the instant the volume crossed between them.  The
 * target is therefore unwrapped to whichever whole turn is nearest what is
 * already drawn, so the needle advances through the join instead of jumping. */
static void vol_aim(float deg)
{
    if (s_vol_drawn > -900.0f) {          /* not placed yet: nothing to unwrap */
        while (deg - s_vol_drawn > 180.0f)  deg -= 360.0f;
        while (deg - s_vol_drawn < -180.0f) deg += 360.0f;
    }
    s_vol_target = deg;
}

void mode_nav_track_volume_angle(float m1_deg)
{
    if (!s_vol_track || !(m1_deg >= 0.0f && m1_deg < 360.0f)) return;
    /* 356 centideg per volume step, so 100 % sits at 356°.  The disc parks a
     * fraction short of a full turn on the 0 % detent, so anything in the
     * last few degrees is the 0 % end, not 101 %. */
    vol_aim(m1_deg > 358.0f ? m1_deg - 360.0f : m1_deg);
}

/* ── Live selection bar ──
 *  Runs in the LVGL task (created by mode_nav_page_create), so it may touch
 *  objects directly.  It tracks M0's angle every tick and only invalidates
 *  the bar while it actually moves. */
static void nav_glide_cb(lv_timer_t *timer)
{
    (void)timer;
    if (!s_hl) return;

    float pos;
    if (s_m0_deg_valid) {
        /* Whole detent grid in rows: notch N is centred on row N, so the
         * bar is exactly under the disc's detent when the disc sits on one
         * and between rows while it is dragged. */
        const float step = 360.0f / (float)NAV_MODE_COUNT;
        pos = s_m0_deg / step;
        /* Angles just below 360° belong to the FIRST row's detent: the
         * notch wraps at count-0.5, and a disc parked on row 0's detent
         * rests a fraction short of 360 (measured 359.9°).  Mapping that to
         * the last row would leave the bar at the bottom while the text
         * highlights row 0.  There is no room above the first row to draw
         * the half detent, so it rests on row 0. */
        if (pos >= (float)NAV_MODE_COUNT - 0.5f) pos -= (float)NAV_MODE_COUNT;
        if (pos < 0.0f) pos = 0.0f;
    } else {
        int8_t idx = mode_nav_index_of(s_selection);
        pos = (float)(idx >= 0 ? idx : 0);
    }

    if (s_reposition) {
        /* First tick after the overlay opened: land on the disc instead of
         * sweeping there from the previous session's position. */
        s_glide_pos  = pos;
        s_wrapping   = false;
        s_reposition = false;
    } else if (s_wrapping) {
        /* Retarget every tick: if the disc keeps turning through the wrap
         * the ride ends where the knob really is, and if it comes back the
         * bar eases back instead of snapping out of the sweep. */
        s_wrap_to = pos;
        float t = (float)(uint32_t)(lv_tick_get() - s_wrap_start) /
                  (float)s_wrap_ms;
        if (t >= 1.0f) {
            s_glide_pos = s_wrap_to;
            s_wrapping  = false;
        } else {
            float k = t * t * (3.0f - 2.0f * t);      /* smoothstep */
            s_glide_pos = s_wrap_from + (s_wrap_to - s_wrap_from) * k;
        }
    } else {
        float delta = pos - s_glide_pos;
        if (delta > NAV_WRAP_JUMP || delta < -NAV_WRAP_JUMP) {
            /* Last row <-> first row: animate instead of teleporting. */
            s_wrapping   = true;
            s_wrap_from  = s_glide_pos;
            s_wrap_to    = pos;
            s_wrap_start = lv_tick_get();
            float rows   = delta < 0.0f ? -delta : delta;
            s_wrap_ms    = NAV_WRAP_MIN_MS +
                           (uint32_t)(rows * (float)NAV_WRAP_MS_PER_ROW);
        } else if (delta > NAV_TRACK_DEADBAND || delta < -NAV_TRACK_DEADBAND) {
            s_glide_pos = pos;                        /* realtime tracking */
        }
    }

    if (s_glide_log) {
        s_glide_log--;
        ESP_LOGI(TAG, "track deg=%.1f pos=%.2f y=%d", (double)s_m0_deg,
                 (double)s_glide_pos,
                 (int)(NAV_ROW_Y0 + s_glide_pos * NAV_ROW_H));
    }
    /* Rounded, not truncated: rows are 18 px apart, so integer positions
     * would bias the bar one pixel towards the top. */
    lv_coord_t bar_y = NAV_ROW_Y0 +
                       (lv_coord_t)(s_glide_pos * NAV_ROW_H +
                                    (s_glide_pos >= 0.0f ? 0.5f : -0.5f));
    if (s_needle_log && lv_obj_get_y(s_hl) != bar_y) s_bar_moves++;
    lv_obj_set_y(s_hl, bar_y);

    /* Volume needle: eases toward the latest level every tick, so it sweeps
     * rather than jumping when M1 is turned quickly. */
    if (s_vol_needle) {
        uint32_t tick_now = lv_tick_get();
        if (s_vol_drawn < -900.0f) {
            s_vol_drawn = s_vol_target;      /* first tick: land, don't sweep */
            vol_needle_seat(s_vol_drawn);
        } else {
            float d = s_vol_target - s_vol_drawn;
            if (fabsf(d) < 0.2f) {
                if (d != 0.0f) {
                    s_vol_drawn = s_vol_target;
                    vol_needle_place(s_vol_drawn);
                }
                /* Both angles are unwrapped, so they can accumulate whole
                 * turns; fold them back once the needle is at rest. */
                if (s_vol_drawn >= 360.0f || s_vol_drawn < 0.0f) {
                    float t = s_vol_drawn >= 360.0f ? 360.0f : -360.0f;
                    s_vol_drawn  -= t;
                    s_vol_target -= t;
                }
            } else {
                /* Cap the per-tick step so a big swing (crossing 100 %→0 %)
                 * sweeps round the dial in a visible arc rather than a blur,
                 * and so each frame only repaints a small box. */
                float step = d * 0.45f;
                if (step >  VOL_NEEDLE_MAX_STEP) step =  VOL_NEEDLE_MAX_STEP;
                if (step < -VOL_NEEDLE_MAX_STEP) step = -VOL_NEEDLE_MAX_STEP;
                s_vol_drawn += step;
                vol_needle_place(s_vol_drawn);
            }
        }
        /* Framerate probe: accumulate, then log ONE line.  Logging per tick
         * would itself cost ~4 ms of console UART per sample and dominate
         * what it is trying to measure. */
        if (s_needle_log) {
            uint32_t dt = tick_now - s_needle_prev;
            if (s_needle_n == 0) {
                s_needle_start = tick_now - dt;   /* cover this interval */
                s_needle_max_dt = 0;
            }
            if (dt > s_needle_max_dt) s_needle_max_dt = dt;
            s_needle_n++;
            if (--s_needle_log == 0) {
                uint32_t span = tick_now - s_needle_start;
                uint32_t rate10 = span ? (s_needle_n * 10000ul / span) : 0;
                ESP_LOGI(TAG, "needle: %lu updates in %lu ms (%lu.%01lu/s), "
                         "worst dt %lu ms, bar moves %lu",
                         (unsigned long)s_needle_n, (unsigned long)span,
                         (unsigned long)(rate10 / 10),
                         (unsigned long)(rate10 % 10),
                         (unsigned long)s_needle_max_dt,
                         (unsigned long)s_bar_moves);
            }
        }
        s_needle_prev = tick_now;
    }
}

/* ── Repaint row label colours for current selection ──
 *  The moving bar carries the background, so only the text colour changes.
 *  Callers run from the octave-poll task (no LVGL lock held). */
static void nav_refresh(void)
{
    if (!s_page) return;
    int8_t idx = mode_nav_index_of(s_selection);
    if (!lvgl_port_lock(0)) return;

    for (int i = 0; i < NAV_MODE_COUNT; i++) {
        lv_obj_set_style_text_color(s_labels[i],
                                    lv_color_hex(i == idx ? C_TEXT_SEL
                                                          : C_TEXT_IDLE), 0);
    }

    lvgl_port_unlock();

    /* Wake the LVGL task so the glide and the label colours render
     * immediately instead of waiting for the next refresh tick. */
    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
}

/* Lay the output name and the percentage out as one centred group under the
 * dial.  Sizing each label from its measured text keeps the pair centred
 * whatever the value reads ("0%" .. "100%") and keeps long names such as
 * "Headphones" on one line — a fixed box would wrap them. */
static void vol_labels_place(void)
{
    if (!s_vol_kind || !s_vol_val) return;

    lv_point_t kt = { 0, 0 }, vt = { 0, 0 };
    lv_txt_get_size(&kt, lv_label_get_text(s_vol_kind), VOL_FONT,
                    0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    lv_txt_get_size(&vt, lv_label_get_text(s_vol_val), VOL_FONT,
                    0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);

    lv_coord_t total = kt.x + VOL_LABEL_GAP + vt.x;
    lv_coord_t x0    = VOL_CX - total / 2;

    lv_obj_set_style_text_align(s_vol_kind, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(s_vol_kind, kt.x + 2);
    lv_label_set_long_mode(s_vol_kind, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_pos(s_vol_kind, x0, VOL_LABEL_Y);

    lv_obj_set_style_text_align(s_vol_val, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(s_vol_val, vt.x + 2);
    lv_label_set_long_mode(s_vol_val, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_pos(s_vol_val, x0 + kt.x + VOL_LABEL_GAP, VOL_LABEL_Y);
}

void mode_nav_page_create(lv_obj_t *parent)
{
    s_page = parent;

    /* ── Volume dial ──
     * The level is a needle now, not a pair of text lines: ring, needle and
     * hub, with the transport kind and percentage tucked to its left and
     * "VOL" centred under the circle. */
    s_vol_ring = lv_obj_create(parent);
    lv_obj_set_size(s_vol_ring, VOL_R * 2, VOL_R * 2);
    lv_obj_set_pos(s_vol_ring, VOL_CX - VOL_R, VOL_CY - VOL_R);
    lv_obj_set_style_radius(s_vol_ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(s_vol_ring, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_vol_ring, 2, 0);
    lv_obj_set_style_border_color(s_vol_ring, lv_color_hex(0x46505E), 0);
    lv_obj_set_style_pad_all(s_vol_ring, 0, 0);
    lv_obj_clear_flag(s_vol_ring, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(s_vol_ring, LV_SCROLLBAR_MODE_OFF);

    s_vol_pts[0].x = VOL_R;
    s_vol_pts[0].y = VOL_R;
    s_vol_pts[1].x = VOL_R;
    s_vol_pts[1].y = VOL_R - VOL_NEEDLE;

    s_vol_needle = lv_line_create(parent);
    lv_obj_set_pos(s_vol_needle, VOL_CX - VOL_R, VOL_CY - VOL_R);
    lv_obj_set_size(s_vol_needle, VOL_R * 2, VOL_R * 2);
    lv_obj_clear_flag(s_vol_needle, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(s_vol_needle, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_line_width(s_vol_needle, 4, 0);
    lv_obj_set_style_line_rounded(s_vol_needle, true, 0);
    lv_obj_set_style_line_color(s_vol_needle, lv_color_hex(C_TEXT_SEL), 0);
    lv_line_set_points_mutable(s_vol_needle, s_vol_pts, 2);

    s_vol_hub = lv_obj_create(parent);
    lv_obj_set_size(s_vol_hub, VOL_HUB, VOL_HUB);
    lv_obj_set_pos(s_vol_hub, VOL_CX - VOL_HUB / 2, VOL_CY - VOL_HUB / 2);
    lv_obj_set_style_radius(s_vol_hub, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_vol_hub, lv_color_hex(C_TEXT_SEL), 0);
    lv_obj_set_style_bg_opa(s_vol_hub, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_vol_hub, 0, 0);
    lv_obj_set_style_pad_all(s_vol_hub, 0, 0);
    lv_obj_clear_flag(s_vol_hub, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(s_vol_hub, LV_SCROLLBAR_MODE_OFF);

    s_vol_kind = lv_label_create(parent);
    lv_label_set_text(s_vol_kind, "Speaker");
    lv_obj_set_style_text_color(s_vol_kind, lv_color_hex(C_TEXT_SEL), 0);
    lv_obj_set_style_text_font(s_vol_kind, VOL_FONT, 0);

    s_vol_val = lv_label_create(parent);
    lv_label_set_text(s_vol_val, "80%");
    lv_obj_set_style_text_color(s_vol_val, lv_color_hex(0xCCCCCC), 0);
    lv_obj_set_style_text_font(s_vol_val, VOL_FONT, 0);
    vol_labels_place();

    /* Selection bar first so it draws behind the row labels; it is the only
     * highlight — rows themselves are transparent text. */
    s_hl = lv_obj_create(parent);
    lv_obj_set_size(s_hl, NAV_ROW_W, NAV_ROW_H);
    lv_obj_set_pos(s_hl, 4, NAV_ROW_Y0);
    lv_obj_set_style_bg_color(s_hl, lv_color_hex(C_ROW_SEL_BG), 0);
    lv_obj_set_style_bg_opa(s_hl, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_hl, 1, 0);
    lv_obj_set_style_border_color(s_hl, lv_color_hex(C_ROW_SEL_BOR), 0);
    lv_obj_set_style_pad_all(s_hl, 0, 0);
    lv_obj_set_style_radius(s_hl, 4, 0);
    lv_obj_set_style_shadow_width(s_hl, 0, 0);
    lv_obj_clear_flag(s_hl, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(s_hl, LV_SCROLLBAR_MODE_OFF);

    const lv_coord_t row_lh = lv_font_get_line_height(NAV_ROW_FONT);

    /* Labels sit straight on the page, not in per-row containers: a row box
     * would clip its label (the 16 px font's line box is taller than the row
     * pitch), which cut the first and last entries in half.  Nothing draws a
     * per-row background — the bar is the highlight — so the containers only
     * ever cost pixels. */
    for (int i = 0; i < NAV_MODE_COUNT; i++) {
        s_labels[i] = lv_label_create(parent);
        lv_label_set_text(s_labels[i], s_mode_names[s_nav_modes[i]]);
        lv_obj_set_style_text_color(s_labels[i], lv_color_hex(C_TEXT_IDLE), 0);
        lv_obj_set_style_text_font(s_labels[i], NAV_ROW_FONT, 0);
        lv_obj_clear_flag(s_labels[i], LV_OBJ_FLAG_CLICKABLE);
        /* Centre the font's line box in the row band: Montserrat 16 reports
         * line_height 18 against a 20 px bar, so the +1 offset is what keeps
         * the text off the bar's top edge. */
        lv_obj_set_pos(s_labels[i], NAV_ROW_X,
                       NAV_ROW_Y0 + i * NAV_ROW_H + (NAV_ROW_H - row_lh) / 2);
    }

    vol_needle_place(s_vol_target);
    s_vol_drawn = s_vol_target;

    s_glide = lv_timer_create(nav_glide_cb, NAV_GLIDE_PERIOD_MS, NULL);
    lv_timer_pause(s_glide);
}

void mode_nav_open(synth_mode_t initial)
{
    s_active    = true;
    /* A mode that is not in the menu (e.g. a persisted Chord mode) has no
     * row to highlight — start the highlight at the first entry. */
    s_selection = (mode_nav_index_of(initial) >= 0) ? initial : s_nav_modes[0];
    /* The bar lands on the disc's current angle on the first render tick
     * (synthesizer_app seeds that angle right after this call). */
    s_reposition = true;
    nav_refresh();

    if (s_page && lvgl_port_lock(0)) {
        nav_glide_cb(NULL);   /* place the bar before the overlay is shown */
        if (s_glide) lv_timer_resume(s_glide);
        lv_obj_remove_flag(s_page, LV_OBJ_FLAG_HIDDEN);
        lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
        lvgl_port_unlock();
    }
}

void mode_nav_close(void)
{
    s_active = false;

    if (s_page && lvgl_port_lock(0)) {
        if (s_glide) lv_timer_pause(s_glide);
        lv_obj_add_flag(s_page, LV_OBJ_FLAG_HIDDEN);
        lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
        lvgl_port_unlock();
    }
}

bool mode_nav_is_active(void)
{
    return s_active;
}

synth_mode_t mode_nav_get_selection(void)
{
    return s_selection;
}

void mode_nav_step(int8_t dir)
{
    int idx = mode_nav_index_of(s_selection);
    if (idx < 0) idx = 0;
    idx += (dir > 0 ? 1 : -1);
    if (idx < 0) idx = NAV_MODE_COUNT - 1;
    if (idx >= NAV_MODE_COUNT) idx = 0;
    s_selection = s_nav_modes[idx];
    nav_refresh();
}

void mode_nav_set_selection(synth_mode_t mode)
{
    if (mode_nav_index_of(mode) < 0) return;   /* hidden from the menu */
    if (s_selection == mode) return;
    s_selection = mode;
    nav_refresh();
}

void mode_nav_update_volume(uint8_t vol, nav_volume_kind_t kind)
{
    if (kind > NAV_VOLUME_USB) kind = NAV_VOLUME_SPK;
    if (vol > 100) vol = 100;

    /* Hand the angle to the render timer first: no lock needed for the float,
     * and a level that arrives while a frame is flushing is not dropped. */
    s_vol_track = true;
    vol_aim((float)vol * VOL_DEG_PER_PCT);

    if (!s_page || !s_vol_kind || !s_vol_val) return;
    if (!lvgl_port_lock(0)) return;

    static const char *labels[] = { "Speaker", "Headphones", "USB-Audio" };
    static const uint32_t colors[] = { C_TEXT_SEL, 0xFFAA00, 0x4DA6FF };
    /* A USB device has been inserted and its stream is still starting: show
     * Loading... (in the USB accent colour) instead of the stale local
     * output name until the switch actually happens. */
    bool usb_loading = sound_comm_usb_audio_is_loading();
    uint8_t shown_kind = usb_loading ? NAV_VOLUME_USB : (uint8_t)kind;
    lv_label_set_text(s_vol_kind, usb_loading ? "Loading..." : labels[kind]);
    lv_obj_set_style_text_color(s_vol_kind,
                                lv_color_hex(colors[shown_kind]), 0);
    /* The needle carries the level, so it takes the same colour as the
     * output the level belongs to. */
    lv_obj_set_style_line_color(s_vol_needle,
                                lv_color_hex(colors[shown_kind]), 0);
    lv_obj_set_style_bg_color(s_vol_hub,
                              lv_color_hex(colors[shown_kind]), 0);
    lv_label_set_text_fmt(s_vol_val, "%d%%", (int)vol);
    vol_labels_place();          /* the group re-centres as the digits change */

    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}

void mode_nav_update_volume_none(void)
{
    /* No volume to show: park the needle at zero and grey it, so the dial
     * reads as "nothing to report" rather than holding a stale level. */
    s_vol_track = false;
    vol_aim(0.0f);                /* 0 % is straight up on this scale */

    if (!s_page || !s_vol_kind || !s_vol_val) return;
    if (!lvgl_port_lock(0)) return;

    lv_label_set_text(s_vol_kind, "-");
    lv_obj_set_style_text_color(s_vol_kind, lv_color_hex(C_TEXT_IDLE), 0);
    lv_obj_set_style_line_color(s_vol_needle, lv_color_hex(C_TEXT_IDLE), 0);
    lv_obj_set_style_bg_color(s_vol_hub, lv_color_hex(C_TEXT_IDLE), 0);
    /* One dash, not "<kind> <value>": there is no level to report, so the
     * percentage slot is emptied instead of doubling the dash. */
    lv_label_set_text(s_vol_val, "");
    vol_labels_place();

    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}
