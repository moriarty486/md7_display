/*
 * mode_sfx.c — Sound FX browser (global AUX2 overlay)
 *
 * M0 free-spin scrolls through all 258 patches.
 * AUX2 toggles in/out.  Selection persisted to NVS.
 */
#include "mode_sfx.h"
#include "core/synthesizer_app.h"
#include "core/patch_names.h"
#include "md7_protocol.h"
#include "comm/motor_comm.h"
#include "comm/sound_comm.h"
#include "modes/mode_beat_sampler.h"
#include "modes/mode_freeplay.h"
#include "state/synth_state.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "ui/ui_sfx.h"
#include "nvs_flash.h"
#include "nvs.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static const char *TAG = "SFX";

extern synth_state_t s_synth_state;

#define SFX_NVS_NAMESPACE  "synth"
#define SFX_NVS_KEY        "sound_fx"

static bool    s_active = false;
static bool    s_apply = true;   /* false = passive: no patch sends, no persist */
static bool    s_tune_active = false;
static uint16_t s_fx_id = 0;
/* Browsable slot range.  The B&S FX loader restricts M0 to the user
 * slots (258..359 — factory patches can't be changed from there).
 * Reset to the full range by every sfx_mode_enter(). */
static uint16_t s_range_min = 0;
static uint16_t s_range_max = SFX_NUM_SLOTS - 1;
static uint16_t s_last_fx = 0xFFFF;    /* last displayed FX */

/* M0 is a 12-detent click knob and each click steps exactly one slot, so the
 * browse position is the accumulated click count — not the absolute angle
 * (which would only give 12 reachable positions per turn). */
static bool    s_notch_valid = false;
static uint8_t s_notch_last  = 0;   /* accepted M0 detent index, 0..35 */

/* Entering the browser (or jumping the disc) makes the motor settle onto a
 * detent, and every detent it crosses on the way would count as a click.
 * Browsing therefore waits for the disc to rest, then baselines the notch. */
static bool    s_baseline_pending = true;
static float   s_baseline_last_angle = 0.0f;
static uint8_t s_baseline_stable = 0;

static void sfx_baseline_arm(void)
{
    s_baseline_pending = true;
    s_baseline_stable  = 0;
}

/* Steps since the last call.
 *
 * A hysteretic detent index derived from the knob angle: it advances only
 * once the angle is `hys` detents past the index, which is >90x the disc's
 * static dither, so vibration can never produce a phantom step.  A full turn
 * is always exactly SFX_M0_CLICK_DETENTS steps.
 */
static int sfx_track(float deg)
{
    const int   detents = SFX_M0_CLICK_DETENTS;
    const float step    = 360.0f / (float)detents;
    const float hys     = 0.55f;

    float rel = deg / step - (float)s_notch_last;
    if (rel >  (float)detents * 0.5f) rel -= (float)detents;
    if (rel < -(float)detents * 0.5f) rel += (float)detents;

    int steps = 0;
    while (rel >  hys) { steps++; rel -= 1.0f; }
    while (rel < -hys) { steps--; rel += 1.0f; }

    if (steps != 0) {
        int n = (int)s_notch_last + steps;
        n %= detents;
        if (n < 0) n += detents;
        s_notch_last = (uint8_t)n;
    }
    return steps;
}

/* ── M1 octave knob (Sound FX patch browser) ────────
 *  Five detents using the same angle convention as Free Play's M0
 *  octave knob: 0° = 0, +72° = +1, +144° = +2, 216° = -2, 288° = -1. */
#define SFX_OCT_DETENTS      5
#define SFX_OCT_STEP_CD      7200u
#define SFX_OCT_SNAP_MS      800
#define SFX_OCT_DEBOUNCE_MS  60
static bool    s_oct_active = false;
static bool    s_oct_snap_pending = false;
static int64_t s_oct_snap_until_ms = 0;
static uint8_t s_oct_last_notch = 0xFF;
static uint8_t s_oct_candidate_notch = 0xFF;
static int64_t s_oct_candidate_since_ms = 0;

static int8_t sfx_oct_clamp(int8_t oct)
{
    if (oct < -2) return -2;
    if (oct > 2) return 2;
    return oct;
}

