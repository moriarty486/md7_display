/*
 * ui_mode_nav.c — Fn mode-navigation overlay
 *
 * Semi-transparent overlay stacked above all pages. A teal selection bar
 * glides between rows as M0 turns (eased, not a per-notch jump); releasing
 * Fn makes synthesizer_app.c jump to the highlighted mode.
 */
#include "ui_mode_nav.h"
#include "esp_lvgl_port.h"
#include "esp_log.h"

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
    SYNTH_MODE_MUSIC_PLAYER,
    SYNTH_MODE_SETTINGS,
};
#define NAV_MODE_COUNT ((int)(sizeof(s_nav_modes) / sizeof(s_nav_modes[0])))

/* All rows must fit the 142 px screen: 14 + 7 x 18 = 140 px */
#define NAV_ROW_H    18
#define NAV_ROW_Y0   14

#define C_ROW_SEL_BG   0x123A2C   /* selection bar fill */
#define C_ROW_SEL_BOR  0x00FFCC   /* selection bar border */
#define C_TEXT_IDLE    0x7A7F8C
#define C_TEXT_SEL     0x00FFCC

/* Selection-bar tracking.  The bar follows M0's continuous angle, so it
 * moves with the disc between detents instead of hopping row by row; only
 * the wrap (last row -> first row) is animated, because the list is linear
 * on screen and a 6-row teleport would just look like a glitch. */
#define NAV_GLIDE_PERIOD_MS  16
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
    "Sequencer", "Turntable", "Music Player", "Settings"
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

/* Harness hook (Board A console `nv<n>`): log the next `samples` updates so
 * the tracking can be verified without turning M0 by hand. */
void mode_nav_debug_glide(uint16_t samples)
{
    s_glide_log = samples;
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

/* Right-side volume display (blank area next to the bars) */
static lv_obj_t *s_vol_kind = NULL;  /* "SPK" / "HP" / "USB" */
static lv_obj_t *s_vol_val  = NULL;  /* "80%" */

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
    lv_obj_set_y(s_hl, NAV_ROW_Y0 +
                       (lv_coord_t)(s_glide_pos * NAV_ROW_H +
                                    (s_glide_pos >= 0.0f ? 0.5f : -0.5f)));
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

void mode_nav_page_create(lv_obj_t *parent)
{
    s_page = parent;

    /* No page title: the top row is the hint, in the title slot. */
    lv_obj_t *hint = lv_label_create(parent);
    lv_label_set_text(hint, "M0 mode • M1 volume");
    lv_obj_set_style_text_color(hint, lv_color_hex(C_TEXT_IDLE), 0);
    lv_obj_set_style_text_font(hint, &lv_font_montserrat_14, 0);
    lv_obj_set_pos(hint, 1, -3);

    /* Volume display — right-hand side, in the blank area */
    lv_obj_t *vol_title = lv_label_create(parent);
    lv_label_set_text(vol_title, "VOL");
    lv_obj_set_style_text_color(vol_title, lv_color_hex(C_TEXT_IDLE), 0);
    lv_obj_set_style_text_font(vol_title, &lv_font_montserrat_14, 0);
    lv_obj_set_pos(vol_title, 330, -3);

    s_vol_kind = lv_label_create(parent);
    lv_label_set_text(s_vol_kind, "SPK");
    lv_obj_set_style_text_color(s_vol_kind, lv_color_hex(C_TEXT_SEL), 0);
    lv_obj_set_style_text_font(s_vol_kind, &lv_font_montserrat_14, 0);
    lv_obj_set_pos(s_vol_kind, 310, 16);

    s_vol_val = lv_label_create(parent);
    lv_label_set_text(s_vol_val, "80%");
    lv_obj_set_style_text_color(s_vol_val, lv_color_hex(0xCCCCCC), 0);
    lv_obj_set_style_text_font(s_vol_val, &lv_font_montserrat_14, 0);
    lv_obj_set_pos(s_vol_val, 310, 40);

    /* Selection bar first so it draws behind the row labels; it is the only
     * highlight — rows themselves are transparent text. */
    s_hl = lv_obj_create(parent);
    lv_obj_set_size(s_hl, 140, NAV_ROW_H);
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

    for (int i = 0; i < NAV_MODE_COUNT; i++) {
        lv_obj_t *row = lv_obj_create(parent);
        lv_obj_set_size(row, 140, NAV_ROW_H);  /* 7×18 = 126px, fills to bottom */
        lv_obj_set_pos(row, 4, NAV_ROW_Y0 + i * NAV_ROW_H);
        lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_outline_width(row, 0, 0);
        lv_obj_set_style_shadow_width(row, 0, 0);
        lv_obj_set_style_pad_all(row, 0, 0);
        lv_obj_set_style_radius(row, 0, 0);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_scrollbar_mode(row, LV_SCROLLBAR_MODE_OFF);

        s_labels[i] = lv_label_create(row);
        lv_label_set_text(s_labels[i], s_mode_names[s_nav_modes[i]]);
        lv_obj_set_style_text_color(s_labels[i], lv_color_hex(C_TEXT_IDLE), 0);
        lv_obj_set_style_text_font(s_labels[i], &lv_font_montserrat_14, 0);
        lv_obj_align(s_labels[i], LV_ALIGN_LEFT_MID, 8, 0);
    }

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
    if (!s_page || !s_vol_kind || !s_vol_val) return;
    if (!lvgl_port_lock(0)) return;

    static const char *labels[] = { "SPK", "HP", "USB" };
    static const uint32_t colors[] = { C_TEXT_SEL, 0xFFAA00, 0x4DA6FF };
    if (kind > NAV_VOLUME_USB) kind = NAV_VOLUME_SPK;
    lv_label_set_text(s_vol_kind, labels[kind]);
    lv_obj_set_style_text_color(s_vol_kind,
                                lv_color_hex(colors[kind]), 0);
    lv_label_set_text_fmt(s_vol_val, "%d%%", (int)vol);

    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}

void mode_nav_update_volume_none(void)
{
    if (!s_page || !s_vol_kind || !s_vol_val) return;
    if (!lvgl_port_lock(0)) return;

    lv_label_set_text(s_vol_kind, "-");
    lv_obj_set_style_text_color(s_vol_kind, lv_color_hex(C_TEXT_IDLE), 0);
    lv_label_set_text(s_vol_val, "-");

    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}
