/*
 * mode_freeplay.c — Free Play mode handler
 * Extracted from synthesizer_app.c
 */
#include "mode_freeplay.h"
#include "core/synthesizer_app.h"
#include "core/patch_names.h"
#include "md7_protocol.h"
#include "comm/motor_comm.h"
#include "comm/sound_comm.h"
#include "modes/mode_sfx.h"
#include "modes/mode_beat_sampler.h"   /* slot-name cache (load_info.json sync) */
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
lv_obj_t *s_fp_pitch_label  = NULL;

/* ── Patch browsing ──────────────────────────────
 * NUM_PATCHES comes from md7_protocol.h — Board C hard-codes the same bank
 * size (AMY's patch table), so the two must never diverge. */

/* ── User sample slot playback (freeplay SFX slots 258..359) ──────
 * Selecting a user slot in the SFX browser arms Board C's PATCH SAMPLER:
 * the slot's WAV is decoded into a RAM PCM preset and wrapped in user
 * patch 1024 on a dedicated 8-voice synth — every key then renders
 * through AMY's own voice allocator (true polyphony, voice stealing).
 * Selecting a factory patch disarms it.  Trim + base tune are baked in
 * when C (re)arms (load_info.json is the single source of truth). */
static uint16_t s_user_slot = 0xFFFF;      /* active user slot (0xFFFF = none) */
static uint8_t  s_us_phase = 0;            /* 0 idle, 1 arm sent, 2 armed */
static uint16_t s_us_bank_slot = 0xFFFF;   /* slot currently armed on Board C */
static bool     s_us_bank_valid = false;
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
 * Twelve parameters share the M1 disc: the expression + filter roles
 * (BEND/MOD/FILT/RES + filter ENV/KBD/TYPE) and the VIB/ADSR group.
 * AUX3 steps through them in every disc mode and the bottom strip
 * shows all twelve values at once. */
typedef enum {
    M1_BEND = 0, M1_MOD, M1_FILTER, M1_RES, M1_FENV, M1_KBD, M1_FTYPE,
    M1_VIB, M1_ATK, M1_DEC, M1_SUS, M1_REL,
    M1_ROLE_COUNT
} m1_role_t;
static m1_role_t s_m1_role = M1_BEND;
static const char *s_m1_role_names[M1_ROLE_COUNT] = {
    "BEND", "MOD", "FILT", "RES", "ENV", "KBD", "TYPE",
    "VIB", "ATK", "DEC", "SUS", "REL"
};
/* Compact names for the Ø24 knob row and the 34-px AUX3 strip cells —
 * "BEND" ("MOD") measure ~38 (29) px at Montserrat 12 and would wrap. */
static const char *s_m1_short_names[M1_ROLE_COUNT] = {
    "BND", "MOD", "FILT", "RES", "ENV", "KBD", "TYPE",
    "VIB", "ATK", "DEC", "SUS", "REL"
};
static int16_t s_m1_value = 0;
/* Last value per parameter — the strip displays all of them.
 * FTYPE starts at 48 (zone LP24) — the Juno voices' carrier filter is
 * LPF24, so the selector's resting highlight matches the sounding patch. */
static int16_t s_pval[M1_ROLE_COUNT] = { 0, 0, 127, 64, 64, 64, 48,
                                         0, 0, 0, 127, 0 };
static bool    s_m1_just_selected;    /* a selected param waits for a turn */
static int16_t s_m1_sel_val = INT16_MIN;
/* FTYPE 4-way selector: stepped by rotation deltas in freeplay_update() */
static float   s_ftype_prev_deg;
static float   s_ftype_acc;
static bool    s_ftype_seeded;
static uint8_t s_last_ftype_sent = 0xFF;   /* zone Board C has */
/* MIDI changes waiting for the send gate: one bit per role. */
static uint16_t s_midi_dirty;
static uint16_t s_midi_bend_raw = 8192;
#define M1_BEND_TRAVEL_DEG          90.0f
#define M1_BEND_CENTER_DEADBAND_DEG 1.5f

/* ── AUX3 settings menu (global across the disc modes) ──
 * No overlay strip any more: the selected control lights up directly on
 * the panel (fp_role_highlight_update) for this long after AUX3. */
#define FP_MENU_HOLD_US  8000000
static int64_t s_fp_menu_until_us;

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
static void fp_role_highlight_update(void);
static void fp_role_chip_sync(void);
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

/* Patch name in the top chip.  The label needs a fixed height or LVGL's
 * LONG_DOT cannot clip it to one line (it wraps and spills out of the chip);
 * the longest names also drop to Montserrat 12 so they still fit whole. */
static void fp_set_engine_name_locked(const char *name)
{
    if (!s_fp_engine_label) return;
    size_t len = name ? strlen(name) : 0;
    const lv_font_t *font = (len > 29) ? &lv_font_montserrat_10
                          : (len > 26) ? &lv_font_montserrat_12
                                       : &lv_font_montserrat_14;
    lv_obj_set_style_text_font(s_fp_engine_label, font, 0);
    lv_obj_set_height(s_fp_engine_label, (len > 29) ? 13 : (len > 26) ? 15 : 17);
    lv_label_set_text(s_fp_engine_label, name ? name : "");
}
static lv_obj_t *s_fp_oct_seg[5]   = { NULL };  /* octave meter segments */
static int8_t    s_fp_last_octave  = -99;
static uint32_t  s_fp_accent_color = 0x00FFCC;

/* Per-parameter vibrant colours (BEND amber, MOD magenta, FILT cyan,
 * RES purple, filter ENV rose / KBD green / TYPE yellow, VIB teal,
 * ADSR warm / blue / violet) */