static uint8_t sfx_oct_notch_for(int8_t oct)
{
    oct = sfx_oct_clamp(oct);
    return (uint8_t)(oct < 0 ? oct + SFX_OCT_DETENTS : oct);
}

static int8_t sfx_oct_from_notch(uint8_t notch)
{
    notch %= SFX_OCT_DETENTS;
    return (notch <= 2) ? (int8_t)notch
                        : (int8_t)((int)notch - SFX_OCT_DETENTS);
}

static void sfx_oct_hint_update(void)
{
    if (!s_apply || synthesizer_app_get_mode() == SYNTH_MODE_BEAT_SAMPLER)
        return;
    char hint[48];
    int8_t oct = sfx_oct_clamp(s_synth_state.current_octave);
    if (oct == 0)
        snprintf(hint, sizeof(hint), "M0 select  M1 oct 0  AUX2 exit");
    else
        snprintf(hint, sizeof(hint), "M0 select  M1 oct %+d  AUX2 exit",
                 (int)oct);
    sfx_page_set_hint(hint);
}

static void sfx_oct_arm(void)
{
    int8_t oct = sfx_oct_clamp(s_synth_state.current_octave);
    uint8_t notch = sfx_oct_notch_for(oct);
    uint16_t target_cd = (uint16_t)(notch * SFX_OCT_STEP_CD);
    float m1_deg = 0.0f;
    motor_comm_get_angle_f(1, &m1_deg);
    float target_deg = (float)notch * (360.0f / (float)SFX_OCT_DETENTS);
    float diff = fabsf(m1_deg - target_deg);
    if (diff > 180.0f) diff = 360.0f - diff;

    s_oct_active = true;
    s_oct_last_notch = notch;
    s_oct_candidate_notch = 0xFF;
    s_oct_snap_pending = true;
    s_oct_snap_until_ms = esp_timer_get_time() / 1000 +
                          ((diff < 6.0f) ? 250 : SFX_OCT_SNAP_MS);

    motor_comm_set_mode(1, MOTOR_MODE_DETENT);
    motor_comm_set_detents(1, SFX_OCT_DETENTS);
    motor_comm_set_angle(1, target_cd);
    ESP_LOGI(TAG, "OCT: M1 knob armed (%+d, notch %u)",
             (int)oct, (unsigned)notch);
}

static void sfx_oct_poll(uint8_t m1_notch)
{
    if (!s_oct_active) return;
    int64_t now_ms = esp_timer_get_time() / 1000;
    if (s_oct_snap_pending) {
        if (now_ms < s_oct_snap_until_ms) return;
        s_oct_snap_pending = false;
        s_oct_candidate_notch = 0xFF;
        /* Release the snap hold so the knob turns freely at the detent. */
        motor_comm_set_mode(1, MOTOR_MODE_DETENT);
        motor_comm_set_detents(1, SFX_OCT_DETENTS);
        return;
    }
    if (m1_notch >= SFX_OCT_DETENTS) m1_notch %= SFX_OCT_DETENTS;
    if (m1_notch == s_oct_last_notch) {
        s_oct_candidate_notch = 0xFF;
        return;
    }
    /* Debounce: a fast spin/overshoot crosses neighbouring detents
     * briefly, so only commit an octave once the notch stays put. */
    if (m1_notch != s_oct_candidate_notch) {
        s_oct_candidate_notch = m1_notch;
        s_oct_candidate_since_ms = now_ms;
        return;
    }
    if ((now_ms - s_oct_candidate_since_ms) < SFX_OCT_DEBOUNCE_MS) return;
    s_oct_candidate_notch = 0xFF;
    s_oct_last_notch = m1_notch;
    int8_t oct = sfx_oct_clamp(sfx_oct_from_notch(m1_notch));
    if (oct == s_synth_state.current_octave) {
        sfx_oct_hint_update();
        return;
    }
    s_synth_state.current_octave = oct;
    ESP_LOGI(TAG, "OCT: M1 → %+d", (int)oct);
    sfx_oct_hint_update();
}

/* ═══════════════════════════════════════════════════
 *  Public API
 * ═══════════════════════════════════════════════════ */

bool sfx_mode_is_active(void)
{
    return s_active;
}

