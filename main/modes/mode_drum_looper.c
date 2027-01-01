/*
 * mode_drum_looper.c — Drum Sequencer (16-step × 7-voice, 3-mode)
 *
 * M0/M1 cascade: M0=sub-zone(4 det), M1=zone(4 det)
 * Combined step = M1×4 + M0 → 0..15
 * M0 wrap-around (3→0) advances M1 by 1 notch.
 */
#include "mode_drum_looper.h"
#include "mode_beat_sampler.h"
#include "mode_sfx.h"
#include "comm/motor_comm.h"
#include "comm/sound_comm.h"
#include "core/synthesizer_app.h"
#include "md7_protocol.h"
#include "ui/ui_drum_looper.h"
#include "hw/board_led.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_timer.h"
#include "nvs.h"
#include "modes/looper_swing.h"
#include "modes/midi_clock.h"
#include "nvs_flash.h"
#include <string.h>
#include <stdio.h>

static const char *TAG = "LOOPER";

/* Length of one sequencer step in Board C's AMY clock ticks (PPQ 48):
 * 12 = a 16th note.  Sixteen steps are one 4/4 bar, so at 120 BPM a step is
 * 125 ms (8 steps/s). */
#define LOOPER_STEP_TICKS 12

/* ── Voice bank (all reassignable) ────────────
 * Curated from AMY's GM drum map (MIDI 35..81): only notes that map to a
 * real PCM sample are listed, and notes that render the same sample at the
 * same pitch are kept once.  AMY's 32 audible notes come from 11 PCM
 * sources; this is the distinct-sounding subset, defaults first. */
#define NUM_VOICE_BANK  21
static const uint8_t s_voice_bank_notes[NUM_VOICE_BANK] = {
    /*  0-6: the seven default tracks */
    35, 38, 42, 46, 48, 45, 39,   /* Kick,Snare,CHH,OHH,HiTom,LoTom,Clap */
    /*  7-20: extras (all audible in AMY's drumkit[]) */
    49, 51, 56, 69,               /* Crash,Ride,Cowbell,Cabasa            */
    37, 40, 43, 44, 47,           /* SideStk,ElecSnr,HiFloor,PedalHH,LoMidTm */
    52, 53, 67, 68, 70            /* Chinese,RideBl,HiAgogo,LoAgogo,Maracas */
};
static const char *s_voice_bank_names[NUM_VOICE_BANK] = {
    "Kick","Snare","CHH","OHH","HiTom","LoTom","Clap",
    "Crash","Ride","Cowbell","Cabasa",
    "SideStk","ElecSnr","HiFloor","PedalHH","LoMidTm",
    "Chinese","RideBl","HiAgogo","LoAgogo","Maracas"
};

/* Per-preset colours — used for text, cells, and WS2811 LED */
static const uint32_t s_voice_bank_colors[NUM_VOICE_BANK] = {
    0x00FFCC, 0xFF4466, 0xFFD93D, 0xFFAA00, 0xC77DFF, 0x7B4FFF, 0xFF6B35,
    0xFFFFFF, 0x48DBFB, 0xFF9F43, 0xE0AAFF,
    0x8FA3B0, 0xFF6688, 0x9B7BFF, 0xB8C400, 0x6655FF,
    0xDDF0FF, 0x66FFCC, 0xFFB380, 0x99FF66, 0xFF8FD1
};

/* Brighter highlight for current-step active cells */
static const uint32_t s_voice_bank_highlight[NUM_VOICE_BANK] = {
    0x44FFDD, 0xFF7799, 0xFFEE88, 0xFFCC55, 0xDDAFFF, 0xAA7FFF, 0xFFAA77,
    0xFFFFFF, 0x88FDFF, 0xFFCC88, 0xF0CCFF,
    0xC7D8E4, 0xFF99AA, 0xBBAAFF, 0xE0F040, 0x9988FF,
    0xEEF8FF, 0x99FFDD, 0xFFCCAA, 0xBBFF99, 0xFFB0E0
};

/* Current voice assignments (indices into voice bank) */
uint8_t looper_drum_notes[LOOPER_VOICES] = {35, 38, 42, 46, 48, 45, 39};
const char *looper_drum_names[LOOPER_VOICES] = {"Kick","Snare","CHH","OHH","HiTom","LoTom","Clap"};
static uint8_t s_voice_bank_idx[LOOPER_VOICES] = {0, 1, 2, 3, 4, 5, 6};

/* ── Per-voice sound source ───────────────────
 * A voice plays either a built-in GM drum sample (default, and what FN+key
 * cycles through) or one of the user WAV patches loaded in Beat & Sampler
 * (slots 258..359).  WAV voices go through one Board C sequencer-track
 * channel, whose per-key kit carries the slot + bank; drums keep using the
 * global GM kit so a WAV voice never disturbs the others. */
#define LOOPER_TRK 3            /* C track channel owned while this page is up */
typedef struct {
    uint8_t  kind;              /* SEQ_KIT_DRUM / SEQ_KIT_WAV                 */
    uint16_t val;               /* GM drum note, or user WAV slot (258..359)  */
    uint8_t  bank;              /* loaded WAV bank (WAV only), 0xFF = pending */
} looper_src_t;
static looper_src_t s_src[LOOPER_VOICES];
static uint8_t  s_assign_voice = 0;     /* voice the sound menu is editing    */
#define LOOPER_SND_MAX 128
#define LOOPER_SND_WAV_FLAG 0x8000u
#define LOOPER_SND_DRUM(b)  ((uint16_t)(b))
#define LOOPER_SND_WAV(sl)  ((uint16_t)(LOOPER_SND_WAV_FLAG | (sl)))
#define LOOPER_SND_IS_WAV(e) (((e) & LOOPER_SND_WAV_FLAG) != 0)
#define LOOPER_SND_SLOT(e)  ((uint16_t)((e) & ~LOOPER_SND_WAV_FLAG))

static uint16_t s_snd_list[LOOPER_SND_MAX];
static uint8_t  s_snd_count = 0;
static bool     s_assign_open = false;
/* Per-voice mixer (AUX2 inside the sound menu): volume is applied to the
 * trigger velocity, pan/pitch go to the voice's own drum synth on Board C. */
static uint8_t  s_vol[LOOPER_VOICES]   = { 100, 100, 100, 100, 100, 100, 100 };
static uint8_t  s_pan[LOOPER_VOICES]   = { 64, 64, 64, 64, 64, 64, 64 };
static int8_t   s_pitch[LOOPER_VOICES] = { 0 };
static bool     s_mix_open = false;      /* AUX2 page inside the sound menu */
static uint8_t  s_assign_sel  = 0;
static int64_t  s_assign_sync_until_us = 0;
static bool     s_assign_released = false;   /* knobs handed back to detent */

static int64_t  s_bank_poll_us = 0;

/* ── BPM edit (AUX2 hold) ───────────────────── */
#define LOOPER_BPM_MIN  60
#define LOOPER_BPM_MAX  400
/* Board B reports a motor notch as a single byte, so the editor may not use
 * more than 255 cells: 2 BPM per cell spans 60..400 in 171 of them. */
#define LOOPER_BPM_STEP 2
#define LOOPER_BPM_CELLS ((LOOPER_BPM_MAX - LOOPER_BPM_MIN) / LOOPER_BPM_STEP + 1)
static bool    s_bpm_edit = false;
static bool    s_bpm_dirty = false;
static int64_t s_bpm_dirty_us = 0;       /* debounce the tempo frame */
static int64_t s_bpm_sync_until_us = 0;  /* ignore M0 while it is re-homed */
static int     s_aux2_state = 0;         /* AUX2: 0 idle, 1 down, 2 swallow */

/* ── Pattern state ─────────────────────────── */
static uint8_t  s_pattern[LOOPER_STEPS];   /* bitmask per step, bits 0-6 */
static uint8_t  s_cur_step   = 0;
static uint8_t  s_cur_voice  = 0;           /* 0-6, selected by keyboard */
static looper_mode_t s_mode  = LOOPER_MODE_PAUSE;
static bool     s_playing    = false;

/* ── Motor state ────────────────────────────── */
static int s_last_m0 = -1;
static int s_last_m1 = -1;
/* Re-configuring a knob's detents changes its notch; ignore that
 * jump so closing a menu does not fire a step. */
static int64_t s_step_ignore_until_us = 0;

/* ── Persistence ────────────────────────────────
 * The pattern, tempo, per-voice sound assignments and the mixer survive a
 * reboot: it is a drum machine, and losing a hand-built pattern on power
 * cycle made the mode useless as one.  NVS (namespace "synth", like the rest
 * of the kit) holds one versioned blob; a version mismatch falls back to the
 * factory pattern rather than trying to interpret old bytes. */
#define LOOPER_NVS_KEY  "loop1"
#define LOOPER_NVS_VER  1
#define LOOPER_SAVE_DEBOUNCE_US 1500000

