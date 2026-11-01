/*
 * ui_midi_page.c — MIDI / USB Out page
 *
 * Split down the middle: the settings list takes the left half, the two knobs
 * take the right half as large dials with needles, drawn the same way the
 * turntable draws its platter.
 *
 * Everything is text:
 *   - BT / USB / CH rows show their state/level as a word or number;
 *   - each dial carries what its knob is set to (role on the first line, PC
 *     action on the second), so the role/PC rows themselves stay plain labels.
 *
 * Two constraints shape this file:
 *  - The LVGL pool on this board runs near 90 %.  Objects are kept few and
 *    cheap (no per-row containers, no per-pixel widgets) because an allocation
 *    failure during a redraw does not fail cleanly — draw_buf_flush() spins on
 *    the missing draw task and the watchdog resets the board.
 *  - Rotating an object (transform_rotation) allocates an off-screen layer per
 *    redraw and is the other way to trigger that hang, so each needle is an
 *    lv_line with a caller-owned point array in a fixed dial-sized frame.
 */
#include "ui_midi_page.h"
#include "esp_lvgl_port.h"
#include "esp_timer.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define TT_ACCENT   0x00FFCC
#define TT_DIM_TEXT 0x7A7F8C
#define TT_LOCKED   0x3E434E   /* greyed-out row: unavailable this way */
#define TT_DIM_LINE 0x46505E
#define TT_NEEDLE   0xB8C2D0
#define TT_VALUE    0xB8C2D0   /* an idle value reads as plain text */

#define ROW_H        18
#define ROW_Y0       15
#define ROW_NAME_X   4
#define ROW_VAL_W    92

/* Right half: x 214..428 (centre 321).  Two dials fill it, centred, with the
 * captions tucked right under the circles.  The dial+caption block is 122 px
 * of ink on a 142 px panel, so the circle centre sits at 56 to leave the same
 * 10 px above the ring as below the last caption line. */
#define HALF_X       214
#define DIAL_R       48
#define DIAL0_CX     268
#define DIAL1_CX     374
#define DIAL_CY      56
#define NEEDLE_LEN   41
#define NEEDLE_W     4
#define HUB_D        13

#define CAP_W        108
#define CAP_ROLE_Y   105        /* 1 px under the circle */
#define CAP_PC_Y     119

/* Needles are animated by an LVGL timer, not by the poll task: the timer runs
 * inside the LVGL task (lock already held), so a frame is never dropped just
 * because the renderer happened to be busy.  The period must divide the
 * LVGL task's 10 ms tick (CONFIG_FREERTOS_HZ=100), otherwise a 16 ms request
 * is served on 20 ms boundaries and the needle visibly stutters against the
 * 50 Hz angle feed. */
#define NEEDLE_TIMER_MS  10
#define NEEDLE_STEP_DEG  0.05f
/* Board B reports shaft angles every ~20 ms.  Drawing straight onto each
 * sample makes the needle step at 50 Hz; easing toward the sample on every
 * tick spreads the same motion over ~95 frames/s and looks continuous. */
#define NEEDLE_EASE      0.45f
#define NEEDLE_SNAP_DEG  0.25f

typedef struct {
    lv_obj_t *ring;
    lv_obj_t *needle;
    lv_obj_t *role_lbl;
    lv_obj_t *pc_lbl;
    lv_point_precise_t pts[2];
} dial_t;

static lv_obj_t *s_names[MIDI_ROW_COUNT];
static lv_obj_t *s_values[MIDI_ROW_COUNT];
static lv_obj_t *s_title;
static dial_t    s_dials[2];

/* Angle targets written by the poll task, consumed by the needle timer that
 * runs inside the LVGL task. */
static float s_target_deg[2];
static float s_drawn_deg[2] = { -1000.0f, -1000.0f };

static midi_page_view_t s_shown;
static bool     s_have_shown;
static int64_t  s_last_angle_us;

const char *midi_motor_law_name(uint8_t law)
{
    switch (law) {
    case MIDI_MOTOR_DETENT_101: return "Detents 101";
    case MIDI_MOTOR_DETENT_9:   return "Detents 9";
    case MIDI_MOTOR_FREE:       return "Free spin";
    case MIDI_MOTOR_SPRING:     return "Spring return";
    case MIDI_MOTOR_CLICKS_24:  return "Clicks 24";
    default:                    return "Detents 101";
    }
}