void sfx_mode_restore_motor_state(void)
{
    motor_comm_set_mode(0, MOTOR_MODE_FINE_DETENT);
    motor_comm_set_detents(0, SFX_M0_CLICK_DETENTS);
    sfx_baseline_arm();      /* re-baseline once the disc has re-settled */
    if (s_oct_active && !s_tune_active) {
        sfx_oct_arm();
        sfx_oct_hint_update();
    }
}

uint16_t sfx_get_current_fx(void)
{
    return s_fx_id;
}

const char *sfx_get_patch_name(uint16_t fx_id)
{
    if (fx_id < SFX_NUM_FX) return s_patch_names[fx_id];
    /* User slots (258..359): the name cache synced from Board C's
     * load_info.json — the SD manifest is the single source of truth. */
    const char *nm = beat_sampler_slot_name_ro(fx_id);
    return nm[0] ? nm : "- reserved -";
}

void sfx_mode_enter(void)
{
    s_apply = true;
    s_active = true;
    s_range_min = 0;                    /* default: browse everything */
    s_range_max = SFX_NUM_SLOTS - 1;

    /* Baseline once the disc has settled on its detent — entering the
     * browser must never change the selection by itself. */
    sfx_baseline_arm();
    s_last_fx = s_fx_id;  /* prevent spurious update on re-entry */

    /* M0: 36 detents, one slot per click (see SFX_M0_CLICK_DETENTS).
     * FINE_DETENT keeps the soft click model at this spacing — the stiff
     * spring law hunts (visible wobble) at 10° cells.  Slots 258..359 are
     * the user WAV slots. */
    motor_comm_set_mode(0, MOTOR_MODE_FINE_DETENT);
    motor_comm_set_detents(0, SFX_M0_CLICK_DETENTS);

    /* Beat & Sampler keeps its own octave knob on the passive loader /
     * picker views; the patch browser adds M1 as an octave selector. */
    if (synthesizer_app_get_mode() == SYNTH_MODE_BEAT_SAMPLER) {
        s_oct_active = false;
        s_oct_snap_pending = false;
    } else {
        sfx_oct_arm();
        sfx_oct_hint_update();
    }

    ESP_LOGI(TAG, "SFX browser entered (fx=%d: %s)", s_fx_id,
             sfx_get_patch_name(s_fx_id));
}

void sfx_mode_enter_passive(void)
{
    sfx_mode_enter();
    s_apply = false;   /* set after: enter() resets it to true */
    ESP_LOGI(TAG, "SFX browser entered (passive — selection only)");
}

void sfx_mode_set_slot_range(uint16_t min_slot, uint16_t max_slot)
{
    if (min_slot > max_slot || max_slot >= SFX_NUM_SLOTS) return;
    s_range_min = min_slot;
    s_range_max = max_slot;
    if (s_fx_id < s_range_min)      s_fx_id = s_range_min;
    else if (s_fx_id > s_range_max) s_fx_id = s_range_max;
}

void sfx_mode_get_slot_range(uint16_t *min_slot, uint16_t *max_slot)
{
    if (min_slot) *min_slot = s_range_min;
    if (max_slot) *max_slot = s_range_max;
}

void sfx_set_current_fx(uint16_t slot)
{
    if (slot < SFX_NUM_SLOTS) s_fx_id = slot;
}

void sfx_mode_set_fx(uint16_t slot)
{
    if (slot >= SFX_NUM_SLOTS) return;
    /* Keep jumps inside the active browse range */
    if (slot < s_range_min)      slot = s_range_min;
    else if (slot > s_range_max) slot = s_range_max;
    s_fx_id = slot;
    /* Detents crossed by the jump itself must not count as clicks. */
    sfx_baseline_arm();
    if (s_apply && slot < SFX_NUM_FX) {
        sound_comm_set_sound_fx(slot);
    }
}

/* ── Pitch tune view (freeplay SFX page, user slots 258..359) ─────
 *  M1 = 101-detent absolute knob: SEMI ≈ 2 detents per semitone
 *  (-24..+24), FINE = 2 cents per detent (-100..+100c).  AUX3 switches
 *  the parameter, AUX1 saves (CMD_SLOT_PITCH_SET → load_info.json),
 *  AUX2 backs out.  The value is per SLOT — the Beat & Sampler kit keys
 *  play the same tune (single source of truth). */