typedef struct {
    uint8_t  version;
    uint8_t  pattern[LOOPER_STEPS];
    uint16_t bpm;
    uint8_t  cur_voice;
    uint8_t  voice_bank_idx[LOOPER_VOICES];
    uint8_t  vol[LOOPER_VOICES];
    uint8_t  pan[LOOPER_VOICES];
    int8_t   pitch[LOOPER_VOICES];
    uint8_t  src_kind[LOOPER_VOICES];
    uint16_t src_val[LOOPER_VOICES];
    uint8_t  src_bank[LOOPER_VOICES];
} looper_nvs_t;

static bool     s_state_dirty = false;
static int64_t  s_state_dirty_us = 0;
static void     looper_state_mark_dirty(void);

/* ── Transport ─────────────────────────────── */
static uint16_t s_bpm = 120;

/* Swing (looper_swing.h): the push to every second 16th waits on this timer.
 * It is saved under its own key, not in the blob: older firmware refuses a
 * blob it doesn't know and would start over from the factory beat. */
#define LOOPER_NVS_SWING    "loop1sw"
#define SWING_SHOW_US       2000000
static volatile uint8_t   s_swing = LOOPER_SWING_MIN;
static volatile int64_t   s_swing_shown_until_us = 0;
static bool               s_swing_was_shown = false;
static esp_timer_handle_t s_swing_timer;
static volatile uint8_t   s_swing_waiting = 0;   /* pulses the disc has not answered */
static volatile uint8_t   s_swing_pulse_step = 0;
static void swing_init_once(void);
static bool     s_m0_hold_active = false;
static bool     s_m0_hold_want   = false;
static int64_t  s_m0_hold_us     = 0;
/* A grip can last as long as the user likes, but a *lost* release edge must
 * never leave the loop muted forever.  Board B gives up on its own after 15 s,
 * so this only catches a link that never reports the end. */
#define M0_HOLD_MAX_US 20000000LL
static bool     s_c_alive_last   = false;
static int64_t  s_last_pulse_us  = 0;
static int64_t  s_last_restart_us = 0;

/* ── Forward ────────────────────────────────── */
static void jog_fire_step(uint8_t step);
static void clear_sequencer(void);
static void looper_push_kit(void);
static void looper_aux2_poll(void);
static void looper_bpm_edit_exit(void);
static void looper_handle_aux3_picker(void);
static void looper_assign_close(void);

/* Per-voice mixer page (AUX2 inside the sound menu) */
#define LOOPER_MIX_PITCH_CELLS 25   /* -12..+12 */
#define LOOPER_MIX_PAN_CELLS   17   /* 0,8,16,..,120,127 */

static uint8_t mix_pan_from_notch(uint8_t notch)
{
    uint16_t v = (uint16_t)(notch % LOOPER_MIX_PAN_CELLS) * 8u;
    return (v > 127u) ? 127u : (uint8_t)v;
}

static uint8_t mix_pan_to_notch(uint8_t pan)
{
    uint8_t n = (uint8_t)((pan + 4u) / 8u);
    return (n >= LOOPER_MIX_PAN_CELLS) ? (LOOPER_MIX_PAN_CELLS - 1) : n;
}


/* ═══════════════════════════════════════════════
 *  Voice sound sources
 * ═══════════════════════════════════════════════ */

/* Seed the source table once: the table is deliberately kept across page
 * visits (like the Beat & Sampler kit) — re-picking a drum patch on every
 * visit would make the assignment useless. */
static void src_defaults_once(void)
{
    static bool done;
    if (done) return;
    done = true;
    for (int v = 0; v < LOOPER_VOICES; v++) {
        s_voice_bank_idx[v]  = (uint8_t)v;
        s_src[v].kind = SEQ_KIT_DRUM;
        s_src[v].val  = s_voice_bank_notes[v];
        s_src[v].bank = 0xFF;
        looper_drum_notes[v] = s_src[v].val;
        looper_drum_names[v] = s_voice_bank_names[v];
    }
}

/* Publish the per-key kit for the looper's track channel: one entry per WAV
 * voice.  Drum voices stay out of it — they play through the global GM kit. */
static void looper_push_kit(void)
{
    sound_comm_seq_kit_t kit[13];
    memset(kit, 0, sizeof(kit));
    for (int v = 0; v < LOOPER_VOICES; v++) {
        if (s_src[v].kind == SEQ_KIT_WAV && s_src[v].bank != 0xFF) {
            kit[v].kind = SEQ_KIT_WAV;
            kit[v].val  = s_src[v].val;
            kit[v].bank = s_src[v].bank;
        }
    }
    sound_comm_seq_track_kit(LOOPER_TRK, kit);
}

/* Make the looper's track channel a sampler channel (once per page entry —
 * the sequencer page reclaims it and re-pushes its own config). */
static void looper_track_setup(void)
{
    sound_comm_seq_track_setup(LOOPER_TRK, SEQ_TRACK_SAMPLER, 0);
}

/* Fire one voice.  WAV voices play through the track channel, keyed by the
 * voice index; drums use the GM kit.  A WAV whose bank is still loading
 * falls back to the voice's last built-in sample instead of playing the
 * slot number as a drum note. */
static void looper_play_voice(uint8_t v, uint8_t vel)
{
    if (v >= LOOPER_VOICES) return;
    /* The fader rides on the velocity: no extra Board C command per step. */
    vel = (uint8_t)((uint16_t)vel * s_vol[v] / 127u);
    if (vel == 0) return;
    if (s_src[v].kind == SEQ_KIT_WAV && s_src[v].bank != 0xFF) {
        sound_comm_seq_track_note(LOOPER_TRK, true, (uint8_t)(60 + v), vel);
    } else {
        /* Own synth per voice → that voice's pitch/pan apply. */
        sound_comm_looper_note(v, looper_drum_notes[v], vel);
    }
}

/* Push one voice's pan/pitch to Board C. */
static void looper_push_voice_fx(uint8_t v)
{
    if (v >= LOOPER_VOICES) return;
    sound_comm_looper_voice_fx(v, s_pan[v], s_pitch[v]);
}

static void looper_push_all_fx(void)
{
    sound_comm_looper_voice_fx(0xFF, 1, 0);      /* looper owns track 3 now */
    for (uint8_t v = 0; v < LOOPER_VOICES; v++) looper_push_voice_fx(v);
}

/* Load the WAV bank of any voice still waiting for one (slot records sync
 * from the SD card a moment after boot, so this retries on the slow path). */
static void looper_banks_poll(void)
{
    int64_t now = esp_timer_get_time();
    if (now - s_bank_poll_us < 500000) return;
    s_bank_poll_us = now;

    bool changed = false;
    for (int v = 0; v < LOOPER_VOICES; v++) {
        if (s_src[v].kind != SEQ_KIT_WAV || s_src[v].bank != 0xFF) continue;
        uint8_t bank = beat_sampler_slot_bank_ensure(s_src[v].val);
        if (bank != 0xFF) {
            s_src[v].bank = bank;
            changed = true;
            ESP_LOGI(TAG, "voice %d WAV slot %u ready on bank %u",
                     v, (unsigned)s_src[v].val, (unsigned)bank);
        }
    }
    if (changed) {
        looper_push_kit();
        sequencer_force_full_refresh();
        /* Audible confirmation that the assigned patch is ready. */
        if (!s_playing) {
            for (int v = 0; v < LOOPER_VOICES; v++)
                if (s_src[v].kind == SEQ_KIT_WAV && s_src[v].bank != 0xFF)
                    looper_play_voice((uint8_t)v, 100);
        }
    }
}

/* Point a voice at a user WAV slot (AUX1 picker). */
static void looper_voice_set_slot(uint8_t v, uint16_t slot)
{
    if (v >= LOOPER_VOICES) return;
    if (s_src[v].kind == SEQ_KIT_WAV)
        beat_sampler_slot_hold(s_src[v].val, false);

    uint8_t bank = beat_sampler_slot_bank_ensure(slot);
    beat_sampler_slot_hold(slot, true);

    s_src[v].kind = SEQ_KIT_WAV;
    s_src[v].val  = slot;
    s_src[v].bank = bank;
    looper_drum_names[v] = sfx_get_patch_name(slot);

    ESP_LOGI(TAG, "Voice %u ← slot %u (%s) bank %u", (unsigned)v,
             (unsigned)slot, looper_drum_names[v], (unsigned)bank);
    looper_push_kit();
    looper_play_voice(v, 100);          /* preview */
    looper_state_mark_dirty();
    sequencer_force_full_refresh();
}

/* Back to the built-in drum sample for a voice (AUX3 in the picker). */
/* Factory default for a voice: built-in bank v (Kick, Snare, CHH, ...). */
static void looper_voice_reset(uint8_t v)
{
    if (v >= LOOPER_VOICES) return;
    if (s_src[v].kind == SEQ_KIT_WAV)
        beat_sampler_slot_hold(s_src[v].val, false);

    s_voice_bank_idx[v] = v;
    s_src[v].kind = SEQ_KIT_DRUM;
    s_src[v].val  = s_voice_bank_notes[v];
    s_src[v].bank = 0xFF;
    looper_drum_notes[v] = (uint8_t)s_src[v].val;
    looper_drum_names[v] = s_voice_bank_names[v];

    ESP_LOGI(TAG, "Voice %u ← built-in %s", (unsigned)v, looper_drum_names[v]);
    looper_push_kit();
    looper_play_voice(v, 100);
    sequencer_force_full_refresh();
}