const char *midi_pc_action_name(uint8_t action)
{
    switch (action) {
    case MIDI_PC_OFF:      return "Off";
    case MIDI_PC_WHEEL:    return "Scroll Y";
    case MIDI_PC_SCROLL_X: return "Scroll X";
    case MIDI_PC_POINTER:  return "Pointer X";
    case MIDI_PC_CC_VOL:   return "MIDI CC7";
    default:               return "Off";
    }
}

/* ── Dials ─────────────────────────────────────── */
static void dial_place(dial_t *d, float deg)
{
    if (!d->needle) return;
    float rad = (deg - 90.0f) * 0.017453293f;   /* 0 deg = 12 o'clock */
    d->pts[1].x = (lv_coord_t)lroundf(DIAL_R + cosf(rad) * NEEDLE_LEN);
    d->pts[1].y = (lv_coord_t)lroundf(DIAL_R + sinf(rad) * NEEDLE_LEN);

    /* Repaint the dial's own square: computing a swept wedge from the line's
     * page coordinates double-counts the object offset (lv_line re-seats
     * itself on its point bounding box), which left needles stale. */
    lv_obj_invalidate(d->ring);
}

/* `line` is the caption the selected row edits: 0 = the knob's feel (the
 * "Control" row), 1 = the PC action (the "Feature" row), -1 = no row of this
 * knob is selected.  Only that line takes the accent; the other one is greyed
 * out so it is obvious which of the two values the keys will change. */
static void dial_highlight(dial_t *d, bool active, int line)
{
    if (!d->ring) return;
    lv_obj_set_style_border_color(d->ring,
        lv_color_hex(active ? TT_ACCENT : TT_DIM_LINE), 0);
    lv_obj_set_style_line_color(d->needle,
        lv_color_hex(active ? TT_ACCENT : TT_NEEDLE), 0);
    uint32_t role = !active ? TT_DIM_TEXT : (line == 0 ? TT_ACCENT : TT_LOCKED);
    uint32_t pc   = !active ? TT_DIM_TEXT : (line == 1 ? TT_ACCENT : TT_LOCKED);
    lv_obj_set_style_text_color(d->role_lbl, lv_color_hex(role), 0);
    lv_obj_set_style_text_color(d->pc_lbl, lv_color_hex(pc), 0);
}

static lv_obj_t *make_dot(lv_obj_t *parent, lv_coord_t x, lv_coord_t y,
                          lv_coord_t d, uint32_t color)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_set_size(o, d, d);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(o, LV_SCROLLBAR_MODE_OFF);
    return o;
}