#define TUNE_SETTLE_MS 800
static uint16_t s_tune_slot = 0;
static int8_t   s_tune_semi = 0;
static int8_t   s_tune_cents = 0;
static bool     s_tune_fine = false;        /* false = SEMI, true = FINE */
static bool     s_tune_have_values = false; /* slot info landed */
static bool     s_tune_user_moved = false;  /* don't clobber with fetch */
static int64_t  s_tune_settle_until = 0;

/* Debounced user-slot preview (freeplay): browsing onto #258-359 arms
 * the sample after the disc rests, so scrolling doesn't hammer the SD.
 * 0xFFFF = nothing pending. */
static uint16_t s_slot_preview_pending = 0xFFFF;
static int64_t  s_slot_preview_us = 0;
#define SFX_PREVIEW_SETTLE_US 300000   /* arm a rested user slot after 300 ms */

bool sfx_tune_is_active(void)
{
    return s_tune_active;
}

static uint16_t tune_value_angle(void)
{
    if (!s_tune_fine) {
        return (uint16_t)((uint32_t)(s_tune_semi + 24) * 2 * 35600 / 100);
    }
    return (uint16_t)((uint32_t)(s_tune_cents + 100) * 35600 / 200);
}

static void tune_arm_m1(void)
{
    motor_comm_set_mode(1, MOTOR_MODE_DETENT);
    motor_comm_set_detents(1, 101);
    motor_comm_set_angle(1, tune_value_angle());
    s_tune_settle_until = esp_timer_get_time() / 1000 + TUNE_SETTLE_MS;
    uint8_t a, b;                      /* drain in-flight notch frames */
    while (motor_comm_poll_notches(&a, &b)) { }
}

static void tune_render(void)
{
    char hint[24];
    snprintf(hint, sizeof(hint), "AUX3 = %s", s_tune_fine ? "SEMI" : "FINE");
    sfx_page_set_actions("AUX1 = SAVE", hint, "AUX2 = BACK");
    sfx_page_set_tune(s_tune_slot, beat_sampler_slot_name_ro(s_tune_slot),
                      s_tune_semi, s_tune_cents, s_tune_fine,
                      s_tune_have_values);
}

void sfx_tune_handle_aux3(void)
{
    if (!s_tune_active) {
        if (s_fx_id < SFX_NUM_FX) {
            ESP_LOGW(TAG, "TUNE: factory patches have no pitch tune");
            return;
        }
        s_tune_slot = s_fx_id;
        s_tune_semi = 0;
        s_tune_cents = 0;
        s_tune_fine = false;
        s_tune_have_values = false;
        s_tune_user_moved = false;
        s_tune_active = true;
        s_oct_snap_pending = false;
        sound_comm_slot_info_req(s_tune_slot);   /* fetch stored tune */
        sfx_page_set_view(SFX_VIEW_TUNE, "PITCH TUNE",
                          "M1 = ADJUST  AUX3 = SEMI/FINE");
        tune_arm_m1();
        tune_render();
        ESP_LOGI(TAG, "TUNE open slot %u (%s)", (unsigned)s_tune_slot,
                 beat_sampler_slot_name_ro(s_tune_slot));
        return;
    }
    s_tune_fine = !s_tune_fine;
    tune_arm_m1();
    tune_render();
}

void sfx_tune_handle_aux1(void)
{
    if (!s_tune_active) return;
    sound_comm_slot_pitch_set(s_tune_slot, s_tune_semi, s_tune_cents);
    ESP_LOGI(TAG, "TUNE save slot %u: %+d semi %+d cents",
             (unsigned)s_tune_slot, (int)s_tune_semi, (int)s_tune_cents);
}

void sfx_tune_handle_aux2(void)
{
    if (!s_tune_active) return;
    s_tune_active = false;
    sfx_page_set_view(SFX_VIEW_PATCH, "Sound FX", "M0 select  AUX2 exit");
    sfx_page_set_actions(NULL, NULL, NULL);
    /* Return to the patch browser's own M0/M1 layout (not the owner mode's
     * table — the SFX overlay is still active). */
    motor_comm_set_mode(0, MOTOR_MODE_FINE_DETENT);
    motor_comm_set_detents(0, SFX_M0_CLICK_DETENTS);
    sfx_baseline_arm();      /* browsing resumes from the resting detent */
    if (s_oct_active) {
        sfx_oct_arm();
        sfx_oct_hint_update();
    }
    sfx_page_update(s_fx_id, sfx_get_patch_name(s_fx_id));
}