/* ═══════════════════════════════════════════════
 *  Init / Exit
 * ═══════════════════════════════════════════════ */

/* Mark the looper state as changed; looper_poll() writes it out once the
 * edits settle, so turning a knob does not mean an NVS erase per detent. */
static void looper_state_mark_dirty(void)
{
    s_state_dirty = true;
    s_state_dirty_us = esp_timer_get_time();
}

/* Cheap identity of the pattern, so a save/restore pair can be compared in
 * the log instead of eyeballing 16 bytes. */
static uint16_t looper_pattern_sum(void)
{
    uint16_t sum = 0;
    for (int i = 0; i < LOOPER_STEPS; i++) sum = (uint16_t)(sum * 31u + s_pattern[i]);
    return sum;
}

static void looper_state_save(void)
{
    looper_nvs_t blob;
    memset(&blob, 0, sizeof(blob));
    blob.version = LOOPER_NVS_VER;
    memcpy(blob.pattern, s_pattern, sizeof(blob.pattern));
    blob.bpm = s_bpm;
    blob.cur_voice = s_cur_voice;
    for (int v = 0; v < LOOPER_VOICES; v++) {
        blob.voice_bank_idx[v] = s_voice_bank_idx[v];
        blob.vol[v]   = s_vol[v];
        blob.pan[v]   = s_pan[v];
        blob.pitch[v] = s_pitch[v];
        blob.src_kind[v] = s_src[v].kind;
        blob.src_val[v]  = s_src[v].val;
        /* A pending bank (0xFF) is re-resolved by the next enter; store the
         * resolved one when there is one so the sound comes back immediately. */
        blob.src_bank[v] = s_src[v].bank;
    }

    nvs_handle_t h;
    if (nvs_open("synth", NVS_READWRITE, &h) != ESP_OK) return;
    esp_err_t err = nvs_set_blob(h, LOOPER_NVS_KEY, &blob, sizeof(blob));
    if (err == ESP_OK) err = nvs_set_u8(h, LOOPER_NVS_SWING, s_swing);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    s_state_dirty = false;
    ESP_LOGI(TAG, "state saved (%s): BPM=%u swing=%u%% pattern=0x%04x",
             err == ESP_OK ? "ok" : esp_err_to_name(err), (unsigned)s_bpm,
             (unsigned)s_swing, (unsigned)looper_pattern_sum());
}

/* Names are derived, not stored: a drum voice takes its name from the bank,
 * a WAV voice from the slot it points at. */
static void looper_state_apply_names(void)
{
    for (int v = 0; v < LOOPER_VOICES; v++) {
        if (s_src[v].kind == SEQ_KIT_WAV) {
            looper_drum_notes[v] = (uint8_t)(s_src[v].val & 0xFF);
            looper_drum_names[v] = sfx_get_patch_name(s_src[v].val);
        } else {
            uint8_t b = s_voice_bank_idx[v];
            if (b >= NUM_VOICE_BANK) b = 0;
            s_voice_bank_idx[v] = b;
            s_src[v].val = s_voice_bank_notes[b];
            s_src[v].bank = 0xFF;
            looper_drum_notes[v] = s_voice_bank_notes[b];
            looper_drum_names[v] = s_voice_bank_names[b];
        }
    }
}

static void looper_swing_load(void)
{
    nvs_handle_t h;
    uint8_t v;
    if (nvs_open("synth", NVS_READONLY, &h) != ESP_OK) return;
    if (nvs_get_u8(h, LOOPER_NVS_SWING, &v) == ESP_OK &&
        v >= LOOPER_SWING_MIN && v <= LOOPER_SWING_MAX) {
        s_swing = v;
    }
    nvs_close(h);
}

static bool looper_state_load(void)
{
    looper_nvs_t blob;
    size_t sz = sizeof(blob);
    nvs_handle_t h;
    if (nvs_open("synth", NVS_READONLY, &h) != ESP_OK) return false;
    esp_err_t err = nvs_get_blob(h, LOOPER_NVS_KEY, &blob, &sz);
    nvs_close(h);
    if (err != ESP_OK || sz != sizeof(blob) || blob.version != LOOPER_NVS_VER) {
        return false;
    }
    if (blob.bpm < LOOPER_BPM_MIN || blob.bpm > LOOPER_BPM_MAX) {
        return false;                       /* implausible: keep the default */
    }

    memcpy(s_pattern, blob.pattern, sizeof(s_pattern));
    s_bpm = blob.bpm;
    s_cur_voice = (blob.cur_voice < LOOPER_VOICES) ? blob.cur_voice : 0;
    for (int v = 0; v < LOOPER_VOICES; v++) {
        s_voice_bank_idx[v] = blob.voice_bank_idx[v];
        s_vol[v]   = (blob.vol[v] > 127) ? 100 : blob.vol[v];
        s_pan[v]   = (blob.pan[v] > 127) ? 64  : blob.pan[v];
        s_pitch[v] = blob.pitch[v];
        s_src[v].kind = (blob.src_kind[v] == SEQ_KIT_WAV) ? SEQ_KIT_WAV
                                                          : SEQ_KIT_DRUM;
        s_src[v].val  = blob.src_val[v];
        /* A WAV bank saved in NVS may be stale: mode entry asks again. */
        s_src[v].bank = (s_src[v].kind == SEQ_KIT_WAV) ? 0xFF
                                                       : blob.src_bank[v];
    }
    looper_state_apply_names();

    /* A WAV voice needs its bank held so Board C keeps the file loaded. */
    for (int v = 0; v < LOOPER_VOICES; v++) {
        if (s_src[v].kind == SEQ_KIT_WAV) beat_sampler_slot_hold(s_src[v].val, true);
    }
    ESP_LOGI(TAG, "state restored: BPM=%u pattern=0x%04x, %u voices",
             (unsigned)s_bpm, (unsigned)looper_pattern_sum(),
             (unsigned)LOOPER_VOICES);
    return true;
}

void looper_card_changed(void)
{
    for (int v = 0; v < LOOPER_VOICES; v++) {
        if (s_src[v].kind == SEQ_KIT_WAV) s_src[v].bank = 0xFF;
    }
    /* On the page, looper_poll() re-loads them; elsewhere mode entry does. */
    if (synthesizer_app_get_mode() == SYNTH_MODE_LOOPER) looper_push_kit();
}

void looper_mode_enter(void)
{
    src_defaults_once();
    swing_init_once();
    s_swing_waiting = 0;
    s_swing_shown_until_us = 0;
    looper_swing_load();

    /* The saved pattern/tempo/voices come back; only a first boot (or a
     * corrupt blob) starts from the factory beat: kick on 0,4,8,12; snare on
     * 4,12; CHH on evens. */
    if (!looper_state_load()) {
        for (int i = 0; i < LOOPER_STEPS; i++) s_pattern[i] = 0;
        s_pattern[0]  |= 0x01;
        s_pattern[4]  |= 0x01 | 0x02;
        s_pattern[8]  |= 0x01;
        s_pattern[12] |= 0x01 | 0x02;
        for (int i = 0; i < LOOPER_STEPS; i += 2) s_pattern[i] |= 0x04;  /* CHH */
    }

    s_cur_step  = 0;
    s_cur_voice = 0;
    s_m0_hold_active = false;
    s_m0_hold_want   = false;
    s_last_pulse_us = esp_timer_get_time();
    s_mode      = LOOPER_MODE_PAUSE;
    s_playing   = false;
    s_last_m0   = -1;
    s_last_m1   = -1;

    /* Board B handles all motor config via CMD_LOOPER_CASCADE */
    motor_comm_set_looper_cascade(true);
    /* Restore the GM drum kit on Board C — it may have been torn down by a
     * previous play/pause (i10V0) or superseded by another mode's FX. */
    sound_comm_drums_on();
    /* Voice sounds: one track channel carries the per-key kit (user WAV
     * slots + built-in drums).  Assignments survive page visits, but the
     * sequencer page may have reclaimed this channel, so always re-push. */
    looper_track_setup();
    looper_push_kit();
    looper_push_all_fx();
    for (int v = 0; v < LOOPER_VOICES; v++) {
        if (s_src[v].kind == SEQ_KIT_WAV && s_src[v].bank == 0xFF)
            s_src[v].bank = beat_sampler_slot_bank_ensure(s_src[v].val);
    }
    /* Board C's AMY sequencer is the master clock: sync tempo + 16-step
     * pattern length, then start it so beat pulses drive M1 stepping. */
    sound_comm_set_bpm(s_bpm);
    /* 16 steps span one 4/4 bar → each step is a 16th note (12 ticks at
     * PPQ 48: 125 ms at 120 BPM, 8 steps/s), which also makes Board C's
     * beat pulses arrive once per step. */
    sound_comm_set_pattern_len(LOOPER_STEPS, LOOPER_STEP_TICKS);
    sound_comm_sequencer_run(true);
    /* The page painted itself before this function ran, i.e. with the old
     * (or, after a reboot, empty) pattern in s_pattern.  Repaint the whole
     * grid now that the restored pattern and voice names are in place —
     * otherwise the boxes stay blank until the transport advances a column
     * and the incremental repaint happens to touch them. */
    sequencer_force_full_refresh();
    ESP_LOGI(TAG, "Looper 16×7 entered | mode=EDIT | BPM=%d | cascade=ON", s_bpm);
}

