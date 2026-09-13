/*
 * mode_freeplay.c — Free Play mode handler
 * Extracted from synthesizer_app.c
 */
#include "mode_freeplay.h"
#include "core/patch_names.h"
#include "core/cmd_protocol.h"
#include "comm/motor_comm.h"
#include "comm/sound_comm.h"
#include "hw/board_led.h"
#include "state/synth_state.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <math.h>
#include <stdio.h>

static const char *TAG = "SYNTH";

extern synth_state_t s_synth_state;   /* shared synth state (octave) */

/* ── UI labels (set by create_ui) ──────────────── */
lv_obj_t *s_fp_engine_label = NULL;
lv_obj_t *s_fp_octave_label = NULL;
lv_obj_t *s_fp_pitch_label  = NULL;

/* ── Patch browsing ────────────────────────────── */
#define NUM_PATCHES  258
static uint16_t s_current_patch = 0;
static int16_t  s_last_sound_fx  = -1;

/* ── M0 auto-positioning state ─────────────────── */
atomic_bool s_m0_manual_override = false;
int     s_held_note_count = 0;
static uint8_t s_held_midi_notes[12] = {0};
int64_t s_m0_cycle_dwell_us = 300000;
int     s_m0_cycle_idx = 0;
int64_t s_last_cycle_us = -1;

/* ── M1 parameter state (AUX3 menu — global in Free Play) ──
 * Nine parameters share the M1 disc: the four expression roles plus
 * Vibrato and the ADSR group.  AUX3 steps through them in every disc
 * mode and the bottom strip shows all nine values at once. */
typedef enum {
    M1_BEND = 0, M1_MOD, M1_FILTER, M1_RES,
    M1_VIB, M1_ATK, M1_DEC, M1_SUS, M1_REL,
    M1_ROLE_COUNT
} m1_role_t;
static m1_role_t s_m1_role = M1_BEND;
static const char *s_m1_role_names[M1_ROLE_COUNT] = {
    "BEND", "MOD", "FILT", "RES", "VIB", "ATK", "DEC", "SUS", "REL"
};
static int16_t s_m1_value = 0;
/* Last value per parameter — the strip displays all of them. */
static int16_t s_pval[M1_ROLE_COUNT] = { 0, 0, 127, 64, 0, 0, 0, 127, 0 };
static bool    s_m1_just_selected;    /* a selected param waits for a turn */
static int16_t s_m1_sel_val = INT16_MIN;
#define M1_BEND_TRAVEL_DEG          90.0f
#define M1_BEND_CENTER_DEADBAND_DEG 1.5f

/* ── AUX3 settings menu (global across the disc modes) ── */
#define FP_MENU_HOLD_US  8000000      /* strip stays up this long after AUX3 */
static int64_t s_fp_menu_until_us;
static lv_obj_t *s_fp_set_strip = NULL;
static lv_obj_t *s_fp_set_cell[M1_ROLE_COUNT];
static lv_obj_t *s_fp_set_val[M1_ROLE_COUNT];

/* ── Disc modes (AUX1 cycles) ─────────────────────────────
 * FREE PLAY : M0 = note tracker + octave knob, M1 = expression disc
 *             (the original behaviour, unchanged)
 * STRUM     : M0 = octave knob.  M1 becomes a 20-detent strummer —
 *             the keys only *fret* (silent) and every detent the
 *             disc is dragged across plays the held notes once as a
 *             guitar-style rolled strum (forward = down-stroke,
 *             backward = up-stroke; velocity from the drag speed).
 * ARP        : M0 = octave knob.  M1 free-spins as a tempo wheel.
 *             Keys sound normally; the arp joins in ~150 ms after
 *             your last press (so it never doubles what you are
 *             playing) and cycles the held notes as 8th notes at the
 *             selected BPM (40-240).  Adding notes never restarts or
 *             re-fires the cycle — the new note joins it.  Releasing
 *             all keys stops it.
 * A future mode = one more enum + name/colour + a branch in
 * freeplay_apply_disc_mode(). */
typedef enum {
    FP_DISC_FREE = 0,
    FP_DISC_STRUM,
    FP_DISC_ARP,
    FP_DISC_MODE_COUNT
} fp_disc_mode_t;

static const char    *s_disc_mode_names[FP_DISC_MODE_COUNT]  = { "FREE PLAY", "STRUM", "ARP" };
static const uint32_t s_disc_mode_colors[FP_DISC_MODE_COUNT] = { 0x55CCFF, 0xFF8844, 0xAA66FF };

static fp_disc_mode_t s_disc_mode = FP_DISC_FREE;

/* Strum tuning */
#define FP_STRUM_DETENTS        20       /* clicks per revolution */
#define FP_STRUM_MAX_NOTES       6       /* guitar-like cap per strum */
#define FP_STRUM_STAGGER_US  15000       /* spacing between rolled notes */
#define FP_STRUM_MIN_GAP_US  60000       /* fastest repeat strum */
#define FP_STRUM_VEL_MIN         40
#define FP_STRUM_VEL_MAX        120
#define FP_STRUM_VEL_FULL_DEG_S 500.0f   /* drag speed → max velocity */

/* Arpeggiator tuning */
#define FP_ARP_BPM_MIN         40.0f
#define FP_ARP_BPM_MAX        240.0f
#define FP_ARP_STEPS_PER_BEAT   2.0f     /* 8th notes */
#define FP_ARP_BPM_PER_DEG    (1.0f / 6.0f)  /* clockwise: 1 BPM per 6° */
#define FP_ARP_JOG_DEADBAND    0.05f     /* per ~10 ms sample */
#define FP_ARP_VEL              95
#define FP_ARP_PRESS_MUTE_US  150000     /* a fresh press owns the sound */

static lv_obj_t *s_fp_disc_chip  = NULL;
static lv_obj_t *s_fp_disc_label = NULL;

/* STRUM state */
static int16_t s_strum_last_notch = -1;
static int64_t s_strum_last_us;
static uint8_t s_strum_queue[FP_STRUM_MAX_NOTES];
static uint8_t s_strum_q_head, s_strum_q_len;
static int64_t s_strum_next_us;
static uint8_t s_strum_vel;
static int     s_strum_ui_held = -1;

/* ARP state */
static float   s_arp_bpm = 120.0f;
static bool    s_arp_prev_valid;
static float   s_arp_prev_deg;
static bool    s_arp_running;
static int64_t s_arp_next_us;
static int     s_arp_idx;
static uint8_t s_arp_off_note;      /* 0 = none pending */
static int64_t s_arp_off_us;
static int     s_arp_ui_bpm = -999;
static int64_t s_arp_suppress_until_us;   /* fresh presses own the sound */
static bool    s_arp_owned;               /* held sustains handed to the arp */

/* Forward declarations (used before their definitions below) */
static void freeplay_ui_refresh_disc_mode(void);
static void fp_mode_chip_update(void);
static void fp_disc_reset(void);
static void freeplay_apply_disc_mode(void);
static void fp_settings_strip_show(bool on);
static void fp_settings_strip_sync(void);
static void fp_apply_m1_for_disc_mode(void);
static void fp_apply_param_role(void);
static void fp_role_chip_refresh_text(void);
static void fp_md_env_update(void);
static bool fp_menu_active(void);

/* ── Vibrant UI objects ────────────────────────── */
static lv_obj_t *s_fp_ui_root      = NULL;   /* hidden outside Free Play */
static lv_obj_t *s_fp_engine_chip  = NULL;   /* patch chip (shared w/ sampler) */
static lv_obj_t *s_fp_patch_lbl    = NULL;   /* "#123" inside chip */
static lv_obj_t *s_fp_role_chip    = NULL;   /* M1 role chip */
static lv_obj_t *s_fp_oct_cap      = NULL;   /* "OCT" caption */
static lv_obj_t *s_fp_oct_seg[5]   = { NULL };  /* octave meter segments */
static lv_obj_t *s_fp_val_bar      = NULL;   /* M1 value meter track */
static lv_obj_t *s_fp_val_fill     = NULL;   /* M1 value meter fill */
static lv_obj_t *s_fp_val_txt      = NULL;   /* M1 value text */
static int8_t    s_fp_last_octave  = -99;
static uint32_t  s_fp_accent_color = 0x00FFCC;

/* Per-parameter vibrant colours (BEND amber, MOD magenta, FILT cyan,
 * RES purple, VIB teal, ADSR warm / blue / violet) */
static const uint32_t s_fp_role_colors[M1_ROLE_COUNT] = {
    0xFFAA00, 0xFF55CC, 0x55CCFF, 0xAA88FF,
    0x33FFCC, 0xFFCC33, 0xFF8833, 0x33CCFF, 0x9966FF
};
/* Patch accent palette — cycles with the patch number */
static const uint32_t s_fp_patch_accents[6] = {
    0x00FFCC, 0xFFAA00, 0xFF55CC, 0x55CCFF, 0x88FF66, 0xAA88FF
};