static void sfx_tune_poll(void)
{
    /* Fetch the stored tune once the slot info lands (unless the user
     * already turned the knob). */
    if (!s_tune_have_values) {
        sound_comm_slot_info_t si;
        if (sound_comm_poll_slot_info(&si) && si.slot == s_tune_slot) {
            s_tune_have_values = si.ok;
            if (si.ok && !s_tune_user_moved) {
                s_tune_semi = si.pitch_semi;
                s_tune_cents = si.pitch_cents;
                motor_comm_set_angle(1, tune_value_angle());
                s_tune_settle_until =
                    esp_timer_get_time() / 1000 + TUNE_SETTLE_MS;
            }
            tune_render();
        }
    }
    /* Save ack from Board C */
    uint16_t ack_slot;
    bool ack_ok;
    if (sound_comm_poll_slot_pitch_ack(&ack_slot, &ack_ok)) {
        ESP_LOGI(TAG, "TUNE save ack slot %u: %s", (unsigned)ack_slot,
                 ack_ok ? "ok" : "FAILED");
    }
    /* M1 knob (101 detents → notch 0..100) */
    uint8_t m0n, m1n;
    if (motor_comm_poll_notches(&m0n, &m1n)) {
        (void)m0n;
        if (esp_timer_get_time() / 1000 < s_tune_settle_until) {
            return;                 /* disc self-moving after a snap */
        }
        if (!s_tune_fine) {
            int8_t v = (int8_t)(((int)m1n * 48 + 50) / 100 - 24);
            if (v != s_tune_semi) {
                s_tune_semi = v;
                s_tune_user_moved = true;
                tune_render();
            }
        } else {
            int8_t v = (int8_t)((int)m1n * 2 - 100);
            if (v != s_tune_cents) {
                s_tune_cents = v;
                s_tune_user_moved = true;
                tune_render();
            }
        }
    }
}

void sfx_mode_exit(void)
{
    s_active = false;
    s_tune_active = false;
    s_oct_active = false;
    s_oct_snap_pending = false;
    s_oct_last_notch = 0xFF;
    s_oct_candidate_notch = 0xFF;
    s_slot_preview_pending = 0xFFFF;

    /* Restore motor — caller handles mode-specific motor setup */
    ESP_LOGI(TAG, "SFX browser exit (fx=%d: %s)", s_fx_id,
             sfx_get_patch_name(s_fx_id));

    if (s_apply) {
        /* Apply selected FX to Board C.  Factory patches only: user slots
         * (258..359) are owned by the freeplay sampler path — sending the
         * slot number would make Board C clamp it to patch 0 (Juno #0). */
        if (s_fx_id < SFX_NUM_FX) sound_comm_set_sound_fx(s_fx_id);
        /* Persist */
        sfx_save_to_nvs();
    } else {
        ESP_LOGI(TAG, "SFX browser exit (passive — no apply/persist)");
    }
    s_apply = true;
}