void looper_mode_exit(void)
{
    /* Leaving the page is a natural commit point: the debounce may not have
     * elapsed yet, and the user is done editing. */
    if (s_state_dirty) looper_state_save();
    if (s_swing_timer) esp_timer_stop(s_swing_timer);
    motor_comm_set_looper_cascade(false);
    midi_clock_out_stop();
    clear_sequencer();
    sound_comm_sequencer_run(false);  /* stop beat pulses to other modes */
    /* Hand the track channel back (bus share + sampler voices) and drop the
     * per-voice FX flag so the sequencer's own track 3 is unaffected. */
    sound_comm_looper_voice_fx(0xFF, 0, 0);
    sound_comm_seq_track_setup(LOOPER_TRK, SEQ_TRACK_OFF, 0);
    s_bpm_edit    = false;
    s_assign_open = false;
    s_playing = false;
    s_m0_hold_active = false;
    s_m0_hold_want   = false;
    /* Re-base the clock watchdog: a page transition runs looper_poll()
     * before looper_mode_enter(), which would otherwise see a stale pulse. */
    s_last_pulse_us   = 0;
    s_last_restart_us = 0;
    ESP_LOGI(TAG, "Looper mode exit | cascade=OFF");
}

/* ═══════════════════════════════════════════════
 *  Getters
 * ═══════════════════════════════════════════════ */

bool looper_is_playing(void)    { return s_playing; }
uint16_t looper_get_bpm(void)   { return midi_clock_bpm(s_bpm); }
uint8_t looper_get_cur_step(void)  { return s_cur_step; }
uint8_t looper_get_cur_voice(void) { return s_cur_voice; }
looper_mode_t looper_get_mode(void) { return s_mode; }

uint32_t looper_get_drum_color(uint8_t voice_idx)
{
    if (voice_idx >= LOOPER_VOICES) return 0xCCCCCC;
    uint8_t bank_i = s_voice_bank_idx[voice_idx];
    if (bank_i >= NUM_VOICE_BANK) return 0xCCCCCC;
    return s_voice_bank_colors[bank_i];
}

uint32_t looper_get_drum_highlight(uint8_t voice_idx)
{
    if (voice_idx >= LOOPER_VOICES) return 0xFFFFFF;
    uint8_t bank_i = s_voice_bank_idx[voice_idx];
    if (bank_i >= NUM_VOICE_BANK) return 0xFFFFFF;
    return s_voice_bank_highlight[bank_i];
}

uint8_t looper_get_step(uint8_t step)
{
    if (step < LOOPER_STEPS) return s_pattern[step];
    return 0;
}

/* ═══════════════════════════════════════════════
 *  Step model — encoder is the ONLY authority:
 *    • every encoder notch change → step = notch → play sound
 *    • Board B's motor always tries to advance one notch per beat,
 *      even while the user grabs the disc
 *    • grab: notch stops changing → step frozen (motor keeps pushing)
 *    • release: motor catches up → notch moves → steps resume
 *    • rotate left/right: notch decrements/increments → step + sound
 * ═══════════════════════════════════════════════ */

void looper_update_notches(uint8_t m0_notch, uint8_t m1_notch)
{
    /* Mixer page: M0 = pitch, M1 = pan of the voice the menu is on. */
    if (s_assign_open && s_mix_open) {
        if (esp_timer_get_time() >= s_assign_sync_until_us) {
            uint8_t v = s_assign_voice;
            int8_t  pitch = (int8_t)(m0_notch % LOOPER_MIX_PITCH_CELLS) - 12;
            uint8_t pan   = mix_pan_from_notch(m1_notch);
            bool moved = false;
            if (pitch != s_pitch[v]) {
                s_pitch[v] = pitch;
                looper_push_voice_fx(v);
                moved = true;
            }
            if (pan != s_pan[v]) {
                s_pan[v] = pan;
                looper_push_voice_fx(v);
                moved = true;
            }
            if (moved) {
                looper_state_mark_dirty();
                sequencer_assign_refresh();
                /* Audition the change: one hit per 150 ms so a fast sweep
                 * does not machine-gun the voice. */
                static int64_t s_mix_hit_us;
                int64_t now = esp_timer_get_time();
                if (now - s_mix_hit_us > 150000) {
                    s_mix_hit_us = now;
                    looper_play_voice(v, 100);
                }
            }
        }
        s_last_m0 = m0_notch;
        s_last_m1 = m1_notch;
        return;
    }

    /* Sound menu: M0 browses the sound list, M1 picks the target voice. */
    if (s_assign_open) {
        if (esp_timer_get_time() >= s_assign_sync_until_us) {
            uint8_t sel = (s_snd_count && m0_notch < s_snd_count)
                              ? m0_notch : s_assign_sel;
            uint8_t v   = (uint8_t)(m1_notch % LOOPER_VOICES);
            if (sel != s_assign_sel) {
                s_assign_sel = sel;
                /* Audition the built-in drums while scrolling; a user WAV
                 * cannot be previewed until it is assigned (the menu has no
                 * sampler key of its own). */
                if (!LOOPER_SND_IS_WAV(s_snd_list[sel]))
                    sound_comm_drum_note(s_voice_bank_notes[s_snd_list[sel]], 90);
                sequencer_assign_refresh();
            }
            if (v != s_assign_voice) {
                s_assign_voice = v;
                sequencer_assign_refresh();
            }
        }
        s_last_m0 = m0_notch;
        s_last_m1 = m1_notch;
        return;
    }

    /* In BPM edit M0 is a value knob with one cell per BPM step. */
    if (s_bpm_edit) {
        if (esp_timer_get_time() >= s_bpm_sync_until_us) {
            int bpm = LOOPER_BPM_MIN +
                      (int)(m0_notch % LOOPER_BPM_CELLS) * LOOPER_BPM_STEP;
            if (bpm > LOOPER_BPM_MAX) bpm = LOOPER_BPM_MAX;
            if (bpm != (int)s_bpm) {
                s_bpm = (uint16_t)bpm;
                /* A fast sweep crosses many cells — only the value the knob
                 * settles on is worth a frame to Board C. */
                s_bpm_dirty = true;
                s_bpm_dirty_us = esp_timer_get_time();
                looper_state_mark_dirty();
                sequencer_page_refresh();
            }
        }
        s_last_m0 = m0_notch;
    } else {
        if (m0_notch >= 4) m0_notch = 3;
    }
    if (m1_notch >= 16) m1_notch = 15;

    if (esp_timer_get_time() < s_step_ignore_until_us) {
        s_last_m0 = m0_notch;
        s_last_m1 = m1_notch;
        return;
    }

    bool changed = false;

    /* The encoder notch drives the step in every mode: play beats move
     * the motor (motor → notch → step), and manual rotation scrubs. */
    if (m1_notch != s_last_m1) {
        s_last_m1 = m1_notch;
        s_cur_step = m1_notch % LOOPER_STEPS;
        s_swing_waiting = 0;
        jog_fire_step(s_cur_step);   /* every step change plays sound */
        changed = true;
    }
    if (!s_bpm_edit && m0_notch != s_last_m0) {
        s_last_m0 = m0_notch;
    }

    if (changed) {
        ESP_LOGI(TAG, "Step %d (beat %d) [m0=%d m1=%d]%s", s_cur_step, s_cur_step % 4,
                 m0_notch, m1_notch, s_playing ? " beat-sync" : "");
        sequencer_request_refresh();
    }
}

/* ── Fire all active notes at a given step (jog) ── */
static void jog_fire_step(uint8_t step)
{
    if (!s_playing) {
        sound_comm_drums_on();          /* i10V6 — restore voices */
    }
    uint8_t bits = s_pattern[step];
    for (int v = 0; v < LOOPER_VOICES; v++) {
        if (bits & (1U << v)) {
            uint8_t vel = 100;
            if (v == 2 || v == 3) vel = 70;
            else if (v >= 4) vel = 85;
            looper_play_voice((uint8_t)v, vel);
        }
    }
}

/* ═══════════════════════════════════════════════
 *  Voice toggle (keyboard or external)
 * ═══════════════════════════════════════════════ */

void looper_toggle_voice(uint8_t voice_idx)
{
    if (voice_idx >= LOOPER_VOICES) return;

    uint8_t mask = (1U << voice_idx);
    if (s_pattern[s_cur_step] & mask) {
        s_pattern[s_cur_step] &= ~mask;
        ESP_LOGI(TAG, "Voice %d OFF @ step %d", voice_idx, s_cur_step);
    } else {
        s_pattern[s_cur_step] |= mask;
        ESP_LOGI(TAG, "Voice %d ON  @ step %d (%s)",
                 voice_idx, s_cur_step,
                 looper_drum_names[voice_idx]);
        /* Preview sound */
        if (s_mode == LOOPER_MODE_EDIT) {
            looper_play_voice(voice_idx, 80);
        }
    }
    s_cur_voice = voice_idx;
    looper_state_mark_dirty();
    sequencer_page_refresh();
}