static void dial_create(lv_obj_t *parent, dial_t *d, lv_coord_t cx)
{
    d->ring = lv_obj_create(parent);
    lv_obj_set_size(d->ring, DIAL_R * 2, DIAL_R * 2);
    lv_obj_set_pos(d->ring, cx - DIAL_R, DIAL_CY - DIAL_R);
    lv_obj_set_style_radius(d->ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(d->ring, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(d->ring, 2, 0);
    lv_obj_set_style_border_color(d->ring, lv_color_hex(TT_DIM_LINE), 0);
    lv_obj_set_style_pad_all(d->ring, 0, 0);
    lv_obj_clear_flag(d->ring, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(d->ring, LV_SCROLLBAR_MODE_OFF);

    d->pts[0].x = DIAL_R;
    d->pts[0].y = DIAL_R;
    d->pts[1].x = DIAL_R;
    d->pts[1].y = DIAL_R - NEEDLE_LEN;

    d->needle = lv_line_create(parent);
    /* Fixed dial-sized frame: lv_line sizes itself from its points, and a
     * zero-size object draws nothing. */
    lv_obj_set_pos(d->needle, cx - DIAL_R, DIAL_CY - DIAL_R);
    lv_obj_set_size(d->needle, DIAL_R * 2, DIAL_R * 2);
    lv_obj_clear_flag(d->needle, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(d->needle, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_line_width(d->needle, NEEDLE_W, 0);
    lv_obj_set_style_line_rounded(d->needle, true, 0);
    lv_obj_set_style_line_color(d->needle, lv_color_hex(TT_NEEDLE), 0);
    lv_line_set_points_mutable(d->needle, d->pts, 2);

    make_dot(parent, cx - HUB_D / 2, DIAL_CY - HUB_D / 2, HUB_D, TT_NEEDLE);

    d->role_lbl = lv_label_create(parent);
    lv_label_set_text(d->role_lbl, "-");
    lv_obj_set_style_text_font(d->role_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(d->role_lbl, lv_color_hex(TT_DIM_TEXT), 0);
    lv_obj_set_style_text_align(d->role_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(d->role_lbl, CAP_W);
    lv_label_set_long_mode(d->role_lbl, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_pos(d->role_lbl, cx - CAP_W / 2, CAP_ROLE_Y);

    d->pc_lbl = lv_label_create(parent);
    lv_label_set_text(d->pc_lbl, "-");
    lv_obj_set_style_text_font(d->pc_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(d->pc_lbl, lv_color_hex(TT_DIM_TEXT), 0);
    lv_obj_set_style_text_align(d->pc_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(d->pc_lbl, CAP_W);
    lv_label_set_long_mode(d->pc_lbl, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_pos(d->pc_lbl, cx - CAP_W / 2, CAP_PC_Y);
}

static void needle_timer_cb(lv_timer_t *t)
{
    (void)t;
    for (int i = 0; i < 2; i++) {
        float target = s_target_deg[i];
        float delta = target - s_drawn_deg[i];
        if (delta > 180.0f) delta -= 360.0f;      /* shortest way round */
        if (delta < -180.0f) delta += 360.0f;

        if (fabsf(delta) < NEEDLE_SNAP_DEG) {
            if (fabsf(target - s_drawn_deg[i]) < NEEDLE_STEP_DEG) continue;
            s_drawn_deg[i] = target;
        } else {
            s_drawn_deg[i] += delta * NEEDLE_EASE;
            if (s_drawn_deg[i] >= 360.0f) s_drawn_deg[i] -= 360.0f;
            if (s_drawn_deg[i] < 0.0f) s_drawn_deg[i] += 360.0f;
        }
        dial_place(&s_dials[i], s_drawn_deg[i]);
    }
}

void midi_page_create(lv_obj_t *parent)
{
    s_title = lv_label_create(parent);
    lv_label_set_text(s_title, "MIDI / USB");
    lv_obj_set_style_text_font(s_title, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_title, lv_color_hex(TT_ACCENT), 0);
    lv_obj_set_pos(s_title, 4, -3);

    /* Row 3/4 and 5/6 pair the readouts under the dials: "Control" is the
     * knob's feel (the first caption line), "Feature" is the PC action it
     * drives (the second), so each label names the value it edits. */
    static const char *const names[MIDI_ROW_COUNT] = {
        "Bluetooth", "USB", "MIDI Channel", "M0 Control", "M0 Feature", "M1 Control", "M1 Feature",
    };
    for (int i = 0; i < MIDI_ROW_COUNT; i++) {
        int y = ROW_Y0 + i * ROW_H;

        s_names[i] = lv_label_create(parent);
        lv_label_set_text(s_names[i], names[i]);
        lv_obj_set_style_text_font(s_names[i], &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(s_names[i], lv_color_hex(TT_DIM_TEXT), 0);
        lv_obj_set_pos(s_names[i], ROW_NAME_X, y - 2);

        /* BT / USB / CH carry their value here; the role and PC rows keep
         * their value under the matching dial instead. */
        if (i > MIDI_ROW_CHANNEL) continue;
        s_values[i] = lv_label_create(parent);
        lv_label_set_text(s_values[i], "-");
        lv_obj_set_style_text_font(s_values[i], &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(s_values[i], lv_color_hex(TT_VALUE), 0);
        lv_obj_set_style_text_align(s_values[i], LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_set_width(s_values[i], ROW_VAL_W);
        lv_label_set_long_mode(s_values[i], LV_LABEL_LONG_MODE_CLIP);
        lv_obj_set_pos(s_values[i], HALF_X - 10 - ROW_VAL_W, y - 1);
    }

    dial_create(parent, &s_dials[0], DIAL0_CX);
    dial_create(parent, &s_dials[1], DIAL1_CX);
    dial_highlight(&s_dials[0], false, -1);
    dial_highlight(&s_dials[1], false, -1);

    /* Runs in the LVGL task, so it can touch objects directly and is paced by
     * the renderer rather than by the poll task's lock luck. */
    lv_timer_create(needle_timer_cb, NEEDLE_TIMER_MS, NULL);
}

static void set_label(lv_obj_t *lbl, const char *text)
{
    if (lbl && strcmp(lv_label_get_text(lbl), text) != 0) {
        lv_label_set_text(lbl, text);
    }
}

static void apply_values(const midi_page_view_t *v)
{
    /* While Board C is rebooting or unreachable, its last report is not the
     * truth any more — say so rather than showing a stale "Advertise". */
    const char *unknown = "--";
    const char *loading = "Loading";
    if (s_values[MIDI_ROW_BLE]) {
        set_label(s_values[MIDI_ROW_BLE],
                  (v->busy_mask & 0x01) ? loading
                  : v->status_unknown ? unknown
                  : !v->ble_enabled ? "Off"
                  : v->ble_connected ? "Linked"
                  : v->ble_advertising ? "Advertise"
                  : "Starting");   /* enabled, Board C not advertising yet */
    }
    if (s_values[MIDI_ROW_USB]) {
        set_label(s_values[MIDI_ROW_USB],
                  (v->busy_mask & 0x02) ? loading
                  : v->status_unknown ? unknown
                  : !v->usb_enabled ? "Off"
                  : v->usb_mounted ? "Ready"
                  : "No host");
    }
    if (s_values[MIDI_ROW_CHANNEL]) {
        char buf[8];
        snprintf(buf, sizeof(buf), "%u", (unsigned)v->channel);
        set_label(s_values[MIDI_ROW_CHANNEL], buf);
    }

    /* A value is highlighted only while its own row is selected; otherwise it
     * is ordinary text.  A locked row is dimmed regardless, and a row that is
     * mid-switch keeps the grey even while its own row is selected. */
    for (int i = 0; i <= MIDI_ROW_CHANNEL; i++) {
        if (!s_values[i]) continue;
        bool locked = i <= MIDI_ROW_USB && (v->locked_mask & (1u << i)) != 0;
        bool busy = i <= MIDI_ROW_USB && (v->busy_mask & (1u << i)) != 0;
        uint32_t col = (locked || busy) ? TT_LOCKED
                     : (v->cursor == i) ? TT_ACCENT
                     : TT_VALUE;
        lv_obj_set_style_text_color(s_values[i], lv_color_hex(col), 0);
    }

    set_label(s_dials[0].role_lbl, midi_motor_law_name(v->m0_motor));
    set_label(s_dials[0].pc_lbl, midi_pc_action_name(v->m0_pc));
    set_label(s_dials[1].role_lbl, midi_motor_law_name(v->m1_motor));
    set_label(s_dials[1].pc_lbl, midi_pc_action_name(v->m1_pc));

    for (int i = 0; i < MIDI_ROW_COUNT; i++) {
        bool locked = i <= MIDI_ROW_USB && (v->locked_mask & (1u << i)) != 0;
        lv_obj_set_style_text_color(s_names[i],
            lv_color_hex(locked ? TT_LOCKED
                                : (v->cursor == i ? TT_ACCENT : TT_DIM_TEXT)), 0);
    }
}

void midi_page_update(const midi_page_view_t *v)
{
    if (!v) return;

    /* Hand the angles to the needle timer first: no lock needed, no frame
     * lost if the renderer is mid-flush. */
    s_target_deg[0] = v->m0_deg;
    s_target_deg[1] = v->m1_deg;

    bool text_dirty = !s_have_shown || v->cursor != s_shown.cursor ||
                      v->ble_enabled != s_shown.ble_enabled ||
                      v->ble_advertising != s_shown.ble_advertising ||
                      v->ble_connected != s_shown.ble_connected ||
                      v->usb_enabled != s_shown.usb_enabled ||
                      v->usb_mounted != s_shown.usb_mounted ||
                      v->channel != s_shown.channel ||
                      v->m0_motor != s_shown.m0_motor ||
                      v->m1_motor != s_shown.m1_motor ||
                      v->m0_pc != s_shown.m0_pc || v->m1_pc != s_shown.m1_pc ||
                      v->locked_mask != s_shown.locked_mask ||
                      v->busy_mask != s_shown.busy_mask ||
                      v->status_unknown != s_shown.status_unknown;
    bool knob_dirty = !s_have_shown || v->active_knob != s_shown.active_knob ||
                      v->active_line != s_shown.active_line;

    if (text_dirty || knob_dirty) {
        if (!lvgl_port_lock(0)) return;
        if (text_dirty) apply_values(v);
        if (knob_dirty) {
            dial_highlight(&s_dials[0], v->active_knob == 0,
                           v->active_knob == 0 ? v->active_line : -1);
            dial_highlight(&s_dials[1], v->active_knob == 1,
                           v->active_knob == 1 ? v->active_line : -1);
        }
        lvgl_port_unlock();
    }

    s_shown = *v;
    s_have_shown = true;
}