void sfx_mode_poll(void)
{
    if (!s_active) return;

    /* Slot-name sync runs in the app's octave poll for every non-B&S
     * mode — it must also work before this browser is opened (the
     * freeplay chip can show a restored user slot right after boot). */

    /* Freeplay user-slot arming must complete while the browser is open:
     * freeplay_update (which normally polls the bank-load ack) is
     * suspended during SFX — poll it here, also while the tune view is
     * up (a preview armed just before AUX3 may still be in flight). */
    if (synthesizer_app_get_mode() == SYNTH_MODE_FREE_PLAY) {
        freeplay_sample_poll();
    }

    /* Pitch-tune view owns the knob while open */
    if (s_tune_active) {
        sfx_tune_poll();
        return;
    }

    int clicks = 0;
    float knob_deg = 0.0f;
    uint8_t notch = 0, m1_notch = 0;
    motor_comm_get_angle_f(0, &knob_deg);
    bool have_notch = motor_comm_poll_notches(&notch, &m1_notch);
    if (s_oct_active && have_notch) sfx_oct_poll(m1_notch);

    /* Wait for the disc to rest, then baseline the detent index on the
     * nearest detent.  Steps are only counted from that point on (see
     * sfx_baseline_arm). */
    if (s_baseline_pending) {
        /* Only arm on fresh motor telemetry: before the first status frame
         * knob_deg reads 0, and arming there would count the whole distance
         * to the disc's real position as clicks when the data arrives. */
        if (have_notch && fabsf(knob_deg - s_baseline_last_angle) < 0.25f) {
            if (++s_baseline_stable >= 4) {
                int q = (int)lroundf(knob_deg / (360.0f / (float)SFX_M0_CLICK_DETENTS))
                        % SFX_M0_CLICK_DETENTS;
                if (q < 0) q += SFX_M0_CLICK_DETENTS;
                s_notch_last = (uint8_t)q;   /* settled: index = nearest detent */
                s_baseline_pending = false;
            }
        } else if (have_notch) {
            s_baseline_stable = 0;
            s_baseline_last_angle = knob_deg;
        }
    } else if (have_notch) {
        clicks = sfx_track(knob_deg);
    }

    if (clicks != 0) {
        int32_t slot32 = (int32_t)s_fx_id + clicks;
        if (slot32 < (int32_t)s_range_min) slot32 = s_range_min;
        if (slot32 > (int32_t)s_range_max) slot32 = s_range_max;
        uint16_t slot = (uint16_t)slot32;
        ESP_LOGI(TAG, "SFX: M0 %+d click(s) → slot %u", clicks, (unsigned)slot);
        if (slot != s_fx_id) {
            s_fx_id = slot;
            if (s_apply) {
                if (synthesizer_app_get_mode() == SYNTH_MODE_FREE_PLAY) {
                    if (slot < SFX_NUM_FX) {
                        /* Factory patch — switched to Board C instantly
                         * (also disarms the sampler when browsing back
                         * out of the user-slot zone). */
                        s_slot_preview_pending = 0xFFFF;
                        freeplay_set_patch(slot);
                    } else {
                        /* User slot — arm the sample once the disc rests
                         * (SD load + sampler setup is not scroll-speed). */
                        s_slot_preview_pending = slot;
                        s_slot_preview_us = esp_timer_get_time();
                        ESP_LOGI(TAG, "Slot %u — user sample (arming on settle)",
                                 (unsigned)slot);
                    }
                } else if (slot < SFX_NUM_FX) {
                    sound_comm_set_sound_fx(slot);
                } else {
                    ESP_LOGI(TAG, "Slot %u reserved — no sound", (unsigned)slot);
                }
            }
        }
    }

    /* Debounced user-slot preview: fires once the disc has RESTED on the
     * slot.  Must also run when the slot did NOT change — "no change for
     * SFX_PREVIEW_SETTLE_US" is precisely the rest test (sitting after
     * the no-change return made this dead code before). */
    if (s_slot_preview_pending != 0xFFFF &&
        esp_timer_get_time() - s_slot_preview_us > SFX_PREVIEW_SETTLE_US) {
        uint16_t pv = s_slot_preview_pending;
        s_slot_preview_pending = 0xFFFF;
        if (synthesizer_app_get_mode() == SYNTH_MODE_FREE_PLAY) {
            freeplay_set_patch(pv);
            ESP_LOGI(TAG, "SFX: preview slot %u", (unsigned)pv);
        }
    }

}

/* ═══════════════════════════════════════════════════
 *  NVS persistence
 * ═══════════════════════════════════════════════════ */

void sfx_load_from_nvs(void)
{
    nvs_handle_t h;
    if (nvs_open(SFX_NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        uint16_t val = 0;
        if (nvs_get_u16(h, SFX_NVS_KEY, &val) == ESP_OK && val < SFX_NUM_SLOTS) {
            s_fx_id = val;
            ESP_LOGI(TAG, "NVS: restored sound_fx=%d", s_fx_id);
        }
        nvs_close(h);
    }
}

void sfx_save_to_nvs(void)
{
    nvs_handle_t h;
    if (nvs_open(SFX_NVS_NAMESPACE, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u16(h, SFX_NVS_KEY, s_fx_id);
        nvs_commit(h);
        nvs_close(h);
        ESP_LOGI(TAG, "NVS: saved sound_fx=%d", s_fx_id);
    }
}