/* ── FN + key: cycle voice assignment through bank ── */
void looper_reassign_voice(uint8_t voice_idx)
{
    if (voice_idx >= LOOPER_VOICES) return;

    s_voice_bank_idx[voice_idx] =
        (s_voice_bank_idx[voice_idx] + 1) % NUM_VOICE_BANK;

    uint8_t bank_i = s_voice_bank_idx[voice_idx];
    if (s_src[voice_idx].kind == SEQ_KIT_WAV)
        beat_sampler_slot_hold(s_src[voice_idx].val, false);
    s_src[voice_idx].kind = SEQ_KIT_DRUM;
    s_src[voice_idx].bank = 0xFF;
    s_src[voice_idx].val  = s_voice_bank_notes[bank_i];
    looper_drum_notes[voice_idx] = s_voice_bank_notes[bank_i];
    looper_drum_names[voice_idx] = s_voice_bank_names[bank_i];

    ESP_LOGI(TAG, "Voice %d reassigned → %s (MIDI %d)",
             voice_idx,
             looper_drum_names[voice_idx],
             looper_drum_notes[voice_idx]);

    /* Preview the new sound */
    looper_push_kit();
    looper_play_voice(voice_idx, 80);
    looper_state_mark_dirty();
    sequencer_force_full_refresh();  /* full repaint — preset colour changed */
}

/* ── Keyboard note handler ──────────────────── */
static void looper_swing_set(uint8_t pct)
{
    if (pct != s_swing) {
        s_swing = pct;
        ESP_LOGI(TAG, "Swing %u%%", (unsigned)pct);
        looper_state_mark_dirty();
    }
    sequencer_page_refresh();
}

uint8_t looper_get_swing(void) { return s_swing; }

bool looper_swing_is_shown(void)
{
    return !s_assign_open &&
           (s_bpm_edit || esp_timer_get_time() < s_swing_shown_until_us);
}

/* The title and the lights of C# and D# change as swing comes and goes. */
static void looper_swing_show_poll(void)
{
    bool shown = looper_swing_is_shown();
    if (shown == s_swing_was_shown || !sequencer_page_refresh()) return;
    s_swing_was_shown = shown;
    led_refresh();
}

void looper_handle_note(uint8_t midi_note, bool on)
{
    if (!on) return;  /* only act on key press */

    /* C# / D# = selected voice's volume, only while the sound menu is open
     * (their LEDs are lit then).  Step 4 so a full range sweep stays quick. */
    if (s_assign_open && (midi_note == 61 || midi_note == 63)) {
        uint8_t v = s_assign_voice;
        int vol = (int)s_vol[v] + (midi_note == 63 ? 4 : -4);
        if (vol < 0)   vol = 0;
        if (vol > 127) vol = 127;
        if ((uint8_t)vol != s_vol[v]) {
            s_vol[v] = (uint8_t)vol;
            ESP_LOGI(TAG, "Voice %u volume %u", (unsigned)v, (unsigned)vol);
            if (s_vol[v] > 0) looper_play_voice(v, 100);   /* audible check */
            looper_state_mark_dirty();
            sequencer_assign_refresh();
        }
        return;
    }

    /* Elsewhere on the page they are swing, heard as the loop plays. */
    if (midi_note == 61 || midi_note == 63) {
        s_swing_shown_until_us = esp_timer_get_time() + SWING_SHOW_US;
        looper_swing_set(looper_swing_nudge(s_swing, midi_note == 63 ? 1 : -1));
        return;
    }

    /* Map white keys C4(60) through B4(71) to voice 0-6 */
    /* White key MIDI notes: 60=C, 62=D, 64=E, 65=F, 67=G, 69=A, 71=B */
    static const uint8_t s_white_keys[LOOPER_VOICES] = {60,62,64,65,67,69,71};
    int voice = -1;
    for (int i = 0; i < LOOPER_VOICES; i++) {
        if (midi_note == s_white_keys[i]) { voice = i; break; }
    }
    if (voice < 0) return;

    looper_toggle_voice((uint8_t)voice);
}

/* ═══════════════════════════════════════════════
 *  Mode & Transport
 * ═══════════════════════════════════════════════ */

/* ═══════════════════════════════════════════════
 *  AUX1 — sound menu (M0 = sound, M1 = voice)
 *
 *  Candidates are the 12 built-in drum samples followed by every populated
 *  Beat & Sampler user slot (258..359).  The menu lives on the looper page,
 *  so neither knob has to leave the mode's notch plumbing.
 * ═══════════════════════════════════════════════ */

/* Built-in drums first, then the user WAV slots that actually have a file. */
static void snd_list_build(void)
{
    s_snd_count = 0;
    for (int b = 0; b < NUM_VOICE_BANK && s_snd_count < LOOPER_SND_MAX; b++)
        s_snd_list[s_snd_count++] = LOOPER_SND_DRUM((uint8_t)b);

    /* The full user-preset range (258..359), like Beat & Sampler's own
     * picker: slots without a file read "- empty -" but stay selectable so
     * the numbering matches what the user sees elsewhere. */
    for (uint16_t slot = SFX_NUM_FX;
         slot < SFX_NUM_SLOTS && s_snd_count < LOOPER_SND_MAX; slot++)
        s_snd_list[s_snd_count++] = LOOPER_SND_WAV(slot);

    /* Names may still be syncing from the SD card. */
    if (!beat_sampler_names_synced()) beat_sampler_request_names_sync();
}

static uint8_t snd_find_for_voice(uint8_t v)
{
    if (s_src[v].kind == SEQ_KIT_WAV) {
        for (uint8_t i = 0; i < s_snd_count; i++)
            if (LOOPER_SND_IS_WAV(s_snd_list[i]) &&
                LOOPER_SND_SLOT(s_snd_list[i]) == s_src[v].val)
                return i;
        return 0;
    }
    uint8_t bank = s_voice_bank_idx[v];
    return (bank < s_snd_count) ? bank : 0;   /* drums occupy 0..11 */
}

static void looper_voice_set_drum(uint8_t v, uint8_t bank_i)
{
    if (v >= LOOPER_VOICES || bank_i >= NUM_VOICE_BANK) return;
    if (s_src[v].kind == SEQ_KIT_WAV)
        beat_sampler_slot_hold(s_src[v].val, false);

    s_voice_bank_idx[v]  = bank_i;
    s_src[v].kind = SEQ_KIT_DRUM;
    s_src[v].bank = 0xFF;
    s_src[v].val  = s_voice_bank_notes[bank_i];
    looper_drum_notes[v] = s_voice_bank_notes[bank_i];
    looper_drum_names[v] = s_voice_bank_names[bank_i];

    ESP_LOGI(TAG, "Voice %u ← built-in %s", (unsigned)v, looper_drum_names[v]);
    looper_push_kit();
}

/* ═══════════════════════════════════════════════
 *  Per-voice mixer page (AUX2 inside the sound menu)
 *
 *  M0 = pitch (-12..+12 semitones), M1 = pan (0..127, 64 = centre).  Both act
 *  on the voice the sound menu is currently on.  Volume is not a knob: C# and
 *  D# step it down/up by 4 and their LEDs light while the menu is open.
 * ═══════════════════════════════════════════════ */
/* Point both knobs at the voice's current pitch/pan. */
static void looper_mix_home_knobs(void)
{
    motor_comm_set_detents(0, LOOPER_MIX_PITCH_CELLS);
    motor_comm_set_mode(0, MOTOR_MODE_DETENT);
    motor_comm_set_detents(1, LOOPER_MIX_PAN_CELLS);
    motor_comm_set_mode(1, MOTOR_MODE_DETENT);
    motor_comm_set_angle(0, (uint16_t)((uint32_t)(s_pitch[s_assign_voice] + 12) *
                                       36000u / LOOPER_MIX_PITCH_CELLS));
    motor_comm_set_angle(1, (uint16_t)((uint32_t)mix_pan_to_notch(s_pan[s_assign_voice]) *
                                       36000u / LOOPER_MIX_PAN_CELLS));
    s_assign_sync_until_us = esp_timer_get_time() + 600000;
    s_assign_released = false;
}

/* Back to the sound list: M0 browses sounds, M1 picks the voice. */
static void looper_mix_close_knobs(void)
{
    motor_comm_set_detents(0, s_snd_count ? s_snd_count : 1);
    motor_comm_set_mode(0, MOTOR_MODE_FINE_DETENT);
    motor_comm_set_detents(1, LOOPER_VOICES);
    motor_comm_set_mode(1, MOTOR_MODE_DETENT);
    motor_comm_set_angle(0, (uint16_t)((uint32_t)s_assign_sel * 36000u /
                                       (s_snd_count ? s_snd_count : 1)));
    motor_comm_set_angle(1, (uint16_t)((uint32_t)s_assign_voice * 36000u /
                                       LOOPER_VOICES));
    s_assign_sync_until_us = esp_timer_get_time() + 600000;
    s_assign_released = false;
}

static void looper_mix_toggle(void)
{
    if (!s_assign_open) return;
    s_mix_open = !s_mix_open;
    if (s_mix_open) looper_mix_home_knobs();
    else            looper_mix_close_knobs();
    ESP_LOGI(TAG, "Sound menu → %s page (voice %u)",
             s_mix_open ? "PITCH/PAN" : "SOUND", (unsigned)s_assign_voice);
    sequencer_force_full_refresh();
    sequencer_assign_refresh();
}