/* Octave meter colours — match WS2812 `octave_to_rgb()` in board_led.c
 * (-2 purple, -1 deep blue, 0 white, +1 yellow, +2 orange); inactive = black */
static const uint32_t s_fp_oct_colors[5] = {
    0x640064, 0x001EB4, 0x787878, 0xB4B400, 0xC83C00
};

/* ── Helpers ───────────────────────────────────── */

static uint16_t key_octave_to_centideg(uint8_t note, int8_t octave)
{
    /* Physical octave detent centre = +octave*72° (Board B: new_oct = raw).
     * Notes are laid out AROUND the centre: C4 = centre-36°, F# = centre,
     * C5 = centre+36° — higher notes at higher angles (user-requested
     * direction), and every note stays inside its own ±36° octave band so
     * the octave detents keep reading the played octave after tracking. */
    int32_t cd = (int32_t)octave * 7200 + ((int32_t)note - 60) * 600 - 3600;
    while (cd < 0) cd += 36000;
    while (cd >= 36000) cd -= 36000;
    return (uint16_t)cd;
}

static void m0_update_position(uint8_t note, int8_t octave)
{
    if (s_disc_mode != FP_DISC_FREE) return;   /* M0 is the octave knob now */
    if (s_m0_manual_override) return;
    uint16_t cd = key_octave_to_centideg(note, octave);
    motor_comm_set_angle_fast(0, cd);
}

static void m0_update_cycling(void)
{
    if (s_disc_mode != FP_DISC_FREE) return;
    if (s_m0_manual_override || s_held_note_count == 0) return;
    extern int8_t s_key_octave[12];       /* per-key press-time octave */
    extern int8_t s_btn_c_high_octave;     /* C_HIGH press-time octave */
    for (int tries = 0; tries < 12; tries++) {
        s_m0_cycle_idx = (s_m0_cycle_idx + 1) % 12;
        uint8_t raw = s_held_midi_notes[s_m0_cycle_idx];
        if (raw != 0) {
            uint8_t key_note;
            int8_t  oct;
            if (raw == 13) {
                key_note = 72;
                oct = s_btn_c_high_octave;
            } else {
                uint8_t idx = raw - 1;   /* 0..11 */
                key_note = 59 + raw;
                oct = s_key_octave[idx];
            }
            m0_update_position(key_note, oct);
            return;
        }
    }
}

/* ── Public API ─────────────────────────────────── */

/* ── UI helpers ─────────────────────────────────── */