static const uint32_t s_fp_role_colors[M1_ROLE_COUNT] = {
    0xFFAA00, 0xFF55CC, 0x55CCFF, 0xAA88FF,
    0xFF6688, 0x44EE99, 0xEEDD44,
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

/* Filter-type selector — the FTYP role maps the M1 knob's travel to four
 * zones (design node 1:2's LP / BP / HP buttons + AMY's 24 dB LPF). */
static const char *s_ftype_names[4] = { "LP12", "LP24", "BP", "HP" };
static int fp_ftype_zone(int16_t v)
{
    if (v >= 96) return 3;
    if (v >= 64) return 2;
    if (v >= 32) return 1;
    return 0;
}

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
    /* M0 note-tracking is a Free Play feature — key presses in other modes
     * (Beat & Sampler's kit cursor, Sequencer, …) must never move or
     * engage M0 via set_angle. */
    if (synthesizer_app_get_mode() != SYNTH_MODE_FREE_PLAY) return;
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

/* Recolour role chip for the active M1 role (FREE PLAY only — in
 * STRUM/ARP the chip always shows the mode readout, never AUX3 state). */
static void freeplay_ui_refresh_role(void)
{
    if (s_disc_mode != FP_DISC_FREE) return;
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
#define MD_FADER_H   42
#define MD_FADER_Y   80     /* track top: 80..122, labels at 124 */
#define MD_VU_BARS   22    /* 22 x 2 px = the window's 44 px inner height */
/* Neon VU palette: green below 80 %, red from the segment that first
 * lights once the level passes 80 % (segment 16 of 20 spans 80-85 %). */
#define MD_VU_GREEN    0x34D399   /* same green as the patch-number column */
#define MD_VU_RED      0xD6285B   /* cherry / purple-leaning red */
#define MD_VU_RED_FROM 18  /* top 4 bars */
/* Repaint cap for the meter: with notes sounding the level stream moves
 * at up to 50 Hz, and every level-change repaint costs a render area —
 * 25 Hz is visually identical for a level meter. */
#define MD_VU_PAINT_MIN_US 40000

static lv_obj_t *s_md_env_line = NULL;
static lv_obj_t *s_md_fader_fill[4]  = { NULL };
static lv_obj_t *s_md_fader_thumb[4] = { NULL };
static lv_obj_t *s_md_fader_track[4] = { NULL };   /* AUX3 highlight target */
static lv_obj_t *s_md_fader_lbl[4]   = { NULL };
static lv_obj_t *s_md_vol_arc  = NULL;   /* lv_arc — real circular value arc */
static lv_obj_t *s_md_vol_dot  = NULL;
static lv_obj_t *s_md_vol_cap  = NULL;   /* "SPEAKER VOL"/"HEADPHONE VOL"/"USB VOL" */
static lv_obj_t *s_md_vol_val  = NULL;   /* active output volume, e.g. "62%" */
static lv_obj_t *s_md_meter_bar[MD_VU_BARS] = { NULL };
static lv_obj_t *s_md_knob_arc[6] = { NULL };   /* BEND/MOD/FILT/RES/ENV/KBD arcs */
static lv_obj_t *s_md_knob_val[6] = { NULL };
static lv_obj_t *s_md_knob_ring[6] = { NULL };  /* ring outlines — AUX3 highlight */
static int16_t   s_md_knob_last[6] = { INT16_MIN, INT16_MIN, INT16_MIN,
                                       INT16_MIN, INT16_MIN, INT16_MIN };
static lv_obj_t *s_md_ftype_btn[4] = { NULL };  /* LP12/LP24/BP/HP selector */
static lv_obj_t *s_md_ftype_lbl[4] = { NULL };
static lv_obj_t *s_md_ftype_frame = NULL;       /* selector outline — AUX3 highlight */
static lv_obj_t *s_md_vib_chip = NULL;          /* VIB readout — AUX3 highlight */
static lv_obj_t *s_md_vib_lbl  = NULL;
static int8_t    s_md_ftype_last = -1;
static int16_t   s_md_env_last[4] = { -1, -1, -1, -1 };
static uint8_t   s_md_vol_last = 255;
static int8_t    s_md_vol_kind_last = -1;
static bool      s_md_vol_loading_last = false;
static int8_t    s_md_vu_level = 0;
static int8_t    s_md_vu_shown = -1;
static bool      s_md_vu_lit[MD_VU_BARS] = { false };  /* mirrored on-screen state */
static int64_t   s_md_vu_step_us;
static int64_t   s_md_vu_paint_us;
/* Real-VU stream control (Board C streams only while this page is shown) */
static bool      s_vu_stream_on = false;
static int64_t   s_vu_assert_us;
#define VU_REASSERT_US 5000000

static lv_point_precise_t s_md_env_pts[5];

/* Waveform scope under the OCT meter */
static lv_obj_t *s_md_wave_line = NULL;
static lv_point_precise_t s_md_wave_pts[128];
/* Scope vertical scale: 127 = 0 dBFS and the box spans
 * MD_WAVE_DISPLAY_DB, so each third of the height is 20 dB.
 *
 * A linear-amplitude trace cannot survive the headphone law — OUT1 moves
 * 1.5 dB per knob step, which makes 30 % already -34.5 dB, so a chord drew
 * as a flat line anywhere below half volume.  On this dB scale the same
 * chord still fills a quarter of the box at 30 %, while the trace visibly
 * shrinks with the volume.  127*x^(1/3) is exactly a 60 dB log window. */
#define MD_WAVE_DISPLAY_DB 60.0f
/* Last (role, value) pushed to the role chip by fp_role_chip_sync */
static int16_t s_chip_sync_val  = INT16_MIN;
static int8_t  s_chip_sync_role = -1;

/* Role chip text: drop to Montserrat 12 for the widest strings so a full
 * value such as "BEND +100" still fits the chip instead of being clipped. */
static void fp_role_chip_set(const char *txt)
{
    if (!s_fp_pitch_label) return;
    bool small = txt && strlen(txt) > 8;
    lv_obj_set_style_text_font(s_fp_pitch_label,
                               small ? &lv_font_montserrat_12
                                     : &lv_font_montserrat_14, 0);
    lv_label_set_text(s_fp_pitch_label, txt ? txt : "");
}

/* "FILT 64" — the role chip doubles as the live value readout. */
static void fp_role_chip_refresh_text(void)
{
    if (!s_fp_pitch_label) return;
    if (s_disc_mode != FP_DISC_FREE) return;   /* the disc mode owns the chip */
    char buf[24];
    if (s_m1_role == M1_BEND) {
        snprintf(buf, sizeof(buf), "%s %+d",
                 s_m1_role_names[s_m1_role], (int)s_pval[s_m1_role]);
    } else if (s_m1_role == M1_FTYPE) {
        snprintf(buf, sizeof(buf), "%s %s",
                 s_m1_role_names[s_m1_role],
                 s_ftype_names[fp_ftype_zone(s_pval[s_m1_role])]);
    } else {
        snprintf(buf, sizeof(buf), "%s %d",
                 s_m1_role_names[s_m1_role], (int)s_pval[s_m1_role]);
    }
    fp_role_chip_set(buf);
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
         * Box is 75x54 at (258,22): 3-4 px inner padding all round. */
        const int x0 = 3, x1 = 70, y_top = 4, y_bot = 49;
        int xa = x0 + 2 + (v[0] * 14) / 127;
        int xd = xa + 4 + (v[1] * 14) / 127;
        int xr = x1 - 2 - (v[3] * 14) / 127;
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
                lv_obj_set_y(s_md_fader_fill[i], MD_FADER_Y + MD_FADER_H - 1 - h);
            }
            lv_obj_set_y(s_md_fader_thumb[i], MD_FADER_Y + MD_FADER_H - 3 - h);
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
    bool loading = sound_comm_usb_audio_is_loading();
    if (vol > 100) vol = 100;
    if (vol == s_md_vol_last && kind == (uint8_t)s_md_vol_kind_last &&
        loading == s_md_vol_loading_last) return;
    s_md_vol_last = vol;
    s_md_vol_kind_last = (int8_t)kind;
    s_md_vol_loading_last = loading;

    if (lvgl_port_lock(0)) {
        lv_arc_set_value(s_md_vol_arc, (int32_t)vol);

        /* Cyan tip dot riding the arc lane (centre (381,57), r 17.5) */
        float ang = (135.0f + 270.0f * (float)vol / 100.0f) * 3.14159265f / 180.0f;
        lv_obj_set_pos(s_md_vol_dot,
                       (lv_coord_t)(lroundf(381.0f + 17.5f * cosf(ang)) - 2),
                       (lv_coord_t)(lroundf(57.0f + 17.5f * sinf(ang)) - 2));
        lv_obj_remove_flag(s_md_vol_dot, LV_OBJ_FLAG_HIDDEN);

        /* Readout of the active output only.  While a just-inserted USB
         * device is still starting its stream, say so instead of showing
         * the stale local output until the switch happens. */
        static const char *out_names[3] = {
            "SPK VOL", "HP VOL", "USB VOL"
        };
        if (loading) {
            lv_label_set_text(s_md_vol_cap, "LOADING...");
            lv_obj_set_style_text_color(s_md_vol_cap,
                                        lv_color_hex(0x4DA6FF), 0);
            lv_label_set_text(s_md_vol_val, "--");
        } else {
            lv_label_set_text(s_md_vol_cap, out_names[kind > 2 ? 0 : kind]);
            lv_obj_set_style_text_color(s_md_vol_cap,
                                        lv_color_hex(0x606078), 0);
            lv_label_set_text_fmt(s_md_vol_val, "%u%%", (unsigned)vol);
        }

        lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
        lvgl_port_unlock();
    }
}

/* Filter-section knobs: BEND/MOD/FILT/RES/ENV/KBD as round 270° arcs
 * (same primitive as the VOL knob, per design node 1:2's FILTER column).
 * BEND is bipolar (-127..127 shown centred on a 0..254 arc), the rest
 * 0..127.  The LP12/LP24/BP/HP selector highlights the FTYP role's zone. */
static void fp_md_knobs_update(void)
{
    /* Values change at most every poll tick; the knob labels/arcs are a
     * secondary readout of the same value the role chip shows, and every
     * extra invalidated area costs a full small-area render pass.  Cap
     * their refresh at 20 Hz — the chip stays at full rate. */
    static int64_t s_knob_upd_us = 0;
    int64_t knob_now = esp_timer_get_time();
    bool knob_due = (knob_now - s_knob_upd_us) >= 50000;

    for (int i = 0; i < 6; i++) {
        int16_t v = s_pval[M1_BEND + i];
        if (v == s_md_knob_last[i]) continue;
        if (!knob_due) continue;             /* draw later, keep last */
        s_md_knob_last[i] = v;
        s_knob_upd_us = knob_now;
        if (!s_md_knob_arc[i] || !s_md_knob_val[i]) continue;
        if (lvgl_port_lock(0)) {
            if (i == 0) {                       /* M1_BEND — bipolar */
                lv_arc_set_value(s_md_knob_arc[i], (int32_t)v + 127);
                lv_label_set_text_fmt(s_md_knob_val[i], "%+d", (int)v);
            } else {
                lv_arc_set_value(s_md_knob_arc[i], (int32_t)v);
                lv_label_set_text_fmt(s_md_knob_val[i], "%d", (int)v);
            }
            lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
            lvgl_port_unlock();
        }
    }

    /* Filter-type selector — four equal zones across the FTYP value. */
    int zone = fp_ftype_zone(s_pval[M1_FTYPE]);
    if (zone != s_md_ftype_last) {
        s_md_ftype_last = (int8_t)zone;
        if (lvgl_port_lock(0)) {
            for (int i = 0; i < 4; i++) {
                if (!s_md_ftype_btn[i]) continue;
                bool act = (i == zone);
                uint32_t col = s_fp_role_colors[M1_FTYPE];
                lv_obj_set_style_bg_color(s_md_ftype_btn[i],
                    lv_color_hex(act ? 0x2B2714 : 0x101720), 0);
                lv_obj_set_style_border_color(s_md_ftype_btn[i],
                    lv_color_hex(act ? (int)col : 0x2A3448), 0);
                if (s_md_ftype_lbl[i])
                    lv_obj_set_style_text_color(s_md_ftype_lbl[i],
                        lv_color_hex(act ? (int)col : 0x606078), 0);
            }
            lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
            lvgl_port_unlock();
        }
    }
}

static void fp_md_vu_paint(void)
{
    /* Only restyle segments whose lit state actually changed: a full
     * 20-bar repaint issues 40 style refreshes, and on this board every
     * extra invalidated area costs a whole small-area render pass.  With
     * notes sounding the level arrives at up to 50 Hz, which made the
     * scope and value readouts visibly drop while a chord was held. */
    if (lvgl_port_lock(0)) {
        bool any = false;
        for (int i = 0; i < MD_VU_BARS; i++) {
            bool lit = (i < s_md_vu_level);
            if (lit == s_md_vu_lit[i]) continue;
            s_md_vu_lit[i] = lit;
            uint32_t col = lit
                ? (uint32_t)((i >= MD_VU_RED_FROM) ? MD_VU_RED : MD_VU_GREEN)
                : 0x080810;   /* unlit = window fill, so it disappears */
            lv_obj_set_style_bg_color(s_md_meter_bar[i], lv_color_hex((int)col), 0);
            lv_obj_set_style_border_color(s_md_meter_bar[i], lv_color_hex((int)col), 0);
            any = true;
        }
        if (any) {
            lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
        }
        lvgl_port_unlock();
    }
}

/* ── Post-fader metering ───────────────────────────────────────
 * Board C measures the peak of its DIGITAL output, before the volume the
 * user is listening at: the speaker/headphone level is applied in the
 * codec's analogue stage and the USB level by the host, so a quiet setting
 * still measured as loud.  The meter and the scope are scaled by that
 * volume here, so both are proportional to what actually comes out of the
 * active output (USB while streaming, headphone when plugged, speaker
 * otherwise) — the same value the VOL knob shows.
 *
 * The gain follows each output's OWN dB curve, not a linear percentage:
 *   speaker  ES8388 OUT2 — quadratic taper over the 19 dB the amplifier is
 *            allowed to move (volume_to_out2_reg): linear in percent would
 *            read far too high in the top half of the knob;
 *   headphone ES8388 OUT1 — 1.5 dB per register step from -45 dB (0x00) to
 *            +4.5 dB (0x21), so the knob is linear in dB;
 *   USB      the UAC host spreads the knob linearly over the ATTACHED
 *            device's advertised range, which Board A cannot read back; the
 *            common -60..0 dB range is assumed (FP_OUTPUT_USB_RANGE_DB).
 * All three are referenced to their 100 % setting, so full volume = unity.
 *
 * The VU level is already sqrt-compressed (100*sqrt(peak/full-scale)), so
 * the amplitude gain must enter under the root: level * sqrt(gain).  The
 * scope carries raw samples, so it takes the gain directly. */
#define FP_OUTPUT_USB_RANGE_DB 60.0f   /* UAC devices commonly advertise -60..0 */

static float fp_output_gain(void)
{
    uint8_t pct = synthesizer_app_current_nav_volume();
    if (pct > 100) pct = 100;
    float db;
    switch (synthesizer_app_current_nav_output()) {
    case 2: {                                  /* USB */
        db = -FP_OUTPUT_USB_RANGE_DB * (100.0f - (float)pct) / 100.0f;
        break;
    }
    case 1: {                                  /* headphone */
        int step = (pct * 33 + 50) / 100;      /* volume_to_out1_reg() */
        db = (float)step * 1.5f - 49.5f;       /* relative to +4.5 dB at 100 % */
        break;
    }
    default: {                                 /* speaker */
        float left = 100.0f - (float)pct;
        db = -(left * left * 19.0f) / 10000.0f;   /* volume_to_out2_reg() */
        break;
    }
    }
    return powf(10.0f, db / 20.0f);
}

/* Real VU: Board C streams its output peak (50 Hz) while this page is
 * shown.  Instant attack onto the received level; 20-bar meter with
 * 50 ms/bar decay (~1 s full-scale fall). */
static uint8_t s_vu_force = 0;   /* debug: non-zero pins the meter level */

void freeplay_debug_force_vu(uint8_t level)
{
    s_vu_force = level;
}

static void fp_md_vu_step(void)
{
    int64_t now = esp_timer_get_time();

    bool forced = (s_vu_force != 0);
    uint8_t lvl = forced ? 100 : sound_comm_get_vu_level();
    int8_t target = forced ? (int8_t)s_vu_force : 0;
    if (!forced && lvl > 0) {
        /* Post-fader: sqrt(gain) because the level itself is a sqrt curve. */
        float g = sqrtf(fp_output_gain());
        lvl = (uint8_t)((float)lvl * g + 0.5f);
    }
    if (lvl > 0) {
        target = (int8_t)(((int)lvl * MD_VU_BARS + 99) / 100);   /* ceil */
        if (target < 1) target = 1;
        if (target > MD_VU_BARS) target = MD_VU_BARS;
    }

    if (target >= s_md_vu_level) {
        s_md_vu_level = target;
        s_md_vu_step_us = now;
    } else if (forced) {
        s_md_vu_level = target;
        s_md_vu_step_us = now;
    } else if (s_md_vu_level > 0 && now - s_md_vu_step_us >= 50000) {
        s_md_vu_step_us = now;
        s_md_vu_level--;
    }
    if (s_md_vu_level != s_md_vu_shown &&
        (now - s_md_vu_paint_us) >= MD_VU_PAINT_MIN_US) {
        s_md_vu_paint_us = now;
        s_md_vu_shown = s_md_vu_level;
        fp_md_vu_paint();
    }

    /* Re-assert the streams periodically — covers a Board C reboot */
    if (s_vu_stream_on && (now - s_vu_assert_us) >= VU_REASSERT_US) {
        s_vu_assert_us = now;
        sound_comm_set_vu_stream(true);
        sound_comm_set_wave_stream(true);
    }
}

/* Waveform scope: redraw only when a fresh (stable) frame arrives.
 * The wire carries int16>>8, so ±127 is full scale: drawn 1:1 the trace
 * height IS the output level.  It used to normalise every frame to ~87 % of
 * the box, which is why the scope looked permanently maxed once the bus
 * calibration went up — a single piano voice peaks at ~33 and a chord at
 * ~57, so the "quiet output" premise no longer held and the normaliser
 * pinned every frame at full scale.  A genuinely quiet frame still gets a
 * bounded boost so a soft patch is not a flat line; gain drops fast (0.6)
 * and rises slowly (0.25). */
static void fp_md_wave_update(void)
{
    if (!s_md_wave_line) return;

    static uint32_t s_wave_drawn_gen;
    uint32_t gen = sound_comm_get_wave_gen();
    if (gen == s_wave_drawn_gen) return;   /* no fresh frame yet */

    /* Every 2nd frame: a full-area SW redraw of the 64-segment trace is
     * the single most expensive repaint on this bus, and with it running
     * at Board C's full stream rate the LVGL pass couldn't also repaint
     * the M1 value readouts every frame.  ~15 Hz still reads as a live
     * scope; the value chips now update on every pass. */
    static uint8_t s_wave_skip;
    if (++s_wave_skip & 1) {
        s_wave_drawn_gen = gen;
        return;
    }

    int8_t w[128];
    uint8_t n = sound_comm_get_waveform(w, sizeof(w));
    if (n < 2) return;                     /* torn read — retry next call */

    s_wave_drawn_gen = gen;

    const float gain = fp_output_gain();   /* the output's own dB curve */

    /* Dense trace check: 64 output points (peak-preserving fold of pairs)
     * is plenty for a 90-px box and halves lv_line's per-segment draw
     * cost — the trace is the most expensive repaint on screen. */
    uint8_t m = (uint8_t)((n + 1) / 2);
    if (m < 2) return;                             /* degenerate frame */
    for (int i = 0; i < m; i++) {
        int32_t a = w[i * 2];
        int32_t b = (i * 2 + 1 < n) ? w[i * 2 + 1] : a;
        int32_t v = (a < 0 ? -a : a) >= (b < 0 ? -b : b) ? a : b;
        /* Post-fader, then mapped onto the dB window: |v|*gain is the level
         * the active output actually produces. */
        float lvl = (v < 0 ? -(float)v : (float)v) * gain / 127.0f;
        if (lvl > 1.0f) lvl = 1.0f;
        lvl = 127.0f * cbrtf(lvl);        /* 60 dB across the box */
        v = (v < 0) ? -(int32_t)(lvl + 0.5f) : (int32_t)(lvl + 0.5f);
        if (v > 127)  v = 127;
        if (v < -127) v = -127;
        s_md_wave_pts[i].x = 2 + (i * 80) / (m - 1);
        s_md_wave_pts[i].y = 50 - (v * 46) / 127;  /* centred in the 85x100 box */
    }

    if (lvgl_port_lock(0)) {
        lv_line_set_points(s_md_wave_line, s_md_wave_pts, m);
        lv_obj_remove_flag(s_md_wave_line, LV_OBJ_FLAG_HIDDEN);
        lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
        lvgl_port_unlock();
    }
}

/* Live MD-1 panel driver — runs inside the LVGL task at 50 Hz (timer
 * created in freeplay_ui_enter). Running these from the poll task meant
 * blocking on the LVGL mutex for a full render each frame, which capped
 * the panel at ~33 fps and stuttered the scope whenever note-heavy
 * renders got longer. The helpers' recursive port lock is a no-op here. */
static lv_timer_t *s_md_live_timer = NULL;

static void fp_md_live_timer_cb(lv_timer_t *t)
{
    (void)t;
    if (!s_fp_ui_root || lv_obj_has_flag(s_fp_ui_root, LV_OBJ_FLAG_HIDDEN)) return;
    fp_role_chip_sync();          /* role chip text + AUX3 highlight (value-driven) */
    fp_md_env_update();           /* ADSR curve + faders */
    fp_md_vol_update();
    fp_md_knobs_update();
    fp_md_vu_step();
    fp_md_wave_update();          /* scope trace (decimated, see update fn) */
}

/* Build the ENVELOPE + OUTPUT sections (called from ui_create). */
static void fp_md_panel_create(void)
{
    static const char *fader_lbl = "ADSR";

    /* Envelope curve display — directly above the A/D/S/R faders
     * (75x54 box at (258,22), flush with the patch chip's right edge;
     * the fader tracks start at y = 80) */
    fp_make_rect(s_fp_ui_root, 258, 22, 75, 54, 0x080810, 0x1E1E26);
    s_md_env_line = lv_line_create(s_fp_ui_root);
    lv_obj_set_pos(s_md_env_line, 258, 22);
    lv_obj_set_style_line_width(s_md_env_line, 2, 0);
    lv_obj_set_style_line_color(s_md_env_line, lv_color_hex(0x7B61FF), 0);
    lv_obj_set_style_line_rounded(s_md_env_line, true, 0);
    lv_obj_set_style_pad_all(s_md_env_line, 0, 0);
    lv_obj_add_flag(s_md_env_line, LV_OBJ_FLAG_HIDDEN);

    /* A/D/S/R faders — 4 columns, 17 px pitch */
    for (int i = 0; i < 4; i++) {
        lv_coord_t cx = (lv_coord_t)(259 + i * 19);
        s_md_fader_track[i] = fp_make_rect(s_fp_ui_root, cx + 4, MD_FADER_Y, 8,
                                           MD_FADER_H, 0x17171C, 0x232330);
        s_md_fader_fill[i] = fp_make_rect(s_fp_ui_root, cx + 6,
                                          MD_FADER_Y + MD_FADER_H - 3, 4, 2,
                                          0x7B61FF, 0x7B61FF);
        lv_obj_set_style_radius(s_md_fader_fill[i], 2, 0);
        lv_obj_add_flag(s_md_fader_fill[i], LV_OBJ_FLAG_HIDDEN);
        s_md_fader_thumb[i] = fp_make_rect(s_fp_ui_root, cx + 2,
                                           MD_FADER_Y + MD_FADER_H - 4, 12, 7,
                                           0x2A2A38, 0x7B61FF);
        lv_obj_set_style_radius(s_md_fader_thumb[i], 2, 0);

        lv_obj_t *lab = lv_label_create(s_fp_ui_root);
        lv_label_set_text_fmt(lab, "%c", fader_lbl[i]);
        lv_obj_set_style_text_color(lab, lv_color_hex(0x606078), 0);
        lv_obj_set_style_text_font(lab, &lv_font_montserrat_12, 0);
        lv_obj_set_style_pad_all(lab, 0, 0);
        lv_obj_set_width(lab, 16);
        lv_obj_set_style_text_align(lab, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_height(lab, 15);       /* same band as the VIB 0 chip */
        /* Centre the 16 px label box on the 8 px track (cx+4 .. cx+11) so the
         * letter sits under its fader; cx+2 left it 2 px right of centre. */
        lv_obj_set_pos(lab, cx, 127);
        s_md_fader_lbl[i] = lab;
    }

    /* VIB readout (it has no knob on the panel) — sits in the OSC column's
     * empty bottom-left corner; lights up while VIB owns the AUX3 edit. */
    s_md_vib_chip = fp_make_rect(s_fp_ui_root, 174, 128, 80, 14,
                                 0x101720, 0x2A3448);
    s_md_vib_lbl = lv_label_create(s_md_vib_chip);
    lv_label_set_text(s_md_vib_lbl, "VIB 0");
    lv_obj_set_style_text_color(s_md_vib_lbl, lv_color_hex(0x606078), 0);
    lv_obj_set_style_text_font(s_md_vib_lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_pad_all(s_md_vib_lbl, 0, 0);
    lv_obj_center(s_md_vib_lbl);

    /* FILTER slot (design node 1:2): six round 270° arcs in a 4×2 grid —
     * row 1 the expression + filter knobs (BEND/MOD/FILT/RES), row 2 the
     * filter envelope amount (ENV) and key tracking (KBD) — plus the
     * LP12/LP24/BP/HP type selector in the bottom row's free cells.
     * Name above, value below; BEND bipolar (0..254, centre 127). */
    for (int i = 0; i < 6; i++) {
        lv_coord_t cx = (lv_coord_t)(113 + (i % 4) * 40);   /* label box starts at x=95 */
        lv_coord_t cy = (lv_coord_t)((i < 4) ? 49 : 111);
        uint32_t col = s_fp_role_colors[M1_BEND + i];

        lv_obj_t *kring = lv_obj_create(s_fp_ui_root);
        lv_obj_set_size(kring, 32, 32);
        lv_obj_set_pos(kring, cx - 16, cy - 16);
        lv_obj_set_style_radius(kring, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(kring, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(kring, 3, 0);
        lv_obj_set_style_border_color(kring, lv_color_hex(0x22222A), 0);
        lv_obj_clear_flag(kring, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scrollbar_mode(kring, LV_SCROLLBAR_MODE_OFF);
        s_md_knob_ring[i] = kring;

        s_md_knob_arc[i] = lv_arc_create(s_fp_ui_root);
        lv_obj_set_size(s_md_knob_arc[i], 32, 32);
        lv_obj_set_pos(s_md_knob_arc[i], cx - 16, cy - 16);
        lv_arc_set_rotation(s_md_knob_arc[i], 135);
        lv_arc_set_bg_angles(s_md_knob_arc[i], 0, 270);
        lv_arc_set_range(s_md_knob_arc[i], 0, (i == 0) ? 254 : 127);
        lv_obj_remove_style(s_md_knob_arc[i], NULL, LV_PART_KNOB);
        lv_obj_remove_flag(s_md_knob_arc[i], LV_OBJ_FLAG_CLICKABLE);
        lv_obj_clear_flag(s_md_knob_arc[i], LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scrollbar_mode(s_md_knob_arc[i], LV_SCROLLBAR_MODE_OFF);
        lv_obj_set_style_pad_all(s_md_knob_arc[i], 0, 0);
        lv_obj_set_style_arc_opa(s_md_knob_arc[i], LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_arc_width(s_md_knob_arc[i], 3, LV_PART_INDICATOR);
        lv_obj_set_style_arc_color(s_md_knob_arc[i], lv_color_hex((int)col),
                                   LV_PART_INDICATOR);
        lv_obj_set_style_arc_rounded(s_md_knob_arc[i], true, LV_PART_INDICATOR);

        lv_obj_t *klab = lv_label_create(s_fp_ui_root);
        lv_label_set_text(klab, s_m1_short_names[M1_BEND + i]);
        lv_obj_set_style_text_color(klab, lv_color_hex((int)col), 0);
        lv_obj_set_style_text_font(klab, &lv_font_montserrat_12, 0);
        lv_obj_set_style_pad_all(klab, 0, 0);
        lv_obj_set_width(klab, 36);
        lv_obj_set_style_text_align(klab, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_height(klab, 13);      /* trim the empty tail of the line */
        lv_obj_set_pos(klab, cx - 18, cy - 30);

        s_md_knob_val[i] = lv_label_create(s_fp_ui_root);
        lv_label_set_text(s_md_knob_val[i], "0");
        lv_obj_set_style_text_color(s_md_knob_val[i], lv_color_hex((int)col), 0);
        lv_obj_set_style_text_font(s_md_knob_val[i], &lv_font_montserrat_12, 0);
        lv_obj_set_style_pad_all(s_md_knob_val[i], 0, 0);
        lv_obj_set_width(s_md_knob_val[i], 36);
        lv_obj_set_style_text_align(s_md_knob_val[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_height(s_md_knob_val[i], 13);
        lv_obj_set_pos(s_md_knob_val[i], cx - 18, cy + 18);
    }

    /* Filter-type selector — 2×2 cluster in the bottom row's free cells
     * (design node 1:2's LP / BP / HP buttons + AMY's 24 dB LPF).  The
     * outline lights up while TYPE owns the AUX3 edit. */
    s_md_ftype_frame = fp_make_rect(s_fp_ui_root, 174, 81, 80, 44,
                                    0x000000, 0x22222A);
    lv_obj_set_style_bg_opa(s_md_ftype_frame, LV_OPA_TRANSP, 0);
    lv_obj_set_style_radius(s_md_ftype_frame, 4, 0);
    for (int i = 0; i < 4; i++) {
        /* Seated evenly in the 88x44 frame: 2 px margins, 4 px gaps
         * (2 + 40 + 4 + 40 + 2 = 88 and 2 + 18 + 4 + 18 + 2 = 44). */
        lv_coord_t bx = (lv_coord_t)(176 + (i % 2) * 40);
        lv_coord_t by = (lv_coord_t)((i < 2) ? 83 : 105);
        s_md_ftype_btn[i] = fp_make_rect(s_fp_ui_root, bx, by, 36, 18,
                                         0x101720, 0x2A3448);
        s_md_ftype_lbl[i] = lv_label_create(s_md_ftype_btn[i]);
        lv_label_set_text(s_md_ftype_lbl[i], s_ftype_names[i]);
        lv_obj_set_style_text_color(s_md_ftype_lbl[i], lv_color_hex(0x606078), 0);
        lv_obj_set_style_text_font(s_md_ftype_lbl[i], &lv_font_montserrat_12, 0);
        lv_obj_set_style_pad_all(s_md_ftype_lbl[i], 0, 0);
        lv_obj_center(s_md_ftype_lbl[i]);
    }

    /* VOL knob (Ø38): full ring + true circular 270° value arc (lv_arc,
     * the project's proven gauge primitive) + hub + cyan tip dot */
    lv_obj_t *ring = lv_obj_create(s_fp_ui_root);
    lv_obj_set_size(ring, 38, 38);
    lv_obj_set_pos(ring, 362, 38);
    lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(ring, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(ring, 3, 0);
    lv_obj_set_style_border_color(ring, lv_color_hex(0x22222A), 0);
    lv_obj_clear_flag(ring, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(ring, LV_SCROLLBAR_MODE_OFF);

    s_md_vol_arc = lv_arc_create(s_fp_ui_root);
    lv_obj_set_size(s_md_vol_arc, 38, 38);
    lv_obj_set_pos(s_md_vol_arc, 362, 38);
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
    lv_obj_set_size(hub, 18, 18);
    lv_obj_set_pos(hub, 372, 48);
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
    lv_obj_set_width(s_md_vol_cap, 85);
    lv_label_set_long_mode(s_md_vol_cap, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(s_md_vol_cap, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(s_md_vol_cap, 339, 22);

    s_md_vol_val = lv_label_create(s_fp_ui_root);
    lv_label_set_text(s_md_vol_val, "--");
    lv_obj_set_style_text_color(s_md_vol_val, lv_color_hex(0x00CFFF), 0);
    lv_obj_set_style_text_font(s_md_vol_val, &lv_font_montserrat_14, 0);
    lv_obj_set_style_pad_all(s_md_vol_val, 0, 0);
    lv_obj_set_width(s_md_vol_val, 85);
    lv_obj_set_style_text_align(s_md_vol_val, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(s_md_vol_val, 339, 80);

    /* VU — 20 slim segments stacked vertically under the VOL knob
     * (design node 1:2's OUTPUT meter), bottom-up like a level meter, in a
     * rounded window like the waveform scope.  Created before the bars so
     * the meter draws on top. */
    lv_obj_t *vu_win = fp_make_rect(s_fp_ui_root, 339, 96, 85, 46,
                                    0x080810, 0x1E1E26);
    /* Children are clipped by the window's rounded corners, so the lit
     * fill follows the same rounded outline as the scope frame. */
    lv_obj_set_style_clip_corner(vu_win, true, 0);

    for (int i = 0; i < MD_VU_BARS; i++) {
        /* Child coords are relative to the window's content box (inside its
         * 1 px border), so 0/42 is the exact bottom-left inner corner. */
        s_md_meter_bar[i] = fp_make_rect(vu_win,
                                         0, (lv_coord_t)(42 - i * 2), 83, 2,
                                         0x080810, 0x080810);
        /* Square, borderless segments that touch the window's inner edges —
         * the window's clip_corner rounds the lit fill for us. */
        lv_obj_set_style_radius(s_md_meter_bar[i], 0, 0);
        lv_obj_set_style_border_width(s_md_meter_bar[i], 0, 0);
    }
}

void freeplay_ui_create(lv_obj_t *parent)
{
    /* Engine chip — centred horizontally (always visible) */
    /* Three chips across the top, 4 px margins + 8 px gaps:
     *   4 | 85 FREE PLAY | 6 | 238 patch name | 6 | 85 BEND | 4   = 428 */
    s_fp_engine_chip = fp_make_rect(parent, 95, 0, 238, 20, 0x141B2A,
                                    s_fp_accent_color);

    /* Patch name — child of chip, centred, ellipsised if too long */
    s_fp_engine_label = lv_label_create(s_fp_engine_chip);
    lv_label_set_text(s_fp_engine_label, "Engine: --");
    lv_obj_set_style_text_color(s_fp_engine_label, lv_color_hex(0x00FFCC), 0);
    lv_obj_set_style_text_font(s_fp_engine_label, &lv_font_montserrat_14, 0);
    lv_obj_set_width(s_fp_engine_label, 194);  /* leaves a gap before #patch */
    lv_obj_set_height(s_fp_engine_label, 17);  /* one line — DOT clips */
    /* No infinite scroll animation — a repeat animation keeps invalidating
     * the label forever and the display never goes idle. */
    lv_label_set_long_mode(s_fp_engine_label, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(s_fp_engine_label, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_set_style_pad_all(s_fp_engine_label, 0, 0);
    lv_obj_align(s_fp_engine_label, LV_ALIGN_LEFT_MID, 8, 0);  /* same Y as #patch */

    s_fp_patch_lbl = lv_label_create(s_fp_engine_chip);
    lv_label_set_text(s_fp_patch_lbl, "#0");
    lv_obj_set_style_text_color(s_fp_patch_lbl, lv_color_hex(0x7A7F8C), 0);
    lv_obj_set_style_text_font(s_fp_patch_lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_height(s_fp_patch_lbl, 15);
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
    s_fp_disc_chip = fp_make_rect(s_fp_ui_root, 4, 0, 85, 20, 0x141B2A,
                                  s_disc_mode_colors[s_disc_mode]);
    s_fp_disc_label = lv_label_create(s_fp_disc_chip);
    lv_label_set_text(s_fp_disc_label, s_disc_mode_names[s_disc_mode]);
    lv_obj_set_style_text_color(s_fp_disc_label,
                                lv_color_hex((int)s_disc_mode_colors[s_disc_mode]), 0);
    lv_obj_set_style_text_font(s_fp_disc_label, &lv_font_montserrat_14, 0);
    lv_obj_set_width(s_fp_disc_label, 85);   /* full chip width → centred */
    lv_obj_set_height(s_fp_disc_label, 17);  /* one line — never wraps */
    lv_label_set_long_mode(s_fp_disc_label, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(s_fp_disc_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_pad_all(s_fp_disc_label, 0, 0);
    lv_obj_center(s_fp_disc_label);

    /* 5-segment octave meter — lives UNDER the waveform window with the
     * same 90-px span (the lit segment's colour shows the octave). */
    for (int i = 0; i < 5; i++) {
        s_fp_oct_seg[i] = fp_make_rect(s_fp_ui_root, 4 + i * 17, 124, 16, 18,
                                       0x000000, 0x2A3448);
    }

    /* Waveform scope — top-left of the panel (128-sample trace from
     * Board C at 50 Hz while this page is shown); 90 px wide, the same
     * width as the role chip next to the patch name. */
    /* 85 px wide so it lines up with the FREE PLAY chip (4..89);
     * 100 px tall so only a 2 px gap is left above the octave meter */
    fp_make_rect(s_fp_ui_root, 4, 22, 85, 100, 0x080810, 0x1E1E26);
    s_md_wave_line = lv_line_create(s_fp_ui_root);
    lv_obj_set_pos(s_md_wave_line, 4, 22);
    lv_obj_set_style_line_width(s_md_wave_line, 2, 0);
    lv_obj_set_style_line_color(s_md_wave_line, lv_color_hex(0x00FFCC), 0);
    lv_obj_set_style_line_rounded(s_md_wave_line, true, 0);
    lv_obj_set_style_pad_all(s_md_wave_line, 0, 0);
    lv_obj_add_flag(s_md_wave_line, LV_OBJ_FLAG_HIDDEN);   /* shows on first frame */

    /* M1 role chip — slim, stuck to the right edge */
    s_fp_role_chip = fp_make_rect(s_fp_ui_root, 339, 0, 85, 20, 0x1E1428,
                                  s_fp_role_colors[s_m1_role]);
    s_fp_pitch_label = lv_label_create(s_fp_role_chip);
    lv_label_set_text(s_fp_pitch_label, s_m1_role_names[s_m1_role]);
    lv_obj_set_style_text_color(s_fp_pitch_label,
                                lv_color_hex((int)s_fp_role_colors[s_m1_role]), 0);
    lv_obj_set_style_text_font(s_fp_pitch_label, &lv_font_montserrat_14, 0);
    lv_obj_set_width(s_fp_pitch_label, 85);   /* full chip width → always centred */
    lv_obj_set_height(s_fp_pitch_label, 17);
    lv_obj_set_style_text_align(s_fp_pitch_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_pad_all(s_fp_pitch_label, 0, 0);
    lv_obj_center(s_fp_pitch_label);

    /* (The old M1 value bar at 334,22 was retired — the role chip now
     * carries the live value and the OUTPUT section takes that corner.) */

    /* MD-1 design panel: ENVELOPE + OUTPUT sections (Figma node 1:2) */
    fp_md_panel_create();
}

void freeplay_ui_enter(void)
{
    if (!s_fp_ui_root) return;
    /* Force patch re-send — another mode (sampler/SFX/drum looper) may have
     * changed Board C's active FX while we were away. */
    s_last_sound_fx = -1;
    /* Re-arm user-slot playback: bank 15 may be gone (Board C reboot or
     * another mode cleared it) — reload + republish the kit. */
    if (s_user_slot != 0xFFFF) {
        s_us_bank_valid = false;
        s_us_bank_slot  = 0xFFFF;
        s_us_phase = 0;
        freeplay_set_patch(s_user_slot);
    }
    freeplay_ui_hide_shared(false);  /* make sure the shared chip is visible */
    if (lvgl_port_lock(0)) {
        lv_obj_remove_flag(s_fp_ui_root, LV_OBJ_FLAG_HIDDEN);
        fp_ui_apply_accent_locked();  /* paint chip border with current patch accent */
        fp_ui_oct_segments_locked();  /* paint meter with WS2812 octave colours */
        if (s_md_wave_line) {         /* stale trace — wait for a fresh frame */
            lv_obj_add_flag(s_md_wave_line, LV_OBJ_FLAG_HIDDEN);
        }
        /* Live panel updates run inside the LVGL task from here on.
         * Period 10 ms: the port task adds vTaskDelay(1) (=1 tick, 10 ms)
         * after every pass, so a 20 ms timer would only be serviced at
         * ~33 Hz (20 ms wait + 10 ms delay). A 10 ms period keeps the
         * pass cadence at ~2 ticks → ~50 Hz updates/renders. */
        if (!s_md_live_timer) {
            s_md_live_timer = lv_timer_create(fp_md_live_timer_cb, 10, NULL);
        }
        lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
        lvgl_port_unlock();
    }
    /* The AUX3 menu always starts closed on entry. */
    s_fp_menu_until_us = 0;
    s_chip_sync_val = INT16_MIN;             /* force the chip sync */
    freeplay_ui_refresh_disc_mode();
    fp_role_highlight_update();  /* panel highlights (all dim on entry) */
    fp_md_env_update();          /* paint the ADSR curve + faders */
    fp_md_vol_update();          /* paint the VOL knob from the nav volume */
    fp_md_knobs_update();        /* paint the six knob arcs */
    /* Start Board C's VU + waveform streams (auto-stop on page exit) */
    s_md_vu_level = 0;
    s_md_vu_shown = -1;          /* force first paint */
    s_vu_stream_on = true;
    s_vu_assert_us = esp_timer_get_time();
    sound_comm_set_vu_stream(true);
    sound_comm_set_wave_stream(true);
    freeplay_restore_motor_state();
}

void freeplay_ui_exit(void)
{
    if (!s_fp_ui_root) return;
    fp_disc_reset();
    /* Stop the sampler when leaving freeplay (Beat & Sampler re-arms its
     * own kit on mode entry).  The selection is kept for re-entry. */
    if (s_user_slot != 0xFFFF) {
        sound_comm_set_sampler_mode(false, 0, false);
        s_us_phase = 0;
    }
    /* Auto-stop the VU + waveform feeds — they resume when the page is shown */
    s_vu_stream_on = false;
    s_md_vu_level = 0;
    sound_comm_set_vu_stream(false);
    sound_comm_set_wave_stream(false);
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

/* Put the bend back to centre when the BEND role is left, and tell a MIDI
 * host if the bend was off centre, so it doesn't stay bent. */
static void fp_bend_release(void)
{
    sound_comm_pitch_bend(8192);
    if (s_pval[M1_BEND] != 0) sound_comm_midi_bend(8192);
    s_pval[M1_BEND] = 0;
}

void freeplay_menu_next(void)
{
    /* Leaving BEND: put the global bend back to centre. */
    if (s_m1_role == M1_BEND) fp_bend_release();
    s_m1_role = (m1_role_t)(((int)s_m1_role + 1) % M1_ROLE_COUNT);
    s_m1_value = 0;
    s_m1_just_selected = true;
    s_m1_sel_val = INT16_MIN;
    s_ftype_seeded = false;       /* TYPE picks up deltas from the new disc position */
    s_fp_menu_until_us = esp_timer_get_time() + FP_MENU_HOLD_US;
    fp_apply_param_role();
    freeplay_ui_refresh_role();
    fp_role_highlight_update();   /* light the selected control on the panel */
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

/* AUX3 selection feedback, directly on the panel: the selected control's
 * outline lights in its role colour while the menu holds M1, and dims
 * when the menu window closes (the 12-cell overlay strip was removed —
 * the panel already shows every value). */
static void fp_role_highlight_update(void)
{
    if (!s_fp_ui_root) return;
    bool on = fp_menu_active();
    int role = on ? (int)s_m1_role : -1;
    if (!lvgl_port_lock(0)) return;

    for (int i = 0; i < 6; i++) {                    /* BND..KBD knobs */
        if (!s_md_knob_ring[i]) continue;
        lv_obj_set_style_border_color(s_md_knob_ring[i],
            lv_color_hex(role == M1_BEND + i ? (int)s_fp_role_colors[M1_BEND + i]
                                             : 0x22222A), 0);
    }
    for (int i = 0; i < 4; i++) {                    /* A/D/S/R faders */
        bool act = (role == M1_ATK + i);
        if (s_md_fader_track[i])
            lv_obj_set_style_border_color(s_md_fader_track[i],
                lv_color_hex(act ? (int)s_fp_role_colors[M1_ATK + i] : 0x232330), 0);
        if (s_md_fader_lbl[i])
            lv_obj_set_style_text_color(s_md_fader_lbl[i],
                lv_color_hex(act ? (int)s_fp_role_colors[M1_ATK + i] : 0x606078), 0);
    }
    if (s_md_ftype_frame)                            /* LP12..HP selector */
        lv_obj_set_style_border_color(s_md_ftype_frame,
            lv_color_hex(role == M1_FTYPE ? (int)s_fp_role_colors[M1_FTYPE]
                                          : 0x22222A), 0);
    if (s_md_vib_chip) {                             /* VIB readout */
        bool act = (role == M1_VIB);
        lv_obj_set_style_border_color(s_md_vib_chip,
            lv_color_hex(act ? (int)s_fp_role_colors[M1_VIB] : 0x2A3448), 0);
        if (s_md_vib_lbl) {
            lv_label_set_text_fmt(s_md_vib_lbl, "VIB %d", (int)s_pval[M1_VIB]);
            lv_obj_set_style_text_color(s_md_vib_lbl,
                lv_color_hex(act ? (int)s_fp_role_colors[M1_VIB] : 0x606078), 0);
        }
    }
    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}

/* Role chip + AUX3 highlight sync — runs from the LVGL task timer (50 Hz)
 * so the displayed value follows s_pval within one frame of the poll
 * task's update, no matter what the poll task is doing.  Previously this
 * repaint lived inside the poll task's 20 Hz send gate, so the readout
 * lagged by whole gate periods (and by LVGL-lock stalls in the poll
 * task).  Only repaints when the role or its value actually changes. */
static void fp_role_chip_sync(void)
{
    if (s_chip_sync_role == (int8_t)s_m1_role &&
        s_chip_sync_val == s_pval[s_m1_role]) return;
    s_chip_sync_role = (int8_t)s_m1_role;
    s_chip_sync_val  = s_pval[s_m1_role];
    if (lvgl_port_lock(0)) {
        fp_role_chip_refresh_text();   /* "FILT 64" / "BEND +12" */
        /* The panel highlight colours only change when the ROLE changes
         * (handled on menu_next / entry / close).  Re-styling all eleven
         * panel objects here on every value tick invalidated most of the
         * screen each pass — the renderer then re-painted nearly
         * everything at ~6 fps.  Only the VIB readout digit follows the
         * value. */
        if (s_m1_role == M1_VIB && s_md_vib_lbl) {
            lv_label_set_text_fmt(s_md_vib_lbl, "VIB %d", (int)s_pval[M1_VIB]);
        }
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
    ESP_LOGD(TAG, "Strum %s: %d notes vel %u",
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
            fp_mode_chip_update();    /* chip always shows M1's mode function */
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
    fp_role_highlight_update();           /* clear panel highlights */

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
            fp_bend_release();                /* drop any leftover bend */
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

static void fp_sample_labels(void)
{
    if (!lvgl_port_lock(0)) return;
    if (s_fp_patch_lbl)
        lv_label_set_text_fmt(s_fp_patch_lbl, "#%u", (unsigned)s_user_slot);
    if (s_fp_engine_label) {
        const char *nm = beat_sampler_slot_name_ro(s_user_slot);
        if (nm[0] == '\0' && !beat_sampler_names_synced()) {
            /* Slot names still in flight (boot paint) — do NOT flash the
             * misleading "- reserved -"; leave the name blank until the
             * load_info.json sync repaints it. */
            fp_set_engine_name_locked("");
        } else {
            fp_set_engine_name_locked(sfx_get_patch_name(s_user_slot));
        }
    }
    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}

/* Public variant for synthesizer_app.c (takes the LVGL lock itself). */
void freeplay_set_engine_name(const char *name)
{
    if (!lvgl_port_lock(0)) return;
    fp_set_engine_name_locked(name);
    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}

/* Paint the main page's factory-patch readout (#id + engine name + accent). */
static void fp_patch_labels(void)
{
    if (!lvgl_port_lock(0)) return;
    if (s_fp_engine_label) {
        const char *name = (s_current_patch < NUM_PATCHES)
                               ? s_patch_names[s_current_patch] : "?";
        fp_set_engine_name_locked(name);
    }
    if (s_fp_patch_lbl)
        lv_label_set_text_fmt(s_fp_patch_lbl, "#%d", (int)s_current_patch);
    fp_ui_apply_accent_locked();
    lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
    lvgl_port_unlock();
}

void freeplay_set_patch(uint16_t fx_id)
{
    /* SFX user slots (258..359): play the SAMPLE through Board C's
     * sampler engine — every key triggers the selected slot. */
    if (fx_id >= NUM_PATCHES) {
        if (fx_id >= SFX_NUM_SLOTS ||
            synthesizer_app_get_mode() != SYNTH_MODE_FREE_PLAY) {
            return;   /* out of range / chord keeps its old behavior */
        }
        if (s_user_slot == fx_id && s_us_phase == 2) return;
        s_user_slot = fx_id;
        s_us_phase = 1;
        if (s_us_bank_valid && s_us_bank_slot == fx_id) {
            /* Board C still holds this slot's RAM patch — no reload */
            s_us_phase = 2;
            fp_sample_labels();
            return;
        }
        sound_comm_slot_patch_arm(fx_id);
        ESP_LOGI(TAG, "FreePlay: arming slot %u as PCM patch ...",
                 (unsigned)fx_id);
        fp_sample_labels();
        return;
    }
    /* Factory patch: leave sampler mode if a user slot was playing. */
    if (s_user_slot != 0xFFFF) {
        ESP_LOGI(TAG, "FreePlay: sampler off (patch %u)", (unsigned)fx_id);
        s_user_slot = 0xFFFF;
        s_us_phase = 0;
        s_us_bank_valid = false;
        s_us_bank_slot  = 0xFFFF;
        sound_comm_set_sampler_mode(false, 0, false);
    }
    /* Already applied? (avoids a duplicate send when an exit path fires
     * right after browsing.) */
    if (s_current_patch == fx_id && s_last_sound_fx == (int16_t)fx_id) return;
    s_current_patch = fx_id;
    /* Switch Board C NOW — the SFX browser applies patches while M0 is
     * scrolling, and the deferred send in freeplay_update cannot run
     * then (the mode's angle callback is suspended while SFX is open). */
    s_last_sound_fx = (int16_t)fx_id;
    sound_comm_set_sound_fx(fx_id);
    fp_patch_labels();
}

void freeplay_card_changed(void)
{
    /* The slot's RAM patch came from the old file: arm it again. */
    s_us_bank_valid = false;
    s_us_bank_slot  = 0xFFFF;
    s_us_phase = 0;
    if (s_user_slot != 0xFFFF) freeplay_set_patch(s_user_slot);
}

/* Poll the patch-arm ack for the pending user slot.  Runs from
 * freeplay_update in normal operation, and from the SFX browser poll
 * while browsing — freeplay_update is suspended then, but a live
 * preview must still complete: RAM load ack → synth armed with the PCM
 * patch → keys play the sample with the browser still open. */
void freeplay_sample_poll(void)
{
    if (s_us_phase != 1) return;
    uint16_t ack_slot;
    bool     ack_ok;
    if (sound_comm_poll_slot_patch_arm(&ack_slot, &ack_ok)) {
        if (ack_slot != s_user_slot) return;   /* stale arm — ignore */
        if (ack_ok) {
            s_us_bank_valid = true;
            s_us_bank_slot  = s_user_slot;
            s_us_phase      = 2;
            fp_sample_labels();
            ESP_LOGI(TAG, "FreePlay: slot %u armed as PCM patch (polyphonic)",
                     (unsigned)s_user_slot);
        } else {
            s_us_phase = 0;   /* next select / ui_enter retries */
            ESP_LOGW(TAG, "FreePlay: slot %u patch arm FAILED (too long?)",
                     (unsigned)s_user_slot);
        }
    }
}

/* Repaint the main page's user-slot readout (#id + name).  Called when
 * the slot-name cache finishes syncing from Board C's load_info.json —
 * the boot restore paints the chip before the names have arrived. */
void freeplay_refresh_sample_labels(void)
{
    if (s_user_slot == 0xFFFF) return;
    fp_sample_labels();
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

/* ── MIDI control ─────────────────────────────────
 * The PARAM_* each role sends; BEND goes out as pitch bend instead. */
static const uint8_t s_role_params[M1_ROLE_COUNT] = {
    [M1_MOD]   = PARAM_FILTER_MOD,   [M1_FILTER] = PARAM_FILTER_CUTOFF,
    [M1_RES]   = PARAM_FILTER_RES,   [M1_FENV]   = PARAM_FILTER_ENV,
    [M1_KBD]   = PARAM_FILTER_KBD,   [M1_FTYPE]  = PARAM_FILTER_TYPE,
    [M1_VIB]   = PARAM_VIBRATO,      [M1_ATK]    = PARAM_ADSR_ATTACK,
    [M1_DEC]   = PARAM_ADSR_DECAY,   [M1_SUS]    = PARAM_ADSR_SUSTAIN,
    [M1_REL]   = PARAM_ADSR_RELEASE,
};

static void fp_midi_set(m1_role_t role, int16_t value)
{
    s_pval[role] = value;
    s_midi_dirty |= (uint16_t)(1u << role);
    if (role == s_m1_role) {
        /* The disc must move before it takes the value back, exactly as
         * after selecting it with AUX3. */
        s_m1_just_selected = true;
        s_m1_sel_val = INT16_MIN;
        s_ftype_seeded = false;
    }
    if (role == M1_VIB) fp_role_highlight_update();  /* repaints "VIB n" */
}

void freeplay_midi_param(uint8_t param_id, uint8_t value)
{
    for (int r = M1_MOD; r < M1_ROLE_COUNT; r++) {
        if (s_role_params[r] != param_id) continue;
        /* TYPE is four zones; store the zone's centre, as the disc does. */
        int16_t v = (r == M1_FTYPE) ? (int16_t)((value / 32) * 32 + 16)
                                    : (int16_t)value;
        fp_midi_set((m1_role_t)r, v);
        return;
    }
}

void freeplay_midi_snapshot(midi_state_t *out)
{
    out->patch = (int16_t)(s_user_slot != 0xFFFF ? s_user_slot : s_current_patch);
    for (int i = 0; i < MIDI_CC_PARAM_COUNT; i++) {
        out->value[i] = 0;
        for (int r = M1_MOD; r < M1_ROLE_COUNT; r++) {
            if (s_role_params[r] == MIDI_CC_PARAMS[i].param) out->value[i] = s_pval[r];
        }
    }
}

void freeplay_midi_bend(uint16_t raw)
{
    s_midi_bend_raw = raw;
    int32_t offset = (int32_t)raw - 8192;
    fp_midi_set(M1_BEND, (int16_t)(offset * 127 / (offset >= 0 ? 8191 : 8192)));
}

void freeplay_midi_flush(void)
{
    static int64_t s_last_us;
    if (s_midi_dirty == 0) return;
    int64_t now_us = esp_timer_get_time();
    if (now_us - s_last_us < 20000) return;
    s_last_us = now_us;

    for (int r = 0; r < M1_ROLE_COUNT; r++) {
        if (!(s_midi_dirty & (1u << r))) continue;
        if (r == M1_BEND) {
            sound_comm_pitch_bend(s_midi_bend_raw);
        } else if (r == M1_FTYPE) {
            s_last_ftype_sent = (uint8_t)fp_ftype_zone(s_pval[r]);
            sound_comm_set_param(PARAM_FILTER_TYPE, s_last_ftype_sent);
        } else {
            sound_comm_set_param(s_role_params[r], (uint8_t)s_pval[r]);
        }
    }
    s_midi_dirty = 0;
}

/* ── SysEx editor ─────────────────────────────────
 * Ids MD7_SOUND_BEND..RELEASE are the AUX3 roles, in the same order. */
_Static_assert((int)MD7_SOUND_RELEASE == (int)M1_REL &&
               (int)MD7_SOUND_FILTER_TYPE == (int)M1_FTYPE,
               "md7_sound_param_t follows m1_role_t");

int16_t freeplay_host_get(uint8_t id)
{
    if (id == MD7_SOUND_FILTER_TYPE) return (int16_t)fp_ftype_zone(s_pval[M1_FTYPE]);
    if (id < M1_ROLE_COUNT) return s_pval[id];
    if (id == MD7_SOUND_PATCH) {
        return (int16_t)(s_user_slot != 0xFFFF ? s_user_slot : s_current_patch);
    }
    if (id == MD7_SOUND_ARP_BPM) return (int16_t)lroundf(s_arp_bpm);
    return 0;
}

void freeplay_host_set(uint8_t id, int16_t value)
{
    bool free_play = synthesizer_app_get_mode() == SYNTH_MODE_FREE_PLAY;
    if (id == MD7_SOUND_BEND) {
        int32_t raw = 8192 + (value >= 0 ? (int32_t)value * 8191 / 127
                                         : (int32_t)value * 8192 / 127);
        s_midi_bend_raw = (uint16_t)raw;
        fp_midi_set(M1_BEND, value);
    } else if (id == MD7_SOUND_FILTER_TYPE) {
        fp_midi_set(M1_FTYPE, (int16_t)(value * 32 + 16));
    } else if (id < M1_ROLE_COUNT) {
        fp_midi_set((m1_role_t)id, value);
    } else if (id == MD7_SOUND_PATCH) {
        if (free_play) {
            freeplay_set_patch((uint16_t)value);
            return;
        }
        /* Another mode owns the sound: entering Free Play sends this. */
        s_user_slot = value >= NUM_PATCHES ? (uint16_t)value : 0xFFFF;
        s_us_phase = 0;
        s_us_bank_valid = false;
        s_us_bank_slot  = 0xFFFF;
        if (value < NUM_PATCHES) s_current_patch = (uint16_t)value;
        s_last_sound_fx = -1;
        if (value < NUM_PATCHES) fp_patch_labels();
        else fp_sample_labels();
    } else if (id == MD7_SOUND_ARP_BPM) {
        s_arp_bpm = value;
        if (free_play && s_disc_mode == FP_DISC_ARP) {
            s_arp_ui_bpm = value;
            fp_mode_chip_update();
        }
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
            fp_role_highlight_update();        /* dim the panel highlights */
            if (s_disc_mode != FP_DISC_FREE) {
                fp_apply_m1_for_disc_mode();   /* M1 back to strummer / tempo */
                fp_mode_chip_update();         /* chip stays the mode readout */
            }
        }
    }

    /* ── MD-1 panel live updates now run in the LVGL task ──
     * (fp_md_live_timer_cb, 50 Hz — see freeplay_ui_enter). Running them
     * here made this task block on the LVGL mutex for a full render each
     * frame: the panel was capped at ~33 fps and the scope stuttered
     * when note-heavy renders got longer. */

    /* ── Send current patch to Board C if changed ── */
    if ((int16_t)s_current_patch != s_last_sound_fx) {
        s_last_sound_fx = (int16_t)s_current_patch;
        sound_comm_set_sound_fx(s_current_patch);
        ESP_LOGI(TAG, "FreePlay: patch %d → %s", s_current_patch,
                 (s_current_patch < NUM_PATCHES) ? s_patch_names[s_current_patch] : "?");
        if (lvgl_port_lock(0)) {
            if (s_fp_engine_label) {
                const char *name = (s_current_patch < NUM_PATCHES) ? s_patch_names[s_current_patch] : "?";
                fp_set_engine_name_locked(name);
            }
            if (s_fp_patch_lbl) {
                lv_label_set_text_fmt(s_fp_patch_lbl, "#%d", (int)s_current_patch);
            }
            fp_ui_apply_accent_locked();
            lvgl_port_unlock();
        }
    }

    /* ── User-slot sampler setup: bank-load ack → kit + sampler on ── */
    freeplay_sample_poll();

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
        } else if (s_m1_role == M1_FTYPE) {
            /* Stepped 4-way selector: ~40° of rotation = one click,
             * wrapping LP12 → LP24 → BP → HP.  Absolute-angle mapping
             * (like the continuous roles) made the type jump to whatever
             * zone the disc happened to rest in — unusable as a switch. */
            if (!s_ftype_seeded) {
                s_ftype_seeded   = true;
                s_ftype_prev_deg = m1_deg;
                s_ftype_acc      = 0.0f;
                s_m1_value       = s_pval[M1_FTYPE];  /* hold the stored type */
            } else {
                float d = m1_deg - s_ftype_prev_deg;
                if (d > 180.0f)  d -= 360.0f;
                if (d < -180.0f) d += 360.0f;
                s_ftype_prev_deg = m1_deg;
                s_ftype_acc += d;
                int steps = 0;
                while (s_ftype_acc >= 40.0f)  { s_ftype_acc -= 40.0f; ++steps; }
                while (s_ftype_acc <= -40.0f) { s_ftype_acc += 40.0f; --steps; }
                if (steps != 0) {
                    int zone = fp_ftype_zone(s_pval[M1_FTYPE]);
                    zone = ((zone + steps) % 4 + 4) % 4;
                    s_m1_value = (int16_t)(zone * 32 + 16);
                } else {
                    s_m1_value = s_pval[M1_FTYPE];    /* no click yet */
                }
            }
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

            /* 50Hz send gate: this ONLY paces the UART frames to Board C.
             * The on-screen value follows s_pval from the LVGL timer
             * (fp_role_chip_sync at 10 ms) — the repaint used to sit
             * inside this gate AND take the LVGL lock in the poll task,
             * so the readout lagged visibly while a disc was turning. */
            if (s_m1_value != s_last_m1_val ||
                (int8_t)s_m1_role != s_last_m1_role) {
                int64_t now_us = esp_timer_get_time();
                if (now_us - s_last_m1_update_us >= 20000) {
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
                            sound_comm_midi_bend((uint16_t)raw);   /* the host hears the disc */
                            break;
                        }
                        case M1_MOD:    param_id = PARAM_FILTER_MOD;     goto send_param;
                        case M1_FILTER: param_id = PARAM_FILTER_CUTOFF;  goto send_param;
                        case M1_RES:    param_id = PARAM_FILTER_RES;     goto send_param;
                        case M1_FENV:   param_id = PARAM_FILTER_ENV;     goto send_param;
                        case M1_KBD:    param_id = PARAM_FILTER_KBD;     goto send_param;
                        case M1_FTYPE: {
                            /* Four equal zones across the knob's travel */
                            uint8_t zone = (uint8_t)fp_ftype_zone(s_m1_value);
                            if (zone != s_last_ftype_sent) {
                                s_last_ftype_sent = zone;
                                sound_comm_set_param(PARAM_FILTER_TYPE, zone);
                            }
                            break;
                        }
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
                }
            }
        }
    }

    /* ── Octave meter (the lit segment's colour shows the octave) ── */
    if (octave != s_fp_last_octave) {
        s_fp_last_octave = octave;
        if (lvgl_port_lock(0)) {
            fp_ui_oct_segments_locked();
            lvgl_port_unlock();
        }
    }
}