/** Harness hook: same path AUX2 takes inside the menu. */
void looper_debug_mix_toggle(void) { looper_mix_toggle(); }

static void looper_assign_close(void)
{
    if (!s_assign_open) return;
    s_assign_open = false;
    s_mix_open    = false;
    s_aux2_state  = 0;               /* AUX2 is the mixer toggle, not a close */
    synthesizer_app_restore_mode_motors();   /* M0/M1 back to 4/16 detents */
    s_last_m0 = -1;
    s_last_m1 = -1;
    s_step_ignore_until_us = esp_timer_get_time() + 500000;
    motor_comm_set_looper_cascade(true);
    sequencer_force_full_refresh();
}

static void looper_assign_open(void)
{
    /* M0 becomes a browse knob — leave the tempo editor first. */
    looper_bpm_edit_exit();
    if (s_playing) looper_handle_aux3();     /* audition needs silence */

    /* Changing M1's detents changes its notch — with the cascade on, that
     * would re-target M0 and fight the menu's own angles. */
    motor_comm_set_looper_cascade(false);

    snd_list_build();
    s_assign_voice = s_cur_voice;
    s_assign_sel   = snd_find_for_voice(s_assign_voice);
    s_assign_open  = true;

    motor_comm_set_detents(0, s_snd_count ? s_snd_count : 1);
    motor_comm_set_mode(0, MOTOR_MODE_FINE_DETENT);
    motor_comm_set_detents(1, LOOPER_VOICES);
    motor_comm_set_mode(1, MOTOR_MODE_DETENT);
    motor_comm_set_angle(
        0, (uint16_t)((uint32_t)s_assign_sel * 36000u /
                      (s_snd_count ? s_snd_count : 1)));
    motor_comm_set_angle(
        1, (uint16_t)((uint32_t)s_assign_voice * 36000u / LOOPER_VOICES));
    s_assign_sync_until_us = esp_timer_get_time() + 600000;
    s_assign_released = false;

    looper_push_all_fx();
    ESP_LOGI(TAG, "SOUND menu ON | track %u (%s) | %u sounds",
             (unsigned)s_assign_voice, looper_drum_names[s_assign_voice],
             (unsigned)s_snd_count);
    sequencer_force_full_refresh();
}

/* Returns false when the highlighted entry cannot be assigned (an empty
 * user slot) — the menu then stays open instead of silently pointing a
 * track at nothing. */
static bool looper_assign_apply(void)
{
    if (!s_assign_open || s_assign_sel >= s_snd_count) return false;
    uint16_t e = s_snd_list[s_assign_sel];
    if (LOOPER_SND_IS_WAV(e)) {
        uint16_t slot = LOOPER_SND_SLOT(e);
        const char *nm = beat_sampler_slot_name_ro(slot);
        if (!nm || !nm[0]) {
            ESP_LOGW(TAG, "ASSIGN ignored: slot %u has no file", (unsigned)slot);
            return false;
        }
        looper_voice_set_slot(s_assign_voice, slot);
    } else {
        looper_voice_set_drum(s_assign_voice, (uint8_t)e);
        sequencer_force_full_refresh();
    }
    looper_play_voice(s_assign_voice, 100);
    return true;
}

void looper_handle_aux1(void)
{
    if (s_assign_open) {
        if (looper_assign_apply()) looper_assign_close();
        return;
    }
    looper_assign_open();
}

/* AUX3 while the menu is open: voice back to its default built-in sample. */
static void looper_handle_aux3_picker(void)
{
    if (!s_assign_open) return;
    looper_voice_reset(s_assign_voice);
    looper_assign_close();
}

/* ── Sound-menu accessors (UI) ──────────────── */
bool looper_assign_is_open(void) { return s_assign_open; }
bool looper_assign_mix_open(void) { return s_mix_open; }
uint8_t looper_voice_volume(uint8_t v) { return (v < LOOPER_VOICES) ? s_vol[v] : 0; }
uint8_t looper_voice_pan(uint8_t v)    { return (v < LOOPER_VOICES) ? s_pan[v] : 64; }
int8_t  looper_voice_pitch(uint8_t v)  { return (v < LOOPER_VOICES) ? s_pitch[v] : 0; }
uint8_t looper_assign_voice(void) { return s_assign_voice; }
uint8_t looper_assign_sel(void) { return s_assign_sel; }

const char *looper_assign_voice_name(void)
{
    return looper_drum_names[s_assign_voice];
}

/* Left column: "D1".."D12" for the built-in drums, the slot number for a
 * user patch.  Copied by the caller before the next call. */
const char *looper_assign_item_tag(uint8_t i)
{
    static char buf[8];
    if (i >= s_snd_count) return "";
    uint16_t e = s_snd_list[i];
    if (LOOPER_SND_IS_WAV(e))
        snprintf(buf, sizeof(buf), "%u", (unsigned)LOOPER_SND_SLOT(e));
    else
        snprintf(buf, sizeof(buf), "D%u", (unsigned)(e + 1));
    return buf;
}

const char *looper_assign_item_name(uint8_t i)
{
    if (i >= s_snd_count) return "";
    uint16_t e = s_snd_list[i];
    if (LOOPER_SND_IS_WAV(e)) {
        const char *nm = beat_sampler_slot_name_ro(LOOPER_SND_SLOT(e));
        return (nm && nm[0]) ? nm : "- empty -";
    }
    return s_voice_bank_names[e];
}

/* Board C is the master clock; if it ever stops (a missed hold edge, a B or C
 * reboot) nothing would be scheduled again.  Restart it when playing but
 * silent for a couple of seconds. */
/* Console test hooks (la1/la2/la3) must not run the AUX handlers on the
 * console task: they refresh LVGL, and doing that from the wrong task wedged
 * the UI often enough to reboot Board A.  They post a request here and the
 * app-task poll runs it instead. */
static volatile uint8_t s_sim_aux_req = 0;

void looper_request_aux(uint8_t which)
{
    if (which >= 1 && which <= 3) s_sim_aux_req = which;
}

static volatile int8_t s_sim_voice_req = -1;

void looper_request_sim_voice(uint8_t voice_idx)
{
    if (voice_idx < LOOPER_VOICES) s_sim_voice_req = (int8_t)voice_idx;
}

static void looper_service_sim_aux(void)
{
    if (s_sim_voice_req >= 0) {
        uint8_t v = (uint8_t)s_sim_voice_req;
        s_sim_voice_req = -1;
        looper_toggle_voice(v);      /* same path as a keyboard press */
    }
    uint8_t which = s_sim_aux_req;
    if (which == 0) return;
    s_sim_aux_req = 0;
    if (which == 1) looper_handle_aux1();
    else if (which == 2) looper_cycle_bpm();
    else looper_handle_aux3();
}

static void looper_midi_transport_apply(void);