static lv_obj_t *fp_make_rect(lv_obj_t *parent, lv_coord_t x, lv_coord_t y,
                              lv_coord_t w, lv_coord_t h, uint32_t bg,
                              uint32_t bord)
{
    lv_obj_t *r = lv_obj_create(parent);
    lv_obj_set_size(r, w, h);
    lv_obj_set_pos(r, x, y);
    lv_obj_set_style_bg_color(r, lv_color_hex((int)bg), 0);
    lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(r, 1, 0);
    lv_obj_set_style_border_color(r, lv_color_hex((int)bord), 0);
    lv_obj_set_style_pad_all(r, 0, 0);
    lv_obj_set_style_radius(r, 6, 0);
    lv_obj_clear_flag(r, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(r, LV_SCROLLBAR_MODE_OFF);
    return r;
}

/* Recolour octave meter with WS2812 colours (LVGL lock held) */
static void fp_ui_oct_segments_locked(void)
{
    for (int i = 0; i < 5; i++) {
        if (!s_fp_oct_seg[i]) continue;
        bool act = (i == (int)s_fp_last_octave + 2);
        lv_obj_set_style_bg_color(s_fp_oct_seg[i],
            lv_color_hex((int)(act ? s_fp_oct_colors[i] : 0x000000)), 0);
        lv_obj_set_style_border_color(s_fp_oct_seg[i],
            lv_color_hex(act ? 0xFFFFFF : 0x2A3448), 0);
    }
}

/* Recolour engine chip border with patch accent (LVGL lock held) */
static void fp_ui_apply_accent_locked(void)
{
    s_fp_accent_color = s_fp_patch_accents[s_current_patch % 6];
    if (s_fp_engine_chip)
        lv_obj_set_style_border_color(s_fp_engine_chip,
                                      lv_color_hex((int)s_fp_accent_color), 0);
}

/* Recolour role chip / value bar for the active M1 role (locks LVGL) */
static void freeplay_ui_refresh_role(void)
{
    uint32_t c = s_fp_role_colors[s_m1_role];
    if (lvgl_port_lock(0)) {
        if (s_fp_role_chip)
            lv_obj_set_style_border_color(s_fp_role_chip, lv_color_hex((int)c), 0);
        if (s_fp_pitch_label) {
            fp_role_chip_refresh_text();               /* "FILT 64" */
            lv_obj_set_style_text_color(s_fp_pitch_label, lv_color_hex((int)c), 0);
        }
        lvgl_port_unlock();
    }
}

/* ── MD-1 design panel (Figma MD-1, node 1:2) — ENVELOPE + OUTPUT ──
 * ENVELOPE: live ADSR curve (the design's 1.2px #7B61FF outline) plus
 * the four A/D/S/R fader columns; the faders show the same values the
 * AUX3 menu edits.  OUTPUT: the active output's VOL knob (full ring +
 * true-circular 270° lv_arc + cyan tip) and a wide 20-segment neon VU
 * meter along the bottom edge.  All drawn with LVGL primitives (project
 * convention — remote SVGs are not usable on-device). */
#define MD_FADER_H   48
#define MD_VU_BARS   20
/* Neon VU palette: green below 80 %, red from the segment that first
 * lights once the level passes 80 % (segment 16 of 20 spans 80-85 %). */
#define MD_VU_GREEN    0x39FF14
#define MD_VU_RED      0xFF2D2D
#define MD_VU_RED_FROM 16

static lv_obj_t *s_md_env_line = NULL;
static lv_obj_t *s_md_fader_fill[4]  = { NULL };
static lv_obj_t *s_md_fader_thumb[4] = { NULL };
static lv_obj_t *s_md_vol_arc  = NULL;   /* lv_arc — real circular value arc */
static lv_obj_t *s_md_vol_dot  = NULL;
static lv_obj_t *s_md_vol_cap  = NULL;   /* "SPEAKER VOL"/"HEADPHONE VOL"/"USB VOL" */
static lv_obj_t *s_md_vol_val  = NULL;   /* active output volume, e.g. "62%" */
static lv_obj_t *s_md_meter_bar[MD_VU_BARS] = { NULL };
static int16_t   s_md_env_last[4] = { -1, -1, -1, -1 };
static uint8_t   s_md_vol_last = 255;
static int8_t    s_md_vol_kind_last = -1;
static int8_t    s_md_vu_level = 0;
static int8_t    s_md_vu_shown = -1;
static int64_t   s_md_vu_step_us;
/* Real-VU stream control (Board C streams only while this page is shown) */
static bool      s_vu_stream_on = false;
static int64_t   s_vu_assert_us;
#define VU_REASSERT_US 5000000

static lv_point_precise_t s_md_env_pts[5];

/* "FILT 64" — the role chip doubles as the live value readout. */
static void fp_role_chip_refresh_text(void)
{
    if (!s_fp_pitch_label) return;
    if (s_disc_mode != FP_DISC_FREE && !fp_menu_active()) return;
    if (s_m1_role == M1_BEND) {
        lv_label_set_text_fmt(s_fp_pitch_label, "%s %+d",
                              s_m1_role_names[s_m1_role], (int)s_pval[s_m1_role]);
    } else {
        lv_label_set_text_fmt(s_fp_pitch_label, "%s %d",
                              s_m1_role_names[s_m1_role], (int)s_pval[s_m1_role]);
    }
}

/* Redraw the envelope curve + faders from the A/D/S/R values. */
static void fp_md_env_update(void)
{
    int16_t v[4];
    for (int i = 0; i < 4; i++) v[i] = s_pval[M1_ATK + i];
    if (v[0] == s_md_env_last[0] && v[1] == s_md_env_last[1] &&
        v[2] == s_md_env_last[2] && v[3] == s_md_env_last[3]) return;
    for (int i = 0; i < 4; i++) s_md_env_last[i] = v[i];

    if (lvgl_port_lock(0)) {
        /* Curve: rise to peak, decay to sustain, plateau, release.
         * Segment widths follow A/D/R, plateau height follows S.
         * Box is 72×50 at (214,20): 3-4 px inner padding all round. */
        const int x0 = 3, x1 = 68, y_top = 4, y_bot = 45;
        int xa = x0 + 2 + (v[0] * 16) / 127;
        int xd = xa + 4 + (v[1] * 16) / 127;
        int xr = x1 - 2 - (v[3] * 16) / 127;
        if (xd > xr - 4) xd = xr - 4;
        int ys = y_bot - ((y_bot - y_top) * v[2]) / 127;
        s_md_env_pts[0].x = x0; s_md_env_pts[0].y = y_bot;
        s_md_env_pts[1].x = xa; s_md_env_pts[1].y = y_top;
        s_md_env_pts[2].x = xd; s_md_env_pts[2].y = ys;
        s_md_env_pts[3].x = xr; s_md_env_pts[3].y = ys;
        s_md_env_pts[4].x = x1; s_md_env_pts[4].y = y_bot;
        lv_line_set_points(s_md_env_line, s_md_env_pts, 5);
        lv_obj_remove_flag(s_md_env_line, LV_OBJ_FLAG_HIDDEN);

        /* Faders: fill from the bottom (never 0 px wide), thumb on top */
        for (int i = 0; i < 4; i++) {
            int h = (v[i] * (MD_FADER_H - 4)) / 127;
            if (h < 2) {
                lv_obj_add_flag(s_md_fader_fill[i], LV_OBJ_FLAG_HIDDEN);
                h = 0;
            } else {
                lv_obj_remove_flag(s_md_fader_fill[i], LV_OBJ_FLAG_HIDDEN);
                lv_obj_set_size(s_md_fader_fill[i], 4, h);
                lv_obj_set_y(s_md_fader_fill[i], 74 + MD_FADER_H - 1 - h);
            }
            lv_obj_set_y(s_md_fader_thumb[i], 74 + MD_FADER_H - 3 - h);
        }
        lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
        lvgl_port_unlock();
    }
}

/* VOL knob: value arc + tip dot + active-output readout.  Reads the
 * nav-menu volume (0-100) of the active output — USB while streaming,
 * headphone when plugged, speaker otherwise — so the knob always
 * mirrors what the mode-nav M1 knob sets. */
static void fp_md_vol_update(void)
{
    if (!s_md_vol_arc || !s_md_vol_cap || !s_md_vol_val) return;
    uint8_t vol  = synthesizer_app_current_nav_volume();
    uint8_t kind = synthesizer_app_current_nav_output();
    if (vol > 100) vol = 100;
    if (vol == s_md_vol_last && kind == (uint8_t)s_md_vol_kind_last) return;
    s_md_vol_last = vol;
    s_md_vol_kind_last = (int8_t)kind;

    if (lvgl_port_lock(0)) {
        lv_arc_set_value(s_md_vol_arc, (int32_t)vol);

        /* Cyan tip dot riding the arc lane (centre (361,60), r 20.5) */
        float ang = (135.0f + 270.0f * (float)vol / 100.0f) * 3.14159265f / 180.0f;
        lv_obj_set_pos(s_md_vol_dot,
                       (lv_coord_t)(lroundf(361.0f + 20.5f * cosf(ang)) - 2),
                       (lv_coord_t)(lroundf(60.0f + 20.5f * sinf(ang)) - 2));
        lv_obj_remove_flag(s_md_vol_dot, LV_OBJ_FLAG_HIDDEN);

        /* Readout of the active output only */
        static const char *out_names[3] = {
            "SPEAKER VOL", "HEADPHONE VOL", "USB VOL"
        };
        lv_label_set_text(s_md_vol_cap, out_names[kind > 2 ? 0 : kind]);
        lv_label_set_text_fmt(s_md_vol_val, "%u%%", (unsigned)vol);

        lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
        lvgl_port_unlock();
    }
}

static void fp_md_vu_paint(void)
{
    if (lvgl_port_lock(0)) {
        for (int i = 0; i < MD_VU_BARS; i++) {
            uint32_t col = 0x18181E;   /* unlit */
            if (i < s_md_vu_level) {
                col = (i >= MD_VU_RED_FROM) ? MD_VU_RED : MD_VU_GREEN;
            }
            lv_obj_set_style_bg_color(s_md_meter_bar[i], lv_color_hex((int)col), 0);
            lv_obj_set_style_border_color(s_md_meter_bar[i], lv_color_hex((int)col), 0);
        }
        lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
        lvgl_port_unlock();
    }
}

/* Real VU: Board C streams its output peak (~30 Hz) while this page is
 * shown.  Instant attack onto the received level; 20-bar meter with
 * 50 ms/bar decay (~1 s full-scale fall). */
static void fp_md_vu_step(void)
{
    int64_t now = esp_timer_get_time();

    uint8_t lvl = sound_comm_get_vu_level();
    int8_t target = 0;
    if (lvl > 0) {
        target = (int8_t)(((int)lvl * MD_VU_BARS + 99) / 100);   /* ceil */
        if (target < 1) target = 1;
        if (target > MD_VU_BARS) target = MD_VU_BARS;
    }

    if (target >= s_md_vu_level) {
        s_md_vu_level = target;
        s_md_vu_step_us = now;
    } else if (s_md_vu_level > 0 && now - s_md_vu_step_us >= 50000) {
        s_md_vu_step_us = now;
        s_md_vu_level--;
    }
    if (s_md_vu_level != s_md_vu_shown) {
        s_md_vu_shown = s_md_vu_level;
        fp_md_vu_paint();
    }

    /* Re-assert the stream periodically — covers a Board C reboot */
    if (s_vu_stream_on && (now - s_vu_assert_us) >= VU_REASSERT_US) {
        s_vu_assert_us = now;
        sound_comm_set_vu_stream(true);
    }
}

/* Build the ENVELOPE + OUTPUT sections (called from ui_create). */
static void fp_md_panel_create(void)
{
    static const char *fader_lbl = "ADSR";

    /* Envelope curve display (72×50 box, curve starts hidden) */
    fp_make_rect(s_fp_ui_root, 214, 20, 72, 50, 0x080810, 0x1E1E26);
    s_md_env_line = lv_line_create(s_fp_ui_root);
    lv_obj_set_pos(s_md_env_line, 214, 20);
    lv_obj_set_style_line_width(s_md_env_line, 2, 0);
    lv_obj_set_style_line_color(s_md_env_line, lv_color_hex(0x7B61FF), 0);
    lv_obj_set_style_line_rounded(s_md_env_line, true, 0);
    lv_obj_set_style_pad_all(s_md_env_line, 0, 0);
    lv_obj_add_flag(s_md_env_line, LV_OBJ_FLAG_HIDDEN);

    /* A/D/S/R faders — 4 columns, 18 px pitch */
    for (int i = 0; i < 4; i++) {
        lv_coord_t cx = (lv_coord_t)(214 + i * 18);
        fp_make_rect(s_fp_ui_root, cx + 5, 74, 6, MD_FADER_H, 0x17171C, 0x232330);
        s_md_fader_fill[i] = fp_make_rect(s_fp_ui_root, cx + 6,
                                          74 + MD_FADER_H - 3, 4, 2,
                                          0x7B61FF, 0x7B61FF);
        lv_obj_set_style_radius(s_md_fader_fill[i], 2, 0);
        lv_obj_add_flag(s_md_fader_fill[i], LV_OBJ_FLAG_HIDDEN);
        s_md_fader_thumb[i] = fp_make_rect(s_fp_ui_root, cx + 3,
                                           74 + MD_FADER_H - 3, 10, 6,
                                           0x2A2A38, 0x7B61FF);
        lv_obj_set_style_radius(s_md_fader_thumb[i], 2, 0);

        lv_obj_t *lab = lv_label_create(s_fp_ui_root);
        lv_label_set_text_fmt(lab, "%c", fader_lbl[i]);
        lv_obj_set_style_text_color(lab, lv_color_hex(0x606078), 0);
        lv_obj_set_style_text_font(lab, &lv_font_montserrat_14, 0);
        lv_obj_set_style_pad_all(lab, 0, 0);
        lv_obj_set_width(lab, 16);
        lv_obj_set_style_text_align(lab, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_pos(lab, cx + 2, 123);
    }

    /* VOL knob (Ø44): full ring + true circular 270° value arc (lv_arc,
     * the project's proven gauge primitive) + hub + cyan tip dot */
    lv_obj_t *ring = lv_obj_create(s_fp_ui_root);
    lv_obj_set_size(ring, 44, 44);
    lv_obj_set_pos(ring, 339, 38);
    lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(ring, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(ring, 3, 0);
    lv_obj_set_style_border_color(ring, lv_color_hex(0x22222A), 0);
    lv_obj_clear_flag(ring, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(ring, LV_SCROLLBAR_MODE_OFF);

    s_md_vol_arc = lv_arc_create(s_fp_ui_root);
    lv_obj_set_size(s_md_vol_arc, 44, 44);
    lv_obj_set_pos(s_md_vol_arc, 339, 38);
    lv_arc_set_rotation(s_md_vol_arc, 135);   /* 270° gauge, open at the bottom */
    lv_arc_set_bg_angles(s_md_vol_arc, 0, 270);
    lv_arc_set_range(s_md_vol_arc, 0, 100);
    lv_obj_remove_style(s_md_vol_arc, NULL, LV_PART_KNOB);  /* no built-in knob */
    lv_obj_remove_flag(s_md_vol_arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(s_md_vol_arc, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(s_md_vol_arc, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_pad_all(s_md_vol_arc, 0, 0);
    lv_obj_set_style_arc_opa(s_md_vol_arc, LV_OPA_TRANSP, LV_PART_MAIN); /* ring shows the track */
    lv_obj_set_style_arc_width(s_md_vol_arc, 3, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_md_vol_arc, lv_color_hex(0x00CFFF), LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(s_md_vol_arc, true, LV_PART_INDICATOR);

    lv_obj_t *hub = lv_obj_create(s_fp_ui_root);
    lv_obj_set_size(hub, 20, 20);
    lv_obj_set_pos(hub, 351, 50);
    lv_obj_set_style_radius(hub, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(hub, lv_color_hex(0x1C1C24), 0);
    lv_obj_set_style_bg_opa(hub, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(hub, 1, 0);
    lv_obj_set_style_border_color(hub, lv_color_hex(0x2E2E36), 0);
    lv_obj_clear_flag(hub, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(hub, LV_SCROLLBAR_MODE_OFF);

    s_md_vol_dot = lv_obj_create(s_fp_ui_root);
    lv_obj_set_size(s_md_vol_dot, 4, 4);
    lv_obj_set_style_radius(s_md_vol_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_md_vol_dot, lv_color_hex(0x00CFFF), 0);
    lv_obj_set_style_border_width(s_md_vol_dot, 0, 0);
    lv_obj_clear_flag(s_md_vol_dot, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_md_vol_dot, LV_OBJ_FLAG_HIDDEN);   /* placed by first update */

    /* Active-output readout: name above the knob, value below */
    s_md_vol_cap = lv_label_create(s_fp_ui_root);
    lv_label_set_text(s_md_vol_cap, "SPEAKER VOL");
    lv_obj_set_style_text_color(s_md_vol_cap, lv_color_hex(0x606078), 0);
    lv_obj_set_style_text_font(s_md_vol_cap, &lv_font_montserrat_14, 0);
    lv_obj_set_style_pad_all(s_md_vol_cap, 0, 0);
    lv_obj_set_width(s_md_vol_cap, 130);
    lv_label_set_long_mode(s_md_vol_cap, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(s_md_vol_cap, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(s_md_vol_cap, 296, 22);

    s_md_vol_val = lv_label_create(s_fp_ui_root);
    lv_label_set_text(s_md_vol_val, "--");
    lv_obj_set_style_text_color(s_md_vol_val, lv_color_hex(0x00CFFF), 0);
    lv_obj_set_style_text_font(s_md_vol_val, &lv_font_montserrat_14, 0);
    lv_obj_set_style_pad_all(s_md_vol_val, 0, 0);
    lv_obj_set_width(s_md_vol_val, 124);
    lv_obj_set_style_text_align(s_md_vol_val, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(s_md_vol_val, 299, 84);

    /* Wide hi-res VU — 20 slim segments along the bottom edge */
    for (int i = 0; i < MD_VU_BARS; i++) {
        s_md_meter_bar[i] = fp_make_rect(s_fp_ui_root,
                                         (lv_coord_t)(303 + i * 6), 126, 4, 12,
                                         0x18181E, 0x18181E);
        lv_obj_set_style_radius(s_md_meter_bar[i], 1, 0);
    }
}

void freeplay_ui_create(lv_obj_t *parent)
{
    /* Engine chip — centred horizontally (always visible) */
    s_fp_engine_chip = fp_make_rect(parent, 109, 0, 210, 20, 0x141B2A,
                                    s_fp_accent_color);

    /* Patch name — child of chip, centred, ellipsised if too long */
    s_fp_engine_label = lv_label_create(s_fp_engine_chip);
    lv_label_set_text(s_fp_engine_label, "Engine: --");
    lv_obj_set_style_text_color(s_fp_engine_label, lv_color_hex(0x00FFCC), 0);
    lv_obj_set_style_text_font(s_fp_engine_label, &lv_font_montserrat_14, 0);
    lv_obj_set_width(s_fp_engine_label, 160);  /* leaves a gap before #patch */
    /* No infinite scroll animation — a repeat animation keeps invalidating
     * the label forever and the display never goes idle. */
    lv_label_set_long_mode(s_fp_engine_label, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(s_fp_engine_label, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_set_style_pad_all(s_fp_engine_label, 0, 0);
    lv_obj_align(s_fp_engine_label, LV_ALIGN_LEFT_MID, 8, 0);  /* same Y as #patch */

    s_fp_patch_lbl = lv_label_create(s_fp_engine_chip);
    lv_label_set_text(s_fp_patch_lbl, "#0");
    lv_obj_set_style_text_color(s_fp_patch_lbl, lv_color_hex(0x7A7F8C), 0);
    lv_obj_set_style_text_font(s_fp_patch_lbl, &lv_font_montserrat_14, 0);
    lv_obj_align(s_fp_patch_lbl, LV_ALIGN_RIGHT_MID, -8, 0);

    /* Free Play-only decorations live under this transparent root */
    s_fp_ui_root = lv_obj_create(parent);
    lv_obj_set_size(s_fp_ui_root, 428, 142);
    lv_obj_set_pos(s_fp_ui_root, 0, 0);
    lv_obj_set_style_bg_opa(s_fp_ui_root, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_fp_ui_root, 0, 0);
    lv_obj_set_style_pad_all(s_fp_ui_root, 0, 0);
    lv_obj_clear_flag(s_fp_ui_root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(s_fp_ui_root, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(s_fp_ui_root, LV_OBJ_FLAG_HIDDEN);

    /* Disc-mode chip — left of the patch chip (AUX1 cycles it) */
    s_fp_disc_chip = fp_make_rect(s_fp_ui_root, 6, 0, 98, 20, 0x141B2A,
                                  s_disc_mode_colors[s_disc_mode]);
    s_fp_disc_label = lv_label_create(s_fp_disc_chip);
    lv_label_set_text(s_fp_disc_label, s_disc_mode_names[s_disc_mode]);
    lv_obj_set_style_text_color(s_fp_disc_label,
                                lv_color_hex((int)s_disc_mode_colors[s_disc_mode]), 0);
    lv_obj_set_style_text_font(s_fp_disc_label, &lv_font_montserrat_14, 0);
    lv_obj_set_width(s_fp_disc_label, 98);   /* full chip width → centred */
    lv_label_set_long_mode(s_fp_disc_label, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(s_fp_disc_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_pad_all(s_fp_disc_label, 0, 0);
    lv_obj_center(s_fp_disc_label);

    /* OCT caption + 5-segment octave meter */
    s_fp_oct_cap = lv_label_create(s_fp_ui_root);
    lv_label_set_text(s_fp_oct_cap, "OCT");
    lv_obj_set_style_text_color(s_fp_oct_cap, lv_color_hex(0x556077), 0);
    lv_obj_set_style_text_font(s_fp_oct_cap, &lv_font_montserrat_14, 0);
    lv_obj_set_pos(s_fp_oct_cap, 4, 30);

    for (int i = 0; i < 5; i++) {
        s_fp_oct_seg[i] = fp_make_rect(s_fp_ui_root, 36 + i * 34, 30, 30, 16,
                                       0x000000, 0x2A3448);
    }

    /* M1 role chip — slim, stuck to the right edge */
    s_fp_role_chip = fp_make_rect(s_fp_ui_root, 334, 0, 90, 20, 0x1E1428,
                                  s_fp_role_colors[s_m1_role]);
    s_fp_pitch_label = lv_label_create(s_fp_role_chip);
    lv_label_set_text(s_fp_pitch_label, s_m1_role_names[s_m1_role]);
    lv_obj_set_style_text_color(s_fp_pitch_label,
                                lv_color_hex((int)s_fp_role_colors[s_m1_role]), 0);
    lv_obj_set_style_text_font(s_fp_pitch_label, &lv_font_montserrat_14, 0);
    lv_obj_set_width(s_fp_pitch_label, 90);   /* full chip width → always centred */
    lv_obj_set_style_text_align(s_fp_pitch_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_pad_all(s_fp_pitch_label, 0, 0);
    lv_obj_center(s_fp_pitch_label);

    /* (The old M1 value bar at 334,22 was retired — the role chip now
     * carries the live value and the OUTPUT section takes that corner.) */

    /* ── Global settings strip (AUX3) — all nine parameters at once ── */
    s_fp_set_strip = lv_obj_create(s_fp_ui_root);
    lv_obj_set_size(s_fp_set_strip, 424, 32);
    lv_obj_set_pos(s_fp_set_strip, 2, 106);
    lv_obj_set_style_bg_opa(s_fp_set_strip, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_fp_set_strip, 0, 0);
    lv_obj_set_style_pad_all(s_fp_set_strip, 0, 0);
    lv_obj_clear_flag(s_fp_set_strip, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(s_fp_set_strip, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(s_fp_set_strip, LV_OBJ_FLAG_HIDDEN);

    for (int i = 0; i < M1_ROLE_COUNT; i++) {
        s_fp_set_cell[i] = fp_make_rect(s_fp_set_strip, (lv_coord_t)(i * 47),
                                        0, 46, 30, 0x101720, 0x2A3448);

        lv_obj_t *nm = lv_label_create(s_fp_set_cell[i]);
        lv_label_set_text(nm, s_m1_role_names[i]);
        lv_obj_set_style_text_color(nm, lv_color_hex(0x7A7F8C), 0);
        lv_obj_set_style_text_font(nm, &lv_font_montserrat_14, 0);
        lv_obj_set_width(nm, 46);
        lv_obj_set_style_text_align(nm, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_pad_all(nm, 0, 0);
        lv_obj_set_pos(nm, 0, 0);

        s_fp_set_val[i] = lv_label_create(s_fp_set_cell[i]);
        lv_label_set_text(s_fp_set_val[i], "0");
        lv_obj_set_style_text_color(s_fp_set_val[i], lv_color_hex(0x7A7F8C), 0);
        lv_obj_set_style_text_font(s_fp_set_val[i], &lv_font_montserrat_14, 0);
        lv_obj_set_width(s_fp_set_val[i], 46);
        lv_obj_set_style_text_align(s_fp_set_val[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_pad_all(s_fp_set_val[i], 0, 0);
        lv_obj_set_pos(s_fp_set_val[i], 0, 14);
    }

    /* MD-1 design panel: ENVELOPE + OUTPUT sections (Figma node 1:2) */
    fp_md_panel_create();

    /* The AUX3 strip is a modal overlay — keep it above the panel. */
    lv_obj_move_foreground(s_fp_set_strip);
}

void freeplay_ui_enter(void)
{
    if (!s_fp_ui_root) return;
    /* Force patch re-send — another mode (sampler/SFX/drum looper) may have
     * changed Board C's active FX while we were away. */
    s_last_sound_fx = -1;
    freeplay_ui_hide_shared(false);  /* make sure chip + octave label visible */
    if (lvgl_port_lock(0)) {
        lv_obj_remove_flag(s_fp_ui_root, LV_OBJ_FLAG_HIDDEN);
        fp_ui_apply_accent_locked();  /* paint chip border with current patch accent */
        fp_ui_oct_segments_locked();  /* paint meter with WS2812 octave colours */
        lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
        lvgl_port_unlock();
    }
    /* The AUX3 menu always starts closed on entry. */
    s_fp_menu_until_us = 0;
    fp_settings_strip_show(false);
    freeplay_ui_refresh_disc_mode();
    fp_settings_strip_sync();
    fp_md_env_update();          /* paint the ADSR curve + faders */
    fp_md_vol_update();          /* paint the VOL knob from the nav volume */
    /* Start Board C's real VU stream (auto-stops on page exit) */
    s_md_vu_level = 0;
    s_md_vu_shown = -1;          /* force first paint */
    s_vu_stream_on = true;
    s_vu_assert_us = esp_timer_get_time();
    sound_comm_set_vu_stream(true);
    freeplay_restore_motor_state();
}

void freeplay_ui_exit(void)
{
    if (!s_fp_ui_root) return;
    fp_disc_reset();
    /* Auto-stop the VU feed — it resumes when the page is shown again */
    s_vu_stream_on = false;
    s_md_vu_level = 0;
    sound_comm_set_vu_stream(false);
    if (lvgl_port_lock(0)) {
        lv_obj_add_flag(s_fp_ui_root, LV_OBJ_FLAG_HIDDEN);
        lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
        lvgl_port_unlock();
    }
}

void freeplay_ui_hide_shared(bool hidden)
{
    if (!lvgl_port_lock(0)) return;
    if (s_fp_engine_chip) {
        if (hidden) lv_obj_add_flag(s_fp_engine_chip, LV_OBJ_FLAG_HIDDEN);
        else        lv_obj_remove_flag(s_fp_engine_chip, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_fp_octave_label) {
        if (hidden) lv_obj_add_flag(s_fp_octave_label, LV_OBJ_FLAG_HIDDEN);
        else        lv_obj_remove_flag(s_fp_octave_label, LV_OBJ_FLAG_HIDDEN);
    }
    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}

void freeplay_patch_next(void) {
    if (s_current_patch < NUM_PATCHES - 1) s_current_patch++;
    else s_current_patch = 0;
    s_last_sound_fx = -1;
}

void freeplay_patch_prev(void) {
    if (s_current_patch > 0) s_current_patch--;
    else s_current_patch = NUM_PATCHES - 1;
    s_last_sound_fx = -1;
}

void freeplay_menu_next(void)
{
    /* Leaving BEND: put the global bend back to centre. */
    if (s_m1_role == M1_BEND) {
        sound_comm_pitch_bend(8192);
        s_pval[M1_BEND] = 0;
    }
    s_m1_role = (m1_role_t)(((int)s_m1_role + 1) % M1_ROLE_COUNT);
    s_m1_value = 0;
    s_m1_just_selected = true;
    s_m1_sel_val = INT16_MIN;
    s_fp_menu_until_us = esp_timer_get_time() + FP_MENU_HOLD_US;
    fp_apply_param_role();
    freeplay_ui_refresh_role();
    fp_settings_strip_show(true);
    fp_settings_strip_sync();
    ESP_LOGI(TAG, "AUX3 menu → %s", s_m1_role_names[s_m1_role]);
}

/* ── AUX3 settings menu helpers ────────────────── */

static bool fp_menu_active(void)
{
    return s_fp_menu_until_us != 0 && esp_timer_get_time() < s_fp_menu_until_us;
}

/* Hand M1 to the current parameter (spring for the two momentary
 * expression roles, free spin for everything else). */
static void fp_apply_param_role(void)
{
    motor_mode_t foc = (s_m1_role <= M1_MOD) ? MOTOR_MODE_SPRING_RETURN
                                              : MOTOR_MODE_FREE_SPIN;
    motor_comm_set_mode(1, foc);
}

/* Give M1 back to the active disc mode (STRUM strummer / ARP tempo). */
static void fp_apply_m1_for_disc_mode(void)
{
    if (s_disc_mode == FP_DISC_STRUM) {
        motor_comm_set_mode(1, MOTOR_MODE_DETENT);
        motor_comm_set_detents(1, FP_STRUM_DETENTS);
        s_strum_last_notch = -1;              /* re-seed notch delta */
    } else if (s_disc_mode == FP_DISC_ARP) {
        motor_comm_set_mode(1, MOTOR_MODE_FREE_SPIN);
        s_arp_prev_valid = false;
    } else {
        fp_apply_param_role();
    }
}

static void fp_settings_strip_show(bool on)
{
    if (!s_fp_set_strip) return;
    if (lvgl_port_lock(0)) {
        if (on) lv_obj_remove_flag(s_fp_set_strip, LV_OBJ_FLAG_HIDDEN);
        else    lv_obj_add_flag(s_fp_set_strip, LV_OBJ_FLAG_HIDDEN);
        lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
        lvgl_port_unlock();
    }
}

static void fp_settings_strip_sync(void)
{
    if (!s_fp_set_strip) return;
    if (lvgl_port_lock(0)) {
        for (int i = 0; i < M1_ROLE_COUNT; i++) {
            bool act = (i == (int)s_m1_role);
            if (s_fp_set_cell[i]) {
                lv_obj_set_style_border_color(s_fp_set_cell[i],
                    lv_color_hex(act ? (int)s_fp_role_colors[i] : 0x2A3448), 0);
            }
            if (s_fp_set_val[i]) {
                if (i == M1_BEND) {
                    lv_label_set_text_fmt(s_fp_set_val[i], "%+d", (int)s_pval[i]);
                } else {
                    lv_label_set_text_fmt(s_fp_set_val[i], "%d", (int)s_pval[i]);
                }
                lv_obj_set_style_text_color(s_fp_set_val[i],
                    lv_color_hex(act ? (int)s_fp_role_colors[i] : 0x7A7F8C), 0);
            }
        }
        lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
        lvgl_port_unlock();
    }
}

/* ── Disc-mode shared helpers ──────────────────── */

/* Collect the held keys as ascending MIDI notes (press-time octave):
 * the "fretted" set both disc modes play. */
static int fp_collect_held(uint8_t *out, int max)
{
    extern int8_t s_key_octave[12];       /* per-key press-time octave */
    extern int8_t s_btn_c_high_octave;    /* C_HIGH press-time octave */
    uint8_t buf[12];
    int n = 0;
    for (int i = 0; i < 12; i++) {
        uint8_t raw = s_held_midi_notes[i];
        if (raw == 0) continue;
        int note;
        int8_t oct;
        if (raw == 13) {
            note = 72;
            oct = s_btn_c_high_octave;
        } else {
            note = 59 + (int)raw;
            oct = s_key_octave[raw - 1];
        }
        if (oct == -99) continue;         /* released between polls */
        int midi = note + (int)oct * 12;
        if (midi < 0) midi = 0;
        if (midi > 127) midi = 127;
        buf[n++] = (uint8_t)midi;
    }
    for (int i = 1; i < n; i++) {         /* insertion sort, ascending */
        uint8_t v = buf[i];
        int j = i - 1;
        while (j >= 0 && buf[j] > v) { buf[j + 1] = buf[j]; j--; }
        buf[j + 1] = v;
    }
    if (n > max) n = max;                 /* cap keeps the lowest notes */
    for (int i = 0; i < n; i++) out[i] = buf[i];
    return n;
}

/* Is this MIDI note still in the held ("fretted") set? */
static bool fp_note_is_held(uint8_t midi)
{
    extern int8_t s_key_octave[12];
    extern int8_t s_btn_c_high_octave;
    for (int i = 0; i < 12; i++) {
        uint8_t raw = s_held_midi_notes[i];
        if (raw == 0) continue;
        int note;
        int8_t oct;
        if (raw == 13) {
            note = 72;
            oct = s_btn_c_high_octave;
        } else {
            note = 59 + (int)raw;
            oct = s_key_octave[raw - 1];
        }
        if (oct == -99) continue;
        if (note + (int)oct * 12 == (int)midi) return true;
    }
    return false;
}

/* ── STRUM engine ──────────────────────────────── */

static void fp_strum_reset(void)
{
    s_strum_q_head = 0;
    s_strum_q_len  = 0;
}

/* One strum = the held notes rolled once (15 ms apart).  Each note is
 * stopped then re-struck (the chord-mode retrigger idiom), so a strum
 * is a fresh attack and voices can never stack.  The keys still sound
 * on their own presses — a strum adds the rolled articulation. */
static void fp_strum_trigger(bool ascending, uint8_t vel)
{
    fp_strum_reset();                 /* abort a roll still in flight */
    uint8_t set[FP_STRUM_MAX_NOTES];
    int n = fp_collect_held(set, FP_STRUM_MAX_NOTES);
    if (n <= 0) return;
    s_strum_vel = vel;
    for (int i = 0; i < n; i++) {
        uint8_t note = set[ascending ? i : (n - 1 - i)];
        sound_comm_send_note(CMD_NOTE_OFF, note, 0);
        s_strum_queue[i] = note;
    }
    s_strum_q_head  = 0;
    s_strum_q_len   = (uint8_t)n;
    s_strum_next_us = esp_timer_get_time();   /* first note fires now */
    ESP_LOGI(TAG, "Strum %s: %d notes vel %u",
             ascending ? "down" : "up", n, vel);
}

/* ── ARP engine ────────────────────────────────── */

static void fp_arp_stop(void)
{
    /* After the takeover cut no key voice is sustaining the arp notes,
     * so stopping must cut the pending one or it would hang. */
    if (s_arp_off_note) {
        sound_comm_send_note(CMD_NOTE_OFF, s_arp_off_note, 0);
        s_arp_off_note = 0;
    }
    s_arp_running = false;
    s_arp_idx     = 0;
    s_arp_owned   = false;
}

/* Reset disc-mode sequencer state (mode change/exit) — deliberately
 * does NOT cut held-key notes: sounds hold where they are until the
 * keys or the patch release them. */
static void fp_disc_reset(void)
{
    fp_strum_reset();
    fp_arp_stop();
    s_strum_last_notch = -1;                  /* re-seed on next entry */
}

/* Right-hand chip readout while a disc mode owns M1. */
static void fp_mode_chip_update(void)
{
    if (s_disc_mode == FP_DISC_FREE || !s_fp_pitch_label) return;
    char buf[24];
    if (s_disc_mode == FP_DISC_STRUM) {
        snprintf(buf, sizeof(buf), "%d HELD", s_held_note_count);
    } else {
        snprintf(buf, sizeof(buf), "BPM %d", (int)lroundf(s_arp_bpm));
    }
    uint32_t col = s_disc_mode_colors[s_disc_mode];
    if (lvgl_port_lock(0)) {
        lv_label_set_text(s_fp_pitch_label, buf);
        lv_obj_set_style_text_color(s_fp_pitch_label, lv_color_hex((int)col), 0);
        lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
        lvgl_port_unlock();
    }
}

/* ── Disc engine tick (runs from freeplay_update, ~100 Hz) ── */
static void fp_disc_tick(float m0_deg, float m1_deg)
{
    (void)m0_deg;
    int64_t now = esp_timer_get_time();

    if (s_disc_mode == FP_DISC_STRUM) {
        /* Roll the queued strum, one note every 15 ms.  A note whose key
         * was released mid-roll is skipped (its off already left). */
        while (s_strum_q_len > 0 && now >= s_strum_next_us) {
            uint8_t n = s_strum_queue[s_strum_q_head++];
            s_strum_q_len--;
            if (fp_note_is_held(n)) {
                sound_comm_send_note(CMD_NOTE_ON, n, s_strum_vel);
            }
            s_strum_next_us += FP_STRUM_STAGGER_US;
            if (s_strum_next_us < now) s_strum_next_us = now + FP_STRUM_STAGGER_US;
        }
        if (s_strum_q_len == 0) s_strum_q_head = 0;
        /* All keys up: drop any roll still in flight (the key releases
         * already sent the note-offs). */
        if (s_held_note_count == 0) fp_strum_reset();
        if (s_held_note_count != s_strum_ui_held) {
            s_strum_ui_held = s_held_note_count;
            if (!fp_menu_active()) fp_mode_chip_update();
        }
    } else if (s_disc_mode == FP_DISC_ARP) {
        /* M1 free-spins: clockwise = BPM up, counter-clockwise = down.
         * While the AUX3 menu holds M1, only track the angle. */
        if (fp_menu_active()) {
            s_arp_prev_valid = true;
            s_arp_prev_deg = m1_deg;
        } else {
        if (!s_arp_prev_valid) {
            s_arp_prev_valid = true;
            s_arp_prev_deg = m1_deg;
        }
        float d = m1_deg - s_arp_prev_deg;
        if (d > 180.0f) d -= 360.0f;
        if (d < -180.0f) d += 360.0f;
        s_arp_prev_deg = m1_deg;
        if (fabsf(d) >= FP_ARP_JOG_DEADBAND) {
            s_arp_bpm += d * FP_ARP_BPM_PER_DEG;
            if (s_arp_bpm < FP_ARP_BPM_MIN) s_arp_bpm = FP_ARP_BPM_MIN;
            if (s_arp_bpm > FP_ARP_BPM_MAX) s_arp_bpm = FP_ARP_BPM_MAX;
            int shown = (int)lroundf(s_arp_bpm);
            if (shown != s_arp_ui_bpm) {
                s_arp_ui_bpm = shown;
                fp_mode_chip_update();
            }
        }
        }

        /* Gate-off the arp note when its time is up. */
        if (s_arp_off_note && now >= s_arp_off_us) {
            sound_comm_send_note(CMD_NOTE_OFF, s_arp_off_note, 0);
            s_arp_off_note = 0;
        }

        if (s_held_note_count > 0) {
            if (now >= s_arp_suppress_until_us) {
                if (!s_arp_running) {
                    s_arp_running = true;
                    s_arp_next_us = now;
                    if (!s_arp_owned) {
                        /* First takeover of this held chord: cut the key
                         * sustains so the arp is the only voice.  Adding
                         * notes later never re-cuts or restarts — the
                         * cycle just carries on from where it was. */
                        uint8_t held[FP_STRUM_MAX_NOTES];
                        int nh = fp_collect_held(held, FP_STRUM_MAX_NOTES);
                        for (int i = 0; i < nh; i++) {
                            sound_comm_send_note(CMD_NOTE_OFF, held[i], 0);
                        }
                        s_arp_owned = true;
                        s_arp_idx   = 0;
                    }
                }
                if (now >= s_arp_next_us) {
                    uint8_t set[FP_STRUM_MAX_NOTES];
                    int n = fp_collect_held(set, FP_STRUM_MAX_NOTES);
                    if (n > 0) {
                        if (s_arp_idx >= n) s_arp_idx = 0;
                        uint8_t note = set[s_arp_idx];
                        s_arp_idx = (s_arp_idx + 1) % n;
                        if (s_arp_off_note) {
                            /* Restrike idiom: stop the previous step's
                             * note before the next attack. */
                            sound_comm_send_note(CMD_NOTE_OFF, s_arp_off_note, 0);
                            s_arp_off_note = 0;
                        }
                        sound_comm_send_note(CMD_NOTE_OFF, note, 0);
                        sound_comm_send_note(CMD_NOTE_ON, note, FP_ARP_VEL);
                        s_arp_off_note = note;
                        int64_t iv = (int64_t)(60000000.0f /
                                               (s_arp_bpm * FP_ARP_STEPS_PER_BEAT));
                        if (iv < 30000) iv = 30000;
                        int64_t gate = iv * 4 / 5;
                        if (gate < 40000) gate = 40000;
                        s_arp_off_us  = now + gate;
                        s_arp_next_us = now + iv;
                    } else {
                        s_arp_next_us = now + 100000;   /* empties later */
                    }
                }
            }
            /* else: a fresh press owns the sound — the arp waits, then
             * resumes its cycle where it left off (no restart, no
             * re-firing of notes that already played). */
        } else if (s_arp_running || s_arp_off_note) {
            fp_arp_stop();                        /* all keys up = stop */
        }
    }
}

static void freeplay_ui_refresh_disc_mode(void)
{
    if (!s_fp_disc_chip) return;
    uint32_t col = s_disc_mode_colors[s_disc_mode];
    if (lvgl_port_lock(0)) {
        if (s_fp_disc_label) {
            lv_label_set_text(s_fp_disc_label, s_disc_mode_names[s_disc_mode]);
            lv_obj_set_style_text_color(s_fp_disc_label, lv_color_hex((int)col), 0);
        }
        lv_obj_set_style_border_color(s_fp_disc_chip, lv_color_hex((int)col), 0);
        if (s_disc_mode != FP_DISC_FREE && s_fp_role_chip) {
            lv_obj_set_style_border_color(s_fp_role_chip, lv_color_hex((int)col), 0);
        }
        lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
        lvgl_port_unlock();
    }
    if (s_disc_mode == FP_DISC_FREE) {
        freeplay_ui_refresh_role();       /* chip back to the M1 role name */
    } else {
        fp_mode_chip_update();            /* "n HELD" / "BPM nnn" readout */
    }
}

static void freeplay_apply_disc_mode(void)
{
    /* Reset sequencer state but hold every sounding note where it is —
     * disc-mode switches never cut notes (the keys own them now). */
    fp_disc_reset();

    /* The AUX3 settings menu closes with the old mode. */
    s_fp_menu_until_us = 0;
    fp_settings_strip_show(false);

    /* M0 is the octave knob in every disc mode — re-sending the detent
     * mode also releases any leftover position hold from the tracker. */
    motor_comm_set_mode(0, MOTOR_MODE_DETENT);
    motor_comm_set_detents(0, 5);

    if (s_disc_mode == FP_DISC_STRUM) {
        /* M1 = the 20-detent strummer: every click the disc is dragged
         * across plays the held keys once (rolled). */
        motor_comm_set_mode(1, MOTOR_MODE_DETENT);
        motor_comm_set_detents(1, FP_STRUM_DETENTS);
        s_strum_last_notch = -1;              /* re-seed notch delta */
        s_strum_last_us    = 0;
        s_strum_ui_held    = -1;
        ESP_LOGI(TAG, "Disc mode → STRUM (M0 octave, M1 %d-detent strummer)",
                 FP_STRUM_DETENTS);
    } else if (s_disc_mode == FP_DISC_ARP) {
        /* M1 free-spins as a tempo wheel for the arpeggiator. */
        if (s_m1_role == M1_BEND) {
            sound_comm_pitch_bend(8192);      /* drop any leftover bend */
        }
        motor_comm_set_mode(1, MOTOR_MODE_FREE_SPIN);
        s_arp_prev_valid = false;
        s_arp_ui_bpm     = -999;
        fp_arp_stop();
        ESP_LOGI(TAG, "Disc mode → ARP (M0 octave, M1 tempo wheel, bpm=%d)",
                 (int)lroundf(s_arp_bpm));
    } else {
        /* M1 returns to the active settings parameter. */
        fp_apply_param_role();
        ESP_LOGI(TAG, "Disc mode → FREE PLAY");
    }
}

void freeplay_cycle_disc_mode(void)
{
    s_disc_mode = (fp_disc_mode_t)(((int)s_disc_mode + 1) % FP_DISC_MODE_COUNT);
    freeplay_apply_disc_mode();
    freeplay_ui_refresh_disc_mode();
}

int freeplay_get_disc_mode(void)
{
    return (int)s_disc_mode;
}

void freeplay_disc_notches(uint8_t m0_notch, uint8_t m1_notch)
{
    (void)m0_notch;
    if (s_disc_mode != FP_DISC_STRUM) return;
    if (fp_menu_active()) return;         /* M1 is the settings knob right now */

    int16_t m1 = (int16_t)m1_notch;
    if (s_strum_last_notch < 0) {         /* first report after entry */
        s_strum_last_notch = m1;
        return;
    }
    int d = ((int)m1 - (int)s_strum_last_notch + FP_STRUM_DETENTS) %
            FP_STRUM_DETENTS;
    if (d == 0) return;
    bool ascending = (d * 2 <= FP_STRUM_DETENTS);   /* shortest direction */
    s_strum_last_notch = m1;

    int64_t now = esp_timer_get_time();
    if (now - s_strum_last_us < FP_STRUM_MIN_GAP_US) return;
    s_strum_last_us = now;

    /* Strum velocity from how hard the disc is being dragged. */
    float v = 0.0f;
    motor_comm_get_velocity_f(1, &v);
    int vel = FP_STRUM_VEL_MIN +
              (int)(fabsf(v) * (FP_STRUM_VEL_MAX - FP_STRUM_VEL_MIN) /
                    FP_STRUM_VEL_FULL_DEG_S);
    if (vel > FP_STRUM_VEL_MAX) vel = FP_STRUM_VEL_MAX;

    fp_strum_trigger(ascending, (uint8_t)vel);
}

void freeplay_restore_motor_state(void)
{
    if (s_disc_mode == FP_DISC_STRUM) {
        /* M0 = octave knob, M1 = the 20-detent strummer (or the AUX3
         * settings parameter while its menu is up). */
        motor_comm_set_mode(0, MOTOR_MODE_DETENT);
        motor_comm_set_detents(0, 5);
        if (fp_menu_active()) {
            fp_apply_param_role();
        } else {
            motor_comm_set_mode(1, MOTOR_MODE_DETENT);
            motor_comm_set_detents(1, FP_STRUM_DETENTS);
        }
        return;
    }
    if (s_disc_mode == FP_DISC_ARP) {
        /* M0 = octave knob, M1 = tempo wheel (or the settings knob). */
        motor_comm_set_mode(0, MOTOR_MODE_DETENT);
        motor_comm_set_detents(0, 5);
        if (fp_menu_active()) fp_apply_param_role();
        else motor_comm_set_mode(1, MOTOR_MODE_FREE_SPIN);
        return;
    }
    fp_apply_param_role();

    if (s_held_note_count > 0 && !s_m0_manual_override) {
        m0_update_cycling();
    }
}

uint16_t freeplay_get_current_patch(void)
{
    return s_current_patch;
}

const char *freeplay_get_patch_name(void)
{
    if (s_current_patch < NUM_PATCHES)
        return s_patch_names[s_current_patch];
    return "?";
}

void freeplay_set_patch(uint16_t fx_id)
{
    if (fx_id < NUM_PATCHES) {
        s_current_patch = fx_id;
        s_last_sound_fx = -1;  /* force re-send on next freeplay_update */
    }
}

void freeplay_note_on(uint8_t note, int8_t octave)
{
    int idx = (int)note - 60;
    if (idx < 0 || idx > 12) return;  /* idx 12 = C_HIGH virtual key */
    uint8_t raw = (uint8_t)(idx + 1);  /* raw 1-12 for piano keys, 13 for C_HIGH */

    /* Skip if already held — prevents duplicate entries from repeat presses */
    for (int i = 0; i < 12; i++) {
        if (s_held_midi_notes[i] == raw) return;
    }

    for (int i = 0; i < 12; i++) {
        if (s_held_midi_notes[i] == 0) {
            s_held_midi_notes[i] = raw;
            break;
        }
    }
    s_held_note_count++;
    if (s_held_note_count == 1) s_m0_cycle_idx = 0;
    s_m0_manual_override = false;
    /* ARP: a fresh press owns the sound for a moment (no doubling) */
    if (s_disc_mode == FP_DISC_ARP) {
        s_arp_suppress_until_us = esp_timer_get_time() + FP_ARP_PRESS_MUTE_US;
    }
    m0_update_position(note, octave);
}

void freeplay_note_off(uint8_t idx)
{
    uint8_t raw = (uint8_t)(idx + 1);
    for (int i = 0; i < 12; i++) {
        if (s_held_midi_notes[i] == raw) {
            s_held_midi_notes[i] = 0;
            if (s_held_note_count > 0) s_held_note_count--;
            break;
        }
    }
}

void freeplay_cycle_tick(void)
{
    int64_t now = esp_timer_get_time();

    if (s_disc_mode != FP_DISC_FREE) return;   /* tracker sleeps in STRUM/ARP */

    if (s_last_cycle_us < 0) s_last_cycle_us = now;
    if (s_held_note_count >= 2 && !s_m0_manual_override &&
        (now - s_last_cycle_us) >= s_m0_cycle_dwell_us) {
        s_last_cycle_us = now;
        m0_update_cycling();
    }
}

void freeplay_update(float m0_deg, float m1_deg, int8_t octave)
{
    /* ── Disc modes: STRUM roll queue + ARP tempo/step engine ── */
    fp_disc_tick(m0_deg, m1_deg);

    /* ── AUX3 settings menu auto-close ── */
    {
        int64_t now_us = esp_timer_get_time();
        if (s_fp_menu_until_us != 0 && now_us >= s_fp_menu_until_us) {
            s_fp_menu_until_us = 0;
            fp_settings_strip_show(false);
            if (s_disc_mode != FP_DISC_FREE) {
                fp_apply_m1_for_disc_mode();   /* M1 back to strummer / tempo */
                fp_mode_chip_update();         /* chip back to the mode readout */
            }
        }
    }

    /* ── MD-1 panel: VOL knob + neon VU meter ── */
    fp_md_vol_update();
    fp_md_vu_step();

    /* ── Send current patch to Board C if changed ── */
    if ((int16_t)s_current_patch != s_last_sound_fx) {
        s_last_sound_fx = (int16_t)s_current_patch;
        sound_comm_set_sound_fx(s_current_patch);
        ESP_LOGI(TAG, "FreePlay: patch %d → %s", s_current_patch,
                 (s_current_patch < NUM_PATCHES) ? s_patch_names[s_current_patch] : "?");
        if (lvgl_port_lock(0)) {
            if (s_fp_engine_label) {
                const char *name = (s_current_patch < NUM_PATCHES) ? s_patch_names[s_current_patch] : "?";
                lv_label_set_text(s_fp_engine_label, name);
            }
            if (s_fp_patch_lbl) {
                lv_label_set_text_fmt(s_fp_patch_lbl, "#%d", (int)s_current_patch);
            }
            fp_ui_apply_accent_locked();
            lvgl_port_unlock();
        }
    }

    /* ── M1: map angle to the active parameter ──
     * Runs in FREE PLAY always, and in STRUM/ARP while the AUX3 menu
     * holds the disc. */
    if (s_disc_mode == FP_DISC_FREE || fp_menu_active()) {
        float norm = m1_deg / 360.0f;
        if (norm < 0.0f) norm = 0.0f;
        if (norm > 1.0f) norm = 1.0f;
        if (s_m1_role == M1_BEND) {
            float signed_deg = m1_deg;
            if (signed_deg > 180.0f) signed_deg -= 360.0f;
            float magnitude = fabsf(signed_deg);
            float signed_norm = 0.0f;
            if (magnitude > M1_BEND_CENTER_DEADBAND_DEG) {
                signed_norm = copysignf(
                    (magnitude - M1_BEND_CENTER_DEADBAND_DEG) /
                    (M1_BEND_TRAVEL_DEG - M1_BEND_CENTER_DEADBAND_DEG),
                    signed_deg);
            }
            if (signed_norm < -1.0f) signed_norm = -1.0f;
            if (signed_norm > 1.0f) signed_norm = 1.0f;
            s_m1_value = (int16_t)lroundf(signed_norm * 127.0f);
        } else if (s_m1_role == M1_MOD) {
            norm = m1_deg / 180.0f;
            if (norm < 0.0f) norm = 0.0f;
            if (norm > 1.0f) norm = 1.0f;
            s_m1_value = (int16_t)(norm * 127.0f);
        } else {
            s_m1_value = (int16_t)(norm * 127.0f);
        }

        static int16_t s_last_m1_val = INT16_MIN;
        static int8_t s_last_m1_role = -1;
        static int64_t s_last_m1_update_us = 0;

        /* A freshly selected parameter waits for the disc to actually
         * move: selecting alone neither changes the stored value nor
         * sends anything (so stepping past ADSR can't activate it). */
        bool respond = true;
        if (s_m1_just_selected) {
            if (s_m1_sel_val == INT16_MIN) {
                s_m1_sel_val = s_m1_value;
                respond = false;
            } else if (s_m1_value == s_m1_sel_val) {
                respond = false;
            } else {
                s_m1_just_selected = false;
            }
        }
        if (!respond) {
            s_m1_value = s_pval[s_m1_role];       /* keep the stored readout */
            s_last_m1_val = s_m1_value;
            s_last_m1_role = (int8_t)s_m1_role;
        } else {
            s_pval[s_m1_role] = s_m1_value;

            /* 20Hz gate: angle packets arrive every ~5ms (200Hz). Repainting
             * the bar/label on every packet keeps the display permanently
             * dirty and the refr passes back-to-back.  A change that lands
             * while the gate is closed is re-detected at the next slot. */
            if (s_m1_value != s_last_m1_val ||
                (int8_t)s_m1_role != s_last_m1_role) {
                int64_t now_us = esp_timer_get_time();
                if (now_us - s_last_m1_update_us >= 50000) {
                    s_last_m1_update_us = now_us;
                    s_last_m1_val = s_m1_value;
                    s_last_m1_role = (int8_t)s_m1_role;

                    uint8_t param_id;
                    switch (s_m1_role) {
                        case M1_BEND: {
                            int32_t raw = 8192;
                            if (s_m1_value >= 0) {
                                raw += ((int32_t)s_m1_value * 8191) / 127;
                            } else {
                                raw += ((int32_t)s_m1_value * 8192) / 127;
                            }
                            sound_comm_pitch_bend((uint16_t)raw);
                            break;
                        }
                        case M1_MOD:    param_id = PARAM_FX_TYPE;        goto send_param;
                        case M1_FILTER: param_id = PARAM_FILTER_CUTOFF;  goto send_param;
                        case M1_RES:    param_id = PARAM_FILTER_RES;     goto send_param;
                        case M1_VIB:    param_id = PARAM_VIBRATO;        goto send_param;
                        case M1_ATK:    param_id = PARAM_ADSR_ATTACK;    goto send_param;
                        case M1_DEC:    param_id = PARAM_ADSR_DECAY;     goto send_param;
                        case M1_SUS:    param_id = PARAM_ADSR_SUSTAIN;   goto send_param;
                        case M1_REL:    param_id = PARAM_ADSR_RELEASE;   goto send_param;
                        default: break;
                        send_param:
                            sound_comm_set_param(param_id, (uint8_t)s_m1_value);
                            break;
                    }

                    if (lvgl_port_lock(0)) {
                        fp_role_chip_refresh_text();   /* "FILT 64" in the chip */
                        lvgl_port_unlock();
                    }
                    fp_settings_strip_sync();
                    fp_md_env_update();                /* live A/D/S/R curve + faders */
                }
            }
        }
    }

    /* ── Octave display + meter ── */
    if (octave != s_fp_last_octave) {
        s_fp_last_octave = octave;
        if (lvgl_port_lock(0)) {
            if (s_fp_octave_label) {
                char obuf[24];
                int oct_num = 4 + (int)octave;
                if (s_held_note_count >= 2)
                    snprintf(obuf, sizeof(obuf), "Cycle: C%d", oct_num);
                else
                    snprintf(obuf, sizeof(obuf), "C%d", oct_num);
                lv_label_set_text(s_fp_octave_label, obuf);
            }
            /* Recolour meter with WS2812 octave colours */
            fp_ui_oct_segments_locked();
            lvgl_port_unlock();
        }
    }
}