void looper_poll(void)
{
    looper_service_sim_aux();  /* deferred console AUX presses */
    looper_midi_transport_apply();   /* Start / Stop from a MIDI host */

    /* Write the pattern/tempo/mixer once the edits have settled. */
    if (s_state_dirty &&
        esp_timer_get_time() - s_state_dirty_us > LOOPER_SAVE_DEBOUNCE_US) {
        looper_state_save();
    }
    looper_aux2_poll();      /* AUX2 tap = preset, hold = BPM edit */
    looper_swing_show_poll();
    looper_banks_poll();     /* finish loading any user-slot WAV banks */

    /* Sound menu: the knobs are re-homed onto the current selection when it
     * opens, which leaves Board B holding that angle.  Hand them back to the
     * detent law once the move is done, or the user cannot turn them. */
    if (s_assign_open) {
        int64_t now_us = esp_timer_get_time();
        if (!s_assign_released && now_us >= s_assign_sync_until_us) {
            s_assign_released = true;
            motor_comm_set_mode(0, MOTOR_MODE_FINE_DETENT);
            motor_comm_set_mode(1, MOTOR_MODE_DETENT);
        }
        /* Slot names sync from the SD card a moment after opening. */
        static int64_t s_name_refresh_us;
        if (now_us - s_name_refresh_us > 500000) {
            s_name_refresh_us = now_us;
            sequencer_assign_refresh();
        }
    }

    /* Tempo edits settle before they reach Board C. */
    if (s_bpm_dirty && (esp_timer_get_time() - s_bpm_dirty_us) > 80000) {
        s_bpm_dirty = false;
        sound_comm_set_bpm(s_bpm);
        ESP_LOGI(TAG, "BPM → %d", (int)s_bpm);
    }

    /* Apply a hold edge reported by Board B (app task only).  Board B can keep
     * reporting a hold long after the hand is gone (it latches while the
     * transport is stopped), so a start edge is only honoured while rolling
     * and never for longer than a grip can last.  Otherwise a stale edge muted
     * the loop the instant PLAY was pressed. */
    int64_t hold_now = esp_timer_get_time();
    bool hold_want = s_m0_hold_want;
    if (hold_want && (hold_now - s_m0_hold_us) > M0_HOLD_MAX_US) {
        hold_want = false;      /* lost release edge: resume anyway */
        s_m0_hold_want = false;
        ESP_LOGW(TAG, "M0 hold stale (>%d s) — resuming", (int)(M0_HOLD_MAX_US / 1000000));
    }
    if (s_mode == LOOPER_MODE_PLAY && hold_want != s_m0_hold_active) {
        s_m0_hold_active = hold_want;
        s_m0_hold_us = hold_now;
        if (!s_m0_hold_active) {
            s_last_pulse_us = hold_now;   /* don't trip the clock watchdog */
            s_last_restart_us = 0;
        }
        sound_comm_sequencer_run(!s_m0_hold_active);
        ESP_LOGI(TAG, "M0 hold %s — loop %s",
                 s_m0_hold_active ? "start" : "end",
                 s_m0_hold_active ? "paused" : "resumed");
    }
    if (s_mode != LOOPER_MODE_PLAY) {
        s_m0_hold_want   = false;   /* nothing to hold while stopped */
        s_m0_hold_active = false;
        s_c_alive_last = sound_comm_is_alive();
        return;
    }

    /* Board C came back (reboot / brown-out): its pattern and clock are gone,
     * so push the whole looper state again. */
    bool alive = sound_comm_is_alive();
    if (alive && !s_c_alive_last) {
        ESP_LOGW(TAG, "Board C back — re-pushing looper state");
        sound_comm_drums_on();
        sound_comm_set_bpm(s_bpm);
        sound_comm_set_pattern_len(LOOPER_STEPS, LOOPER_STEP_TICKS);
        /* NOT schedule_full_pattern(): that fallback played the whole pattern
         * on the shared GM kit, i.e. a second, centred copy of every drum.
         * With the per-voice synths that copy leaked into both channels and
         * made panning look broken.  Board A fires the steps live anyway. */
        clear_sequencer();
        sound_comm_sequencer_run(true);
        s_last_pulse_us = esp_timer_get_time();
    }
    s_c_alive_last = alive;

    if (s_m0_hold_active) return;
    int64_t now = esp_timer_get_time();
    if (s_last_pulse_us == 0) {
        s_last_pulse_us = now;
        return;
    }
    if (now - s_last_pulse_us < 2000000) return;
    if (now - s_last_restart_us < 2000000) return;
    s_last_restart_us = now;
    s_last_pulse_us = now;
    ESP_LOGW(TAG, "no beat pulses — restarting Board C clock");
    sound_comm_set_bpm(s_bpm);
    sound_comm_sequencer_run(true);
}

/* The receive task only records what the host did; looper_poll() (the app
 * task) presses the AUX3 toggle, as AUX3 itself would: it repaints the page.
 * The looper's steps follow its disc, not a pattern phase, so Start and
 * Continue are the same here. */
static volatile mclk_act_t s_midi_act = MCLK_NONE;

void looper_midi_transport(mclk_act_t act)
{
    if (act != MCLK_NONE) s_midi_act = act;
}

static void looper_midi_transport_apply(void)
{
    mclk_act_t act = s_midi_act;
    if (act == MCLK_NONE) return;
    s_midi_act = MCLK_NONE;
    if ((act == MCLK_START || act == MCLK_CONTINUE) && s_mode == LOOPER_MODE_PAUSE) {
        looper_handle_aux3();
    } else if (act == MCLK_STOP && s_mode == LOOPER_MODE_PLAY) {
        looper_handle_aux3();
    }
}

void looper_handle_aux3(void)
{
    ESP_LOGI(TAG, "AUX3 entry: s_mode=%d s_playing=%d", (int)s_mode, (int)s_playing);
    if (s_assign_open) {          /* sound menu: AUX3 = restore the default */
        looper_handle_aux3_picker();
        return;
    }
    /* Starting/stopping always leaves the tempo editor (M0 must go back to
     * being the cascade knob). */
    looper_bpm_edit_exit();
    if (s_mode == LOOPER_MODE_PLAY) {
        if (s_swing_timer) esp_timer_stop(s_swing_timer);
        midi_clock_out_stop();
        sound_comm_drums_off();
        s_mode      = LOOPER_MODE_PAUSE;
        s_playing   = false;
        /* Manual nudging again: M0 may drive M1. */
        motor_comm_set_looper_cascade(true);
    } else if (s_mode == LOOPER_MODE_PAUSE) {
        /* Board C's sequencer is the master clock — beat pulses command
         * M1 to advance, and the encoder notch drives the steps. */
        sound_comm_drums_on();
        sound_comm_set_bpm(s_bpm);
        /* Always restart Board C's clock: a hold or a previous stop may have
         * left it off, and then nothing would ever be scheduled again. */
        sound_comm_sequencer_run(true);
        /* Transport start is authoritative: whatever Board B reported while we
         * were stopped is history, so begin with a clean (unheld) transport. */
        s_m0_hold_want   = false;
        s_m0_hold_active = false;
        s_m0_hold_us     = esp_timer_get_time();
        s_last_pulse_us  = s_m0_hold_us;
        s_swing_waiting = 0;
        s_mode      = LOOPER_MODE_PLAY;
        s_playing   = true;
        /* The beat now owns M1 — tell Board B to stop letting M0 drive it. */
        motor_comm_set_looper_cascade(true);
        midi_clock_out_start(LOOPER_STEP_TICKS);  /* align to a step boundary */
    }
    /* EDIT mode: AUX3 does nothing */
    ESP_LOGI(TAG, "AUX3 → %s", s_playing ? "PLAY" : "PAUSE");
    sequencer_page_refresh();
}

/* ═══════════════════════════════════════════════
 *  AUX2 — tap cycles presets, hold opens BPM edit
 * ═══════════════════════════════════════════════ */

/* BPM edit: M0 becomes a value knob with one cell per BPM step, so a single
 * turn spans the whole 50..180 range.  The cascade is suspended for the
 * duration — otherwise every M1 step would nudge the tempo. */
static void looper_bpm_edit_enter(void)
{
    if (s_bpm_edit) return;
    s_bpm_edit = true;

    motor_comm_set_looper_cascade(false);
    motor_comm_set_detents(0, LOOPER_BPM_CELLS);
    motor_comm_set_mode(0, MOTOR_MODE_FINE_DETENT);

    int cell = ((int)s_bpm - LOOPER_BPM_MIN) / LOOPER_BPM_STEP;
    if (cell < 0) cell = 0;
    if (cell >= LOOPER_BPM_CELLS) cell = LOOPER_BPM_CELLS - 1;
    motor_comm_set_angle(
        0, (uint16_t)((uint32_t)cell * 36000u / LOOPER_BPM_CELLS));
    s_bpm_sync_until_us = esp_timer_get_time() + 600000;

    ESP_LOGI(TAG, "BPM edit ON (bpm=%d, %d cells)", (int)s_bpm,
             LOOPER_BPM_CELLS);
    sequencer_page_refresh();
}

static void looper_bpm_edit_exit(void)
{
    if (!s_bpm_edit) return;
    s_bpm_edit = false;
    if (s_bpm_dirty) {                 /* flush the last tempo change */
        s_bpm_dirty = false;
        sound_comm_set_bpm(s_bpm);
        looper_state_mark_dirty();
        ESP_LOGI(TAG, "BPM → %d", (int)s_bpm);
    }
    synthesizer_app_restore_mode_motors();   /* M0 back to 4 detents */
    motor_comm_set_looper_cascade(true);
    ESP_LOGI(TAG, "BPM edit OFF (bpm=%d)", (int)s_bpm);
    sequencer_page_refresh();
}

bool looper_is_bpm_edit(void) { return s_bpm_edit; }

/* Harness hook: enter/leave the BPM editor without a button press. */
void looper_debug_bpm_edit(bool on)
{
    if (on) looper_bpm_edit_enter();
    else    looper_bpm_edit_exit();
}

/* AUX2 tap/hold/release.  Runs from looper_poll() (10 ms app tick) because
 * the app's button chain only reports press edges.
 * 0 = idle, 1 = down, 2 = swallow until release (a press that closed the
 * sound picker must not also cycle the tempo). */
#define LOOPER_AUX_HOLD_US 550000LL
static int64_t s_aux2_t_press = 0;
static bool    s_aux2_hold_fired = false;

static void looper_aux2_poll(void)
{
    extern bool s_btn_aux2_pressed;

    bool pressed = s_btn_aux2_pressed;
    int64_t now  = esp_timer_get_time();

    if (s_assign_open) {        /* sound menu: AUX2 = PITCH/PAN page toggle */
        if (pressed && s_aux2_state == 0) {
            s_aux2_state = 2;       /* swallow this press until release */
            looper_mix_toggle();
        } else if (!pressed && s_aux2_state == 2) {
            s_aux2_state = 0;
        }
        return;
    }

    if (s_aux2_state == 2) {
        if (!pressed) s_aux2_state = 0;
        return;
    }

    if (pressed && s_aux2_state == 0) {
        s_aux2_state = 1;
        s_aux2_t_press = now;
        s_aux2_hold_fired = false;
    } else if (pressed && s_aux2_state == 1) {
        if (!s_aux2_hold_fired && (now - s_aux2_t_press) >= LOOPER_AUX_HOLD_US) {
            s_aux2_hold_fired = true;
            if (s_bpm_edit) looper_bpm_edit_exit();
            else            looper_bpm_edit_enter();
        }
    } else if (!pressed && s_aux2_state == 1) {
        s_aux2_state = 0;
        if (!s_aux2_hold_fired) {
            if (s_bpm_edit) looper_bpm_edit_exit();   /* tap closes the edit */
            else            looper_cycle_bpm();       /* short tap: preset   */
        }
    }
}

/* ── BPM preset cycle (short tap) ─────────────
 * A round-number ladder covering the WHOLE tempo range, so one tap walks from
 * 60 to 400 and wraps.  The old hard-coded list stopped at 180, leaving more
 * than half the range reachable only through the hold-editor. */
#define BPM_PRESET_STEP 20
#define BPM_PRESET_COUNT \
    ((LOOPER_BPM_MAX - LOOPER_BPM_MIN) / BPM_PRESET_STEP + 1)

static uint16_t bpm_preset(size_t i)
{
    int v = LOOPER_BPM_MIN + (int)i * BPM_PRESET_STEP;
    return (uint16_t)((v > LOOPER_BPM_MAX) ? LOOPER_BPM_MAX : v);
}

void looper_cycle_bpm(void)
{
    /* Next preset above the current tempo — works for a free-form value
     * left behind by the BPM editor too (it has no exact preset match). */
    size_t next = 0;
    for (size_t i = 0; i < (size_t)BPM_PRESET_COUNT; i++) {
        if (bpm_preset(i) > s_bpm) { next = i; break; }
    }
    s_bpm_dirty = false;                 /* this value is pushed right away */
    s_bpm = bpm_preset(next);
    sound_comm_set_bpm(s_bpm);
    looper_state_mark_dirty();
    ESP_LOGI(TAG, "BPM → %d (%u/%d)", s_bpm, (unsigned)next + 1u,
             (int)BPM_PRESET_COUNT);
    sequencer_page_refresh();
}

/* ═══════════════════════════════════════════════
 *  The SysEx editor's page (host_params.c)
 * ═══════════════════════════════════════════════ */

_Static_assert(MD7_LOOPER_STEPS == LOOPER_STEPS && MD7_LOOPER_VOICES == LOOPER_VOICES,
               "the editor's page has another shape");

/* One hit of a voice being changed, as the mixer page gives; the loop itself
 * is heard while it plays. */
static void host_audition(uint8_t v)
{
    static int64_t s_hit_us;
    int64_t now = esp_timer_get_time();
    if (s_playing || now - s_hit_us < 150000) return;
    s_hit_us = now;
    looper_play_voice(v, 100);
}

static void host_set_sound(uint8_t v, uint16_t sound)
{
    if (sound == looper_host_get((uint8_t)(MD7_LOOPER_SOUND + v))) return;
    if (sound < NUM_VOICE_BANK) {
        looper_voice_set_drum(v, (uint8_t)sound);
        host_audition(v);
        looper_state_mark_dirty();
        sequencer_force_full_refresh();
        return;
    }
    /* As in the sound menu, not a slot without a file. */
    if (beat_sampler_slot_name_ro(sound)[0]) looper_voice_set_slot(v, sound);
}

int16_t looper_host_get(uint8_t id)
{
    if (id < MD7_LOOPER_PLAYING) return s_pattern[id - MD7_LOOPER_STEP] & 0x7F;
    if (id == MD7_LOOPER_PLAYING) return s_playing;
    if (id == MD7_LOOPER_BPM) return (int16_t)looper_get_bpm();
    if (id == MD7_LOOPER_SWING) return s_swing;
    if (id >= MD7_LOOPER_COUNT) return 0;
    uint8_t v = (uint8_t)((id - MD7_LOOPER_SOUND) % LOOPER_VOICES);
    if (id >= MD7_LOOPER_PITCH)  return s_pitch[v];
    if (id >= MD7_LOOPER_PAN)    return s_pan[v];
    if (id >= MD7_LOOPER_VOLUME) return s_vol[v];
    return s_src[v].kind == SEQ_KIT_WAV ? (int16_t)s_src[v].val : s_voice_bank_idx[v];
}

void looper_host_set(uint8_t id, int16_t value)
{
    if (id < MD7_LOOPER_PLAYING) {
        uint8_t step = (uint8_t)(id - MD7_LOOPER_STEP);
        s_pattern[step] = (uint8_t)value;
        looper_state_mark_dirty();
        sequencer_column_refresh(step);
        return;
    }
    /* The sound menu has the discs on a voice, and plays with the loop off. */
    if (s_assign_open || id >= MD7_LOOPER_COUNT) return;
    if (id == MD7_LOOPER_PLAYING) {
        if ((value != 0) != s_playing) looper_handle_aux3();
        return;
    }
    if (id == MD7_LOOPER_BPM) {
        /* M0 is setting it, or a MIDI host's clock is. */
        if (s_bpm_edit || looper_get_bpm() != s_bpm) return;
        s_bpm = (uint16_t)value;
        s_bpm_dirty = true;
        s_bpm_dirty_us = esp_timer_get_time();
        looper_state_mark_dirty();
        sequencer_page_refresh();
        return;
    }
    if (id == MD7_LOOPER_SWING) {
        looper_swing_set((uint8_t)value);
        return;
    }
    uint8_t v = (uint8_t)((id - MD7_LOOPER_SOUND) % LOOPER_VOICES);
    if (id < MD7_LOOPER_VOLUME) {
        host_set_sound(v, (uint16_t)value);
        return;
    }
    if (id >= MD7_LOOPER_PITCH)    s_pitch[v] = (int8_t)value;
    else if (id >= MD7_LOOPER_PAN) s_pan[v] = (uint8_t)value;
    else                           s_vol[v] = (uint8_t)value;
    if (id >= MD7_LOOPER_PAN) looper_push_voice_fx(v);
    host_audition(v);
    looper_state_mark_dirty();
}

static void clear_sequencer(void)
{
    sound_comm_sequencer_clear();
}

/* ═══════════════════════════════════════════════
 *  Beat Sync (Board C → Board A)
 * ═══════════════════════════════════════════════ */

/* Debug: 60 x 100 ms trace of the discs and the step the looper follows. */
void looper_debug_trace(void)
{
    ESP_LOGI(TAG, "TRACE begin mode=%d playing=%d step=%u",
             (int)s_mode, (int)s_playing, (unsigned)s_cur_step);
    for (int i = 0; i < 60; i++) {
        float a0 = 0.0f, a1 = 0.0f;
        motor_comm_get_angle_f(0, &a0);
        motor_comm_get_angle_f(1, &a1);
        ESP_LOGI(TAG, "T%02d step=%2u m0=%7.2f n0=%d m1=%7.2f n1=%d %s",
                 i, (unsigned)s_cur_step, (double)a0, s_last_m0,
                 (double)a1, s_last_m1, s_playing ? "PLAY" : "PAUSE");
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    ESP_LOGI(TAG, "TRACE end");
}

/* Board B reports the M0 grip from its UART RX task — never talk to Board C
 * from there, just record the request and let looper_poll() (app task) do it. */
void looper_on_m0_hold(bool held)
{
    s_m0_hold_want = held;
    s_m0_hold_us   = esp_timer_get_time();   /* a start edge only counts if fresh */
}

static void push_disc(uint8_t step)
{
    uint8_t vel = (step % 4 == 0) ? 100 : 40;
    motor_comm_send_beat_pulse(step, vel);
}

/* The loop may have been stopped or held while the push waited. */
static void swing_timer_cb(void *arg)
{
    (void)arg;
    if (!s_playing || s_m0_hold_active) return;
    push_disc(s_swing_pulse_step);
}

static void swing_init_once(void)
{
    if (s_swing_timer) return;
    const esp_timer_create_args_t args = {
        .callback = swing_timer_cb,
        .name     = "looper_swing",
    };
    if (esp_timer_create(&args, &s_swing_timer) != ESP_OK) s_swing_timer = NULL;
}

void looper_on_beat_pulse(uint8_t step, uint8_t total_steps)
{
    s_last_pulse_us = esp_timer_get_time();
    if (s_mode != LOOPER_MODE_PLAY) return;

    /* The motor always tries to advance one notch per beat — even while
     * the user grabs the disc.  The ENCODER is the only step authority:
     * steps fire in looper_update_notches when the notch actually moves.
     *
     * Swing goes by the disc's step, not the pulse's: a nudge moves the disc
     * against Board C's count, and the wrong 16ths would come late. */
    uint8_t waiting = s_swing_waiting;
    if (waiting < UINT8_MAX) s_swing_waiting = (uint8_t)(waiting + 1);
    uint8_t  next = looper_swing_next_step(s_cur_step, waiting, LOOPER_STEPS);
    uint32_t late = looper_swing_delay_us(next, looper_get_bpm(), s_swing);
    s_swing_pulse_step = step;
    if (late == 0 || !s_swing_timer ||
        esp_timer_start_once(s_swing_timer, late) != ESP_OK) {
        push_disc(step);
    }

    sequencer_request_refresh();
}

