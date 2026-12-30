/*
 * mode_beat_sampler.c — Beat & Sampler mode (13-key kit · FX loader)
 *
 * Slot ↔ bank model (decoupled):
 *   SLOTS (258..359) are pure FILE RECORDS kept on Board C's SD card —
 *   a slot can hold a WAV without consuming any playback resource.
 *   BANKS (Board C WAV banks 2..14) are playback resources allocated
 *   lazily by Board A when a key is assigned to a slot (CMD_SD_LOAD),
 *   and freed again when no key references the slot.
 *
 * Flow (matches the Figma loader mocks):
 *   KIT page   AUX1 = ASSIGN SLOT → picker (browse slots, assign / clear)
 *              AUX2 = FX LOADER (browse user slots 258–359)
 *   LOADER     AUX1 = LOAD FILE → SD picker → WAV file record saved to
 *              that slot (CMD_SLOT_SET; no bank is opened)
 *              AUX2 = close  ·  HOLD AUX1 = TRIM
 *   Keys play the kit: key k → its assigned slot's WAV bank.
 */
#include "esp_attr.h"
#include "mode_beat_sampler.h"
#include "comm/sound_comm.h"
#include "comm/motor_comm.h"
#include "md7_protocol.h"
#include "core/synthesizer_app.h"
#include "hw/board_led.h"
#include "input/piano_keyboard.h"
#include "modes/mode_sfx.h"
#include "ui/ui_beat_sampler.h"
#include "ui/ui_sd_browser.h"
#include "ui/ui_sfx.h"
#include "ui/ui_mic.h"
#include "ui/ui_trim.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs_flash.h"
#include "nvs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static const char *TAG = "BEAT_SMP";

/* ── Beat & Sampler sub-views (kit page vs SFX page) ── */
typedef enum {
    BS_UI_KIT = 0,   /* 13-key kit page                          */
    BS_UI_LOADER,    /* FX loader (PAGE_SFX, passive sfx_mode)   */
    BS_UI_PICKER,    /* assign-slot picker (PAGE_SFX, passive)   */
    BS_UI_TRIM,      /* Waveform Trim editor (PAGE_TRIM)         */
    BS_UI_MIC,       /* USB mic recorder (PAGE_MIC)              */
} bs_ui_state_t;

/* ═══════════════════════════════════════════════════
 *  Sampler mode state
 * ═══════════════════════════════════════════════════ */
static int8_t   s_sampler_octave = 0;

/* ── SD file picker state (opened from the FX loader) ── */
static bool           s_file_explorer_active = false;   /* picker page shown */
static sd_file_info_t *s_file_entries;  /* SD_RESP_QUEUE_MAX entries, PSRAM */
static int            s_file_count  = 0;                /* dirs + WAVs found  */
static int            s_file_cursor = 0;
static uint8_t        s_browser_slot = 0;               /* slot it loads into */
static bool           s_browser_loading = false;
static bool           s_browser_failed  = false;
static volatile bool  s_browser_busy    = false;        /* enter in progress  */
static char           s_browser_path[96];               /* relative dir; "" = root */
static char           s_browser_load_rel[96 + SD_FILENAME_MAX]; /* path+name of the pending load */
static uint8_t        s_browser_notch_m0 = 0xFF;        /* last M0 notch (echo dedupe) */
static uint8_t        s_browser_notch_m1 = 0xFF;        /* last M1 notch (echo dedupe) */

/* ── Kit / slot state ──
 * SLOTS are file records (name + trim, stored on Board C's SD card);
 * BANKS are playback resources on Board C (2..14; banks 0/1 are the DJ
 * decks).  A slot is loadable at any time (CMD_SLOT_SET probes the file
 * header only); a bank is allocated lazily here when a key is assigned
 * to a slot, and freed when no key references it. */
#define BS_SD_BANK_FIRST  2           /* kit WAV bank pool on Board C   */
#define BS_SD_BANK_LAST   14          /* (0/1 = DJ decks, 15 spare)     */
#define BS_SLOT_COUNT     (SFX_NUM_SLOTS - SFX_NUM_FX)  /* 102 slots   */
#define BS_NVS_NAMESPACE  "synth"
#define BS_NVS_KEY_V1     "kit13"     /* legacy: slots only             */
#define BS_NVS_KEY_V2     "kit13b"    /* v2: slots + per-key names      */
#define BS_NVS_KEY_V3     "kit13c"    /* v3: 13 user slots + names      */
#define BS_NVS_KEY_V4     "kit13d"    /* v4: slot map + 102 slot names (migration only) */
#define BS_NVS_KEY        "kit13e"    /* v5: slot map ONLY — names sync from load_info.json */
static uint16_t s_key_slot[BS_KEY_COUNT];
EXT_RAM_BSS_ATTR static char s_slot_name[BS_SLOT_COUNT][64]; /* RAM cache; Board C syncs it */
static uint8_t  s_slot_bank[BS_SLOT_COUNT];     /* Board C bank per slot, 0xFF = none */
static bool     s_slot_bank_ok[BS_SLOT_COUNT];  /* bank load confirmed by Board C   */
static uint8_t  s_slot_bank_fails[BS_SLOT_COUNT]; /* failed load attempts per slot  */
/* Reference count of slots other pages keep loaded (the Drum Looper's
 * voices).  A referenced slot's bank survives bs_banks_prune(). */
static uint8_t  s_slot_hold[BS_SLOT_COUNT];
static bool     s_c_last_alive = false;         /* Board C heartbeat edge */
/* Slot-name sync watchdog: keep re-requesting the list until it lands —
 * a cold boot can catch Board C before it parsed load_info.json. */
static bool     s_names_synced = false;
static uint8_t  s_sl_retries   = 0;
static int64_t  s_sl_retry_us  = 0;
/* Key→slot kit fetched from the SD manifest since this entry. */
static bool     s_kit_received = false;
/* One-time legacy migration: NVS map pushed to the SD, then retired. */
static bool     s_nvs_migrated = false;
static uint8_t  s_cursor     = 0;    /* key 0..12 (0 = C4)           */
static bool     s_ui_dirty   = true;
static bs_ui_state_t s_bs_ui = BS_UI_KIT;
static uint8_t  s_picker_key = 0;    /* key the assign picker serves */
static uint16_t s_picker_last_fx = 0xFFFF;  /* audition-map sync    */

/* ── Slot info cache (kit format line + trim editor) ── */
static sound_comm_slot_info_t s_slot_info;
static bool     s_slot_info_valid = false;
static uint16_t s_info_req_slot   = 0xFFFF;

/* ── Loader AUX1 press/hold resolution (hold = Waveform Trim) ── */
static bool     s_aux1_armed    = false;
static int64_t  s_aux1_press_ms = 0;
extern bool     s_btn_aux1_pressed;   /* Board A AUX1 GPIO state (app) */

/* ── Waveform Trim editor ── */
#define TRIM_MIN_GAP_FRAMES 64
static bool     s_trim_active  = false;
static uint16_t s_trim_slot    = 0;
static const char *s_trim_name = "";
static float    s_trim_start_f = 0, s_trim_end_f = 0;
static float    s_trim_view0 = 0, s_trim_view1 = 1;
static uint8_t  s_trim_zoom   = 1;      /* 1, 2, 4, 8 */
static uint8_t  s_trim_cursor = 0;      /* 0 = start, 1 = end (last moved) */
static int64_t  s_trim_settle_until = 0;
static float    s_trim_m0_last = 0, s_trim_m1_last = 0;
static bool     s_trim_m0_valid = false, s_trim_m1_valid = false;
static bool     s_trim_info_ok = false;
static bool     s_trim_info_failed = false;
static bool     s_trim_wave_drawn = false;
static bool     s_trim_saving = false;
static bool     s_trim_save_failed = false;
static uint32_t s_trim_rate = 0, s_trim_frames = 0;
static int64_t  s_trim_last_ui_us = 0;
static bool     s_trim_moved_since_render = false;

/* ── USB mic recorder page (PAGE_MIC — loader AUX3) ── */
static uint16_t s_mic_slot = 0;
static uint8_t  s_mic_state = MIC_ST_IDLE;
static bool     s_mic_handled = false;      /* saved take processed   */
static bool     s_mic_wait_ack = false;     /* slot-set ack pending   */
static int64_t  s_mic_ack_deadline = 0;
static int64_t  s_mic_next_poll_us = 0;
static uint8_t  s_mic_vol_last = 0xFF;      /* M1 = input gain knob   */
static int64_t  s_mic_vol_settle_until = 0; /* ignore frames mid-snap */

/* Persisted kit · v5: ONLY the key→slot map (26 B).  Slot NAMES are not
 * stored here any more — Board C's load_info.json is the single source
 * of truth and A re-syncs its RAM cache on every connect (slot list). */
typedef struct {
    uint16_t slot[BS_KEY_COUNT];
} bs_kit_blob_t;

/* v4 layout — map + 102 slot names (migration read only) */
typedef struct {
    uint16_t slot[BS_KEY_COUNT];
    char     slot_name[BS_SLOT_COUNT][21];
} bs_kit_blob_v4_t;

/* v2/v3 layout — 13 names, indexed by the old 258..270 slot window */
typedef struct {
    uint16_t slot[BS_KEY_COUNT];
    char     slot_name[BS_KEY_COUNT][21];
} bs_kit_blob_v3_t;

static const char *s_key_names[BS_KEY_COUNT] = {
    "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B", "C-HIGH"
};

/* ═══════════════════════════════════════════════════
 *  Kit persistence + page refresh
 * ═══════════════════════════════════════════════════ */

/* ── NVS retirement ──
 * The kit now lives in Board C's SD manifest (load_info.json) — the SD
 * card is the single source of truth for the whole Beat & Sampler state.
 * NVS is only read ONCE to migrate a pre-split map, then erased. */
static bool bs_nvs_read_map(uint16_t out[BS_KEY_COUNT])
{
    nvs_handle_t h;
    if (nvs_open(BS_NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) return false;

    bool found = false;
    bs_kit_blob_t v5;
    size_t sz = sizeof(v5);
    if (nvs_get_blob(h, BS_NVS_KEY, &v5, &sz) == ESP_OK && sz == sizeof(v5)) {
        memcpy(out, v5.slot, sizeof(v5.slot));
        found = true;
    } else {
        bs_kit_blob_v4_t *v4 = malloc(sizeof(*v4));
        size_t s4 = v4 ? sizeof(*v4) : 0;
        if (v4 && nvs_get_blob(h, BS_NVS_KEY_V4, v4, &s4) == ESP_OK &&
            s4 == sizeof(*v4)) {
            memcpy(out, v4->slot, sizeof(v4->slot));
            found = true;
        } else {
            bs_kit_blob_v3_t v3;
            size_t s3 = sizeof(v3);
            if (nvs_get_blob(h, BS_NVS_KEY_V3, &v3, &s3) == ESP_OK &&
                s3 == sizeof(v3)) {
                memcpy(out, v3.slot, sizeof(v3.slot));
                found = true;
            } else {
                s3 = sizeof(v3);
                if (nvs_get_blob(h, BS_NVS_KEY_V2, &v3, &s3) == ESP_OK &&
                    s3 == sizeof(v3)) {
                    memcpy(out, v3.slot, sizeof(v3.slot));
                    found = true;
                } else {
                    size_t s1 = sizeof(s_key_slot);
                    if (nvs_get_blob(h, BS_NVS_KEY_V1, out, &s1) == ESP_OK &&
                        s1 == sizeof(s_key_slot)) {
                        found = true;
                    }
                }
            }
        }
        free(v4);
    }
    nvs_close(h);
    return found;
}

static void bs_nvs_erase_map(void)
{
    nvs_handle_t h;
    if (nvs_open(BS_NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) return;
    bool any = false;
    any |= (nvs_erase_key(h, BS_NVS_KEY) == ESP_OK);
    any |= (nvs_erase_key(h, BS_NVS_KEY_V4) == ESP_OK);
    any |= (nvs_erase_key(h, BS_NVS_KEY_V3) == ESP_OK);
    any |= (nvs_erase_key(h, BS_NVS_KEY_V2) == ESP_OK);
    any |= (nvs_erase_key(h, BS_NVS_KEY_V1) == ESP_OK);
    if (any) {
        nvs_commit(h);
        ESP_LOGI(TAG, "NVS kit keys retired (SD manifest owns the kit now)");
    }
    nvs_close(h);
}

/* ── Slot / bank helpers ── */

/* Is this one of the user slots (258..359)? */
static bool bs_slot_is_user(uint16_t slot)
{
    return slot >= SFX_NUM_FX && slot < SFX_NUM_SLOTS;
}

bool beat_sampler_slot_is_user(uint16_t slot)
{
    return bs_slot_is_user(slot);
}

/* Forget all bank allocations (used when Board C reboots or on entry). */
static void bs_banks_reset(void)
{
    for (int i = 0; i < BS_SLOT_COUNT; i++) {
        s_slot_bank[i] = 0xFF;
        s_slot_bank_ok[i] = false;
        s_slot_bank_fails[i] = 0;
    }
}

/* First bank in the kit pool not owned by any slot (0xFF = pool full). */
static uint8_t bs_bank_find_free(void)
{
    for (uint8_t b = BS_SD_BANK_FIRST; b <= BS_SD_BANK_LAST; b++) {
        bool used = false;
        for (int i = 0; i < BS_SLOT_COUNT; i++) {
            if (s_slot_bank[i] == b) { used = true; break; }
        }
        if (!used) return b;
    }
    return 0xFF;
}

/* Free banks that no key references any more. */
static void bs_banks_prune(void)
{
    for (int idx = 0; idx < BS_SLOT_COUNT; idx++) {
        if (s_slot_bank[idx] == 0xFF) continue;
        uint16_t slot = (uint16_t)(SFX_NUM_FX + idx);
        bool referenced = s_slot_hold[idx] > 0;
        for (int k = 0; k < BS_KEY_COUNT && !referenced; k++) {
            if (s_key_slot[k] == slot) { referenced = true; break; }
        }
        if (!referenced) {
            ESP_LOGI(TAG, "prune: unload bank %u (slot %u unused)",
                     (unsigned)s_slot_bank[idx], (unsigned)slot);
            sound_comm_sd_unload(s_slot_bank[idx]);
            s_slot_bank[idx] = 0xFF;
        }
    }
}

/* Make sure a slot's WAV is loaded into a Board C bank (no-op when the
 * slot is empty or already has a bank). */
static void bs_ensure_bank(uint16_t slot)
{
    if (!bs_slot_is_user(slot)) return;
    int idx = slot - SFX_NUM_FX;
    if (s_slot_bank[idx] != 0xFF) return;    /* already loaded         */
    if (!s_slot_name[idx][0]) return;        /* no file record in slot */
    uint8_t bank = bs_bank_find_free();
    if (bank == 0xFF) {
        ESP_LOGW(TAG, "bank pool full — slot %u stays on default bank",
                 (unsigned)slot);
        return;
    }
    s_slot_bank[idx] = bank;
    s_slot_bank_ok[idx] = false;
    ESP_LOGI(TAG, "ensure: load slot %u → bank %u",
             (unsigned)slot, (unsigned)bank);
    /* Board C resolves the FULL file name from load_info.json — the name
     * cache here is display-only (20 chars, may be truncated). */
    sound_comm_slot_bank_load(slot, bank);
}

/* ── Bank sharing with other pages ──────────────
 * The Drum Looper's voices can play user slots too, so it needs a loaded
 * bank per slot without duplicating the pool bookkeeping.  Holding a slot
 * makes bs_banks_prune() treat it as referenced. */

uint8_t beat_sampler_slot_bank_ensure(uint16_t slot)
{
    if (!beat_sampler_slot_is_user(slot)) return 0xFF;
    bs_ensure_bank(slot);
    return s_slot_bank[slot - SFX_NUM_FX];
}

void beat_sampler_slot_hold(uint16_t slot, bool hold)
{
    if (!beat_sampler_slot_is_user(slot)) return;
    int idx = slot - SFX_NUM_FX;
    if (hold) {
        if (s_slot_hold[idx] < 0xFF) s_slot_hold[idx]++;
    } else if (s_slot_hold[idx] > 0) {
        s_slot_hold[idx]--;
    }
}

/* Map the kit table to Board C: per key the assigned slot + its bank.
 * 13 keys → banks 2..14, inside the 16-bank pool (0/1 = DJ decks).
 * Keys without a slot (or whose slot has no bank yet) get 0xFFFF/0xFF
 * (default bank, no trim lookup). */
static void bs_send_kit_map(void)
{
    uint16_t slots[BS_KEY_COUNT];
    uint8_t  banks[BS_KEY_COUNT];
    for (int i = 0; i < BS_KEY_COUNT; i++) {
        uint16_t slot = s_key_slot[i];
        if (bs_slot_is_user(slot) && s_slot_bank[slot - SFX_NUM_FX] != 0xFF) {
            slots[i] = slot;
            banks[i] = s_slot_bank[slot - SFX_NUM_FX];
        } else {
            slots[i] = 0xFFFF;
            banks[i] = 0xFF;
        }
    }
    sound_comm_set_sampler_kit(slots, banks);
}

/* Prune unused banks, (re)load every assigned slot, then publish the
 * kit map — used on mode entry and after a Board C reboot. */
static void bs_resend_assignments(void)
{
    bs_banks_prune();
    for (int i = 0; i < BS_KEY_COUNT; i++) {
        uint16_t slot = s_key_slot[i];
        if (bs_slot_is_user(slot)) bs_ensure_bank(slot);
    }
    bs_send_kit_map();
}

/* ui_sfx hook: user-slot WAV name ("" empty, NULL non-user slot) */
static const char *bs_slot_name_cb(uint16_t slot)
{
    if (!bs_slot_is_user(slot)) return NULL;
    return s_slot_name[slot - SFX_NUM_FX];
}

/* ui_sfx hook: "◀ C4" marker for the slot the picker's key plays */
static const char *bs_slot_marker_cb(uint16_t slot)
{
    static char m[16];
    if (s_bs_ui != BS_UI_PICKER) return NULL;
    uint16_t have = s_key_slot[s_picker_key];
    if (have == BS_SLOT_EMPTY || have != slot) return NULL;
    snprintf(m, sizeof(m), "< %s", s_key_names[s_picker_key]);
    return m;
}

/* Keys = audition: point every key at the highlighted slot's bank while
 * the assign picker browses (the real kit map is re-sent on close).
 * No bank loaded (yet) → keys fall back to the default bank, and the
 * slot is masked so Board C never applies a foreign trim range. */
static void bs_send_audition_map(uint16_t slot)
{
    bool has_bank = bs_slot_is_user(slot) &&
                    s_slot_bank[slot - SFX_NUM_FX] != 0xFF;
    uint16_t slots[BS_KEY_COUNT];
    uint8_t  banks[BS_KEY_COUNT];
    for (int i = 0; i < BS_KEY_COUNT; i++) {
        slots[i] = has_bank ? slot : 0xFFFF;
        banks[i] = has_bank ? s_slot_bank[slot - SFX_NUM_FX] : 0xFF;
    }
    sound_comm_set_sampler_kit(slots, banks);
}

/* Short pad text for a key: ALWAYS the slot number ("#<slot>") — even
 * when the slot has a loaded WAV name; the name stays in the detail
 * line / loader views. */
static const char *bs_key_label(int key, char *numbuf, size_t numlen)
{
    uint16_t slot = s_key_slot[key];
    if (slot == BS_SLOT_EMPTY) return "-";
    snprintf(numbuf, numlen, "#%u", (unsigned)slot);
    return numbuf;
}

/* ── Slot info → kit format line ("44.1k STEREO 0.28s") ── */
static char s_fmt_buf[32];

static const char *bs_fmt_line(void)
{
    uint16_t sel = s_key_slot[s_cursor];
    if (sel == BS_SLOT_EMPTY || !s_slot_info_valid ||
        s_slot_info.slot != sel || !s_slot_info.ok || s_slot_info.rate_hz == 0) {
        return "-";
    }
    uint32_t total = s_slot_info.frames;
    uint32_t start = s_slot_info.trim_start;
    uint32_t end   = s_slot_info.trim_end ? s_slot_info.trim_end : total;
    if (end > total) end = total;
    uint32_t eff = (end > start) ? (end - start) : 0;
    uint32_t ms  = (uint32_t)(((uint64_t)eff * 1000ULL) / s_slot_info.rate_hz);
    snprintf(s_fmt_buf, sizeof(s_fmt_buf), "%.1fk %s %.2fs",
             (double)s_slot_info.rate_hz / 1000.0,
             s_slot_info.channels == 1 ? "MONO" : "STEREO",
             (double)ms / 1000.0);
    return s_fmt_buf;
}

static bool bs_fmt_trimmed(void)
{
    return s_slot_info_valid && s_slot_info.ok &&
           (s_slot_info.trim_start != 0 || s_slot_info.trim_end != 0);
}

/* Ask Board C for a slot's info (cache: no repeat for the same slot). */
static void bs_request_slot_info(uint16_t slot, bool force)
{
    if (!bs_slot_is_user(slot)) return;
    if (force) {
        s_slot_info_valid = false;
        s_info_req_slot = 0xFFFF;
    }
    if (s_info_req_slot == slot) return;                        /* in flight */
    if (s_slot_info_valid && s_slot_info.slot == slot) return;  /* cached */
    s_info_req_slot = slot;
    sound_comm_slot_info_req(slot);
}

void beat_sampler_page_refresh(void)
{
    static char numbuf[BS_KEY_COUNT][16];
    beat_sampler_view_t view;
    for (int i = 0; i < BS_KEY_COUNT; i++) {
        view.slot[i]  = s_key_slot[i];
        view.label[i] = bs_key_label(i, numbuf[i], sizeof(numbuf[i]));
    }
    view.cursor = s_cursor;
    view.octave = s_sampler_octave;
    view.fmt = bs_fmt_line();
    view.fmt_trimmed = bs_fmt_trimmed();

    uint16_t sel = s_key_slot[s_cursor];
    if (sel == BS_SLOT_EMPTY) {
        view.name = "- EMPTY -";
    } else if (bs_slot_is_user(sel)) {
        view.name = s_slot_name[sel - SFX_NUM_FX][0]
                        ? s_slot_name[sel - SFX_NUM_FX] : "NO FILE LOADED";
    } else {
        view.name = sfx_get_patch_name(sel);
    }

    beat_sampler_page_update(&view);
    s_ui_dirty = false;
}

/* ═══════════════════════════════════════════════════
 *  Public API
 * ═══════════════════════════════════════════════════ */

bool beat_sampler_is_file_explorer_active(void)
{
    return s_file_explorer_active;
}

/* ═══════════════════════════════════════════════════
 *  Slot views: FX loader + ASSIGN picker (PAGE_SFX)
 * ═══════════════════════════════════════════════════ */

/* Defined in the SD picker section below */
static void bs_browser_enter(uint16_t slot);

static void bs_loader_enter(void)
{
    s_bs_ui = BS_UI_LOADER;
    sfx_mode_enter_passive();
    /* The loader only browses USER slots — factory patches 1..257 can't
     * be loaded into anyway. */
    sfx_mode_set_slot_range(SFX_NUM_FX, SFX_NUM_SLOTS - 1);
    /* Land on the remembered user slot, else the first user slot */
    uint16_t fx = sfx_get_current_fx();
    sfx_mode_set_fx(bs_slot_is_user(fx) ? fx : SFX_NUM_FX);
    sfx_page_set_view(SFX_VIEW_LOADER, "FX LOADER",
                      "M0 = BROWSE  HOLD AUX1 = TRIM");
    /* The slot name/kind lines are hidden in the loader view (the list rows
     * already show them), and HOLD AUX1 = TRIM lives in the top hint only. */
    sfx_page_set_actions("AUX1 = LOAD FILE", "AUX3 = REC USB MIC",
                         "AUX2 = CLOSE");
    synthesizer_app_show_page(PAGE_SFX);
    sfx_page_update(sfx_get_current_fx(), sfx_get_patch_name(sfx_get_current_fx()));
    ESP_LOGI(TAG, "FX loader open (slot %u)", (unsigned)sfx_get_current_fx());
}

static void bs_picker_enter(void)
{
    s_picker_key = s_cursor;
    s_bs_ui = BS_UI_PICKER;
    sfx_mode_enter_passive();
    /* The picker also browses only the USER slots (258..359) — factory
     * patches 1..257 can't be assigned meaningfully from the kit. */
    sfx_mode_set_slot_range(SFX_NUM_FX, SFX_NUM_SLOTS - 1);

    /* Land on the key's own slot, else the remembered user slot,
     * else the first user slot */
    uint16_t cur = s_key_slot[s_picker_key];
    uint16_t fx  = sfx_get_current_fx();
    uint16_t target = bs_slot_is_user(cur) ? cur
                    : (bs_slot_is_user(fx) ? fx : SFX_NUM_FX);
    sfx_mode_set_fx(target);

    char title[32];
    snprintf(title, sizeof(title), "ASSIGN SLOT -> %s", s_key_names[s_picker_key]);
    sfx_page_set_view(SFX_VIEW_ASSIGN, title, "M0 = BROWSE  KEYS = AUDITION");
    char a1[32];
    snprintf(a1, sizeof(a1), "AUX1 = ASSIGN -> %s", s_key_names[s_picker_key]);
    sfx_page_set_actions(a1, "AUX3 = CLEAR KEY", "AUX2 = BACK");
    synthesizer_app_show_page(PAGE_SFX);

    bs_send_audition_map(sfx_get_current_fx());
    s_picker_last_fx = sfx_get_current_fx();
    sfx_page_update(sfx_get_current_fx(), sfx_get_patch_name(sfx_get_current_fx()));
    ESP_LOGI(TAG, "ASSIGN picker open for key %u", (unsigned)s_picker_key);
}

/* Leave the slot views (assign done): back to the kit page with the real
 * key→slot map restored and M0 back on the 13-detent kit cursor. */
static void bs_slot_view_close(void)
{
    sfx_mode_exit();                   /* passive — no apply/persist */
    s_bs_ui = BS_UI_KIT;
    sfx_page_set_view(SFX_VIEW_PATCH, NULL, NULL);
    sfx_page_set_actions(NULL, NULL, NULL);
    synthesizer_app_restore_mode_motors();
    bs_send_kit_map();
    synthesizer_app_show_page(PAGE_BEAT_SAMPLER);
    s_ui_dirty = true;
}

/* The app's AUX2 handler closed the SFX view (loader/picker) — it already
 * ran sfx_mode_exit + motor restore; reset the view and the key map. */
void beat_sampler_on_sfx_closed(void)
{
    s_bs_ui = BS_UI_KIT;
    sfx_page_set_view(SFX_VIEW_PATCH, NULL, NULL);
    sfx_page_set_actions(NULL, NULL, NULL);
    bs_send_kit_map();
    s_ui_dirty = true;
}

/* Loader: AUX1 on a user slot opens the SD picker for it.  Every user
 * slot (258..359) can take a file — banks are not needed for this. */
static void bs_loader_load_file(void)
{
    uint16_t slot = sfx_get_current_fx();
    if (!bs_slot_is_user(slot)) {     /* range guard — should not happen */
        ESP_LOGW(TAG, "Slot %u outside user range — jumping to #%u",
                 (unsigned)slot, (unsigned)SFX_NUM_FX);
        sfx_mode_set_fx(SFX_NUM_FX);
        return;
    }
    sfx_mode_exit();                   /* passive — release M0 for the picker */
    bs_browser_enter(slot);
}

/* Picker: AUX1 assigns the highlighted slot to the key */
static void bs_picker_assign(void)
{
    uint16_t slot = sfx_get_current_fx();
    s_key_slot[s_picker_key] = slot;
    sound_comm_kit_set(s_key_slot);    /* persist into the SD manifest */
    bs_banks_prune();                  /* drop banks no key uses any more */
    bs_ensure_bank(slot);              /* load the slot's file if needed  */
    bs_send_kit_map();
    bs_request_slot_info(slot, true);
    ESP_LOGI(TAG, "ASSIGN: key %u ← slot %u (%s)", (unsigned)s_picker_key,
             (unsigned)slot, sfx_get_patch_name(slot));
    bs_slot_view_close();
}

/* ═══════════════════════════════════════════════════
 *  Waveform Trim editor (PAGE_TRIM — loader HOLD AUX1)
 * ═══════════════════════════════════════════════════ */

/* Snap the viewport around the last-moved cursor at the current zoom. */
static void bs_trim_view_from_values(void)
{
    float total = (float)s_trim_frames;
    if (total <= 0) {
        s_trim_view0 = 0;
        s_trim_view1 = 1;
        return;
    }
    float span = (s_trim_zoom <= 1) ? total : total / (float)s_trim_zoom;
    float focus = (s_trim_cursor == 0) ? s_trim_start_f : s_trim_end_f;
    float v0 = focus - span * 0.5f;
    if (v0 < 0) v0 = 0;
    if (v0 > total - span) v0 = total - span;
    if (v0 < 0) v0 = 0;
    s_trim_view0 = v0;
    s_trim_view1 = v0 + span;
}

static void bs_trim_render(bool force)
{
    (void)force;
    const int8_t *mn = NULL, *mx = NULL;
    uint8_t nb = 0;
    bool wf_ready = false, wf_failed = false;
    sound_comm_waveform_poll(&mn, &mx, &nb, &wf_ready, &wf_failed);

    trim_view_t v;
    memset(&v, 0, sizeof(v));
    v.slot        = s_trim_slot;
    v.name        = s_trim_name;
    v.rate        = s_trim_rate;
    v.frames      = s_trim_frames;
    v.start_f     = s_trim_start_f;
    v.end_f       = s_trim_end_f;
    v.view0       = s_trim_view0;
    v.view1       = s_trim_view1;
    v.zoom        = s_trim_zoom;
    v.cursor      = s_trim_cursor;
    v.info_ok     = s_trim_info_ok;
    v.info_failed = s_trim_info_failed;
    v.wave_ready  = wf_ready;
    v.wave_failed = wf_failed;
    v.wmin        = mn;
    v.wmax        = mx;
    v.buckets     = nb;
    v.saving      = s_trim_saving;
    v.save_failed = s_trim_save_failed;
    trim_page_update(&v);
    s_trim_moved_since_render = false;
}

/* Apply a slot-info response to the trim editor. */
static void bs_trim_apply_info(const sound_comm_slot_info_t *si)
{
    s_trim_info_ok     = si->ok && si->rate_hz > 0 && si->frames > 0;
    s_trim_info_failed = !si->ok;
    if (s_trim_info_ok) {
        s_trim_rate    = si->rate_hz;
        s_trim_frames  = si->frames;
        s_trim_start_f = (si->trim_start <= si->frames) ? (float)si->trim_start : 0;
        float e = (si->trim_end && si->trim_end <= si->frames)
                      ? (float)si->trim_end : (float)si->frames;
        if (e < s_trim_start_f + TRIM_MIN_GAP_FRAMES) {
            e = s_trim_start_f + TRIM_MIN_GAP_FRAMES;
            if (e > (float)si->frames) e = (float)si->frames;
        }
        s_trim_end_f = e;
        bs_trim_view_from_values();
    }
    bs_trim_render(true);
}

static void bs_trim_enter(void)
{
    uint16_t slot = sfx_get_current_fx();
    if (!bs_slot_is_user(slot)) return;

    sfx_mode_exit();               /* passive — no FX apply/persist */
    s_bs_ui = BS_UI_TRIM;
    s_trim_active = true;
    s_trim_slot = slot;
    s_trim_zoom = 1;
    s_trim_cursor = 0;
    s_trim_saving = false;
    s_trim_save_failed = false;
    s_trim_info_ok = false;
    s_trim_info_failed = false;
    s_trim_wave_drawn = false;
    s_trim_m0_valid = false;
    s_trim_m1_valid = false;
    s_trim_settle_until = esp_timer_get_time() + 300000;   /* 300 ms settle */
    s_trim_name = s_slot_name[slot - SFX_NUM_FX][0]
                      ? s_slot_name[slot - SFX_NUM_FX] : "";

    /* Motors become free continuous knobs */
    motor_comm_set_mode(0, MOTOR_MODE_FREE_SPIN);
    motor_comm_set_mode(1, MOTOR_MODE_FREE_SPIN);

    trim_page_show(slot, s_trim_name);
    synthesizer_app_show_page(PAGE_TRIM);

    /* Instant paint from cache, then refresh from Board C + waveform */
    if (s_slot_info_valid && s_slot_info.slot == slot) {
        bs_trim_apply_info(&s_slot_info);
    } else {
        bs_trim_render(true);
    }
    bs_request_slot_info(slot, true);
    sound_comm_request_waveform(slot, SOUND_COMM_WF_MAX_BUCKETS);
    ESP_LOGI(TAG, "TRIM open slot %u (%s)", (unsigned)slot, s_trim_name);
}

static void bs_trim_close(void)
{
    s_trim_active = false;
    s_bs_ui = BS_UI_KIT;
    s_aux1_armed = false;
    /* Kit motors back (M0 13-detent, M1 5-detent octave), then loader */
    synthesizer_app_restore_mode_motors();
    bs_loader_enter();
}

static void bs_trim_save(void)
{
    if (s_trim_saving || !s_trim_info_ok) return;
    uint32_t start = (uint32_t)(s_trim_start_f + 0.5f);
    uint32_t end   = (uint32_t)(s_trim_end_f + 0.5f);
    if (start > s_trim_frames) start = s_trim_frames;
    if (end >= s_trim_frames) end = 0;                 /* 0 = to EOF */
    if (end != 0 && end <= start) end = start + 1;
    s_trim_saving = true;
    s_trim_save_failed = false;
    sound_comm_trim_set(s_trim_slot, start, end);
    bs_trim_render(true);
    ESP_LOGI(TAG, "TRIM save slot %u: %u..%u", (unsigned)s_trim_slot,
             (unsigned)start, (unsigned)end);
}

static void bs_trim_cycle_zoom(void)
{
    if (!s_trim_active) return;
    s_trim_zoom = (s_trim_zoom >= 8) ? 1 : (uint8_t)(s_trim_zoom * 2);
    bs_trim_view_from_values();
    bs_trim_render(true);
}

static void bs_trim_poll(void)
{
    int64_t now = esp_timer_get_time();

    /* Waveform arrival → redraw once */
    bool wf_ready = false, wf_failed = false;
    sound_comm_waveform_poll(NULL, NULL, NULL, &wf_ready, &wf_failed);
    if (wf_ready && !s_trim_wave_drawn) {
        s_trim_wave_drawn = true;
        bs_trim_render(true);
    }

    /* Save-ack */
    uint16_t ack_slot = 0;
    bool ack_ok = false;
    if (sound_comm_poll_trim_ack(&ack_slot, &ack_ok) && ack_slot == s_trim_slot) {
        s_trim_saving = false;
        if (ack_ok) {
            ESP_LOGI(TAG, "TRIM saved slot %u", (unsigned)s_trim_slot);
            bs_request_slot_info(s_trim_slot, true);   /* refresh cache */
            bs_trim_close();
            return;
        }
        s_trim_save_failed = true;
        bs_trim_render(true);
    }

    /* M0 = START, M1 = END — free knobs, relative travel mapped onto the
     * visible time window (one full turn sweeps the zoomed viewport). */
    float a0 = 0, a1 = 0;
    bool got0 = (motor_comm_get_angle_f(0, &a0) == ESP_OK);
    bool got1 = (motor_comm_get_angle_f(1, &a1) == ESP_OK);
    bool moved = false;

    if (got0) {
        if (!s_trim_m0_valid || now < s_trim_settle_until) {
            s_trim_m0_last = a0;
            s_trim_m0_valid = true;
        } else {
            float d = a0 - s_trim_m0_last;
            while (d > 180.0f) d -= 360.0f;
            while (d < -180.0f) d += 360.0f;
            s_trim_m0_last = a0;
            if (d != 0.0f && s_trim_info_ok) {
                float span = s_trim_view1 - s_trim_view0;
                float nf = s_trim_start_f + (d / 360.0f) * span;
                float hi = s_trim_end_f - TRIM_MIN_GAP_FRAMES;
                if (hi < 0) hi = 0;
                if (nf < 0) nf = 0;
                if (nf > hi) nf = hi;
                if (nf != s_trim_start_f) {
                    s_trim_start_f = nf;
                    s_trim_cursor = 0;
                    moved = true;
                }
            }
        }
    }
    if (got1) {
        if (!s_trim_m1_valid || now < s_trim_settle_until) {
            s_trim_m1_last = a1;
            s_trim_m1_valid = true;
        } else {
            float d = a1 - s_trim_m1_last;
            while (d > 180.0f) d -= 360.0f;
            while (d < -180.0f) d += 360.0f;
            s_trim_m1_last = a1;
            if (d != 0.0f && s_trim_info_ok) {
                float span = s_trim_view1 - s_trim_view0;
                float nf = s_trim_end_f + (d / 360.0f) * span;
                float lo = s_trim_start_f + TRIM_MIN_GAP_FRAMES;
                if (nf < lo) nf = lo;
                if (nf > (float)s_trim_frames) nf = (float)s_trim_frames;
                if (nf != s_trim_end_f) {
                    s_trim_end_f = nf;
                    s_trim_cursor = 1;
                    moved = true;
                }
            }
        }
    }

    if (moved) {
        s_trim_moved_since_render = true;
        bs_trim_view_from_values();
        if (now - s_trim_last_ui_us >= 50000) {      /* ≤20 Hz repaint */
            s_trim_last_ui_us = now;
            bs_trim_render(false);
        }
    } else if (s_trim_moved_since_render) {
        /* Flush the final small movement once rotation stops */
        s_trim_last_ui_us = now;
        bs_trim_render(false);
    }
}

/* ═══════════════════════════════════════════════════
 *  USB mic recorder (PAGE_MIC — loader AUX3, Figma 6:76)
 * ═══════════════════════════════════════════════════ */

static void bs_mic_enter(void)
{
    uint16_t slot = sfx_get_current_fx();
    if (!bs_slot_is_user(slot)) return;
    s_mic_slot = slot;
    sfx_mode_exit();               /* passive — release the browse UI */
    s_bs_ui = BS_UI_MIC;
    s_file_explorer_active = false;
    s_mic_handled = false;
    s_mic_wait_ack = false;
    s_mic_state = MIC_ST_IDLE;
    s_mic_next_poll_us = esp_timer_get_time();   /* poll immediately */

    /* M0 idles; M1 becomes the detented USB mic input-gain knob (0-100).
     * The kit's motor table returns on close (restore_mode_motors). */
    motor_comm_set_mode(0, MOTOR_MODE_FREE_SPIN);
    motor_comm_set_mode(1, MOTOR_MODE_DETENT);
    motor_comm_set_detents(1, 101);
    uint8_t mic_vol = synthesizer_app_get_mic_vol();
    /* Snap to the exact detent centre (101 cells → 36000/101 cd each).
     * SET_ANGLE spring-holds the disc — beat_sampler_poll() releases it
     * back to DETENT mode after s_mic_vol_settle_until, otherwise the
     * knob springs back and the gain cannot be turned. */
    motor_comm_set_angle(1, (uint16_t)((uint32_t)mic_vol * 36000u / 101));
    s_mic_vol_last = mic_vol;
    s_mic_vol_settle_until = esp_timer_get_time() / 1000 + 800;
    mic_page_set_volume(mic_vol);

    mic_page_show(slot);
    synthesizer_app_show_page(PAGE_MIC);
    sound_comm_set_mic_vol(mic_vol);   /* re-sync Board C on page open */
    sound_comm_mic_cmd(2);         /* prime the first status */
    ESP_LOGI(TAG, "MIC page open (slot %u, in-vol %u%%)",
             (unsigned)slot, (unsigned)mic_vol);
}

static void bs_mic_close(void)
{
    s_mic_wait_ack = false;
    s_bs_ui = BS_UI_KIT;
    synthesizer_app_restore_mode_motors();
    bs_loader_enter();
}

/* ═══════════════════════════════════════════════════
 *  SD file picker (PAGE_SD_BROWSER, opened from the loader)
 * ═══════════════════════════════════════════════════ */

static void bs_browser_refresh(void)
{
    sd_browser_view_t view;
    for (int i = 0; i < BS_BROWSER_ROWS; i++) view.rows[i] = "";

    int start = s_file_cursor - 1;
    if (start < 0) start = 0;
    if (s_file_count >= BS_BROWSER_ROWS && start > s_file_count - BS_BROWSER_ROWS) {
        start = s_file_count - BS_BROWSER_ROWS;
    }
    int crow = s_file_cursor - start;
    if (crow < 0) crow = 0;
    if (crow >= BS_BROWSER_ROWS) crow = BS_BROWSER_ROWS - 1;

    /* Row text: folders get a trailing '/' so they read as folders
     * (".." stays as-is). */
    static char s_row_txt[BS_BROWSER_ROWS][SD_FILENAME_MAX + 2];
    for (int i = 0; i < BS_BROWSER_ROWS; i++) {
        int idx = start + i;
        if (idx >= 0 && idx < s_file_count) {
            const sd_file_info_t *e = &s_file_entries[idx];
            bool dir = (e->flags & 0x04) != 0;
            snprintf(s_row_txt[i], sizeof(s_row_txt[i]),
                     (dir && e->name[0] && e->name[0] != '.') ? "%s/" : "%s",
                     e->name);
            view.rows[i] = s_row_txt[i];
        }
    }

    view.cursor_row = (uint8_t)crow;
    view.count      = (uint16_t)s_file_count;
    view.loading    = s_browser_loading;
    view.failed     = s_browser_failed;
    view.slot       = (uint16_t)(SFX_NUM_FX + s_browser_slot);
    view.path       = s_browser_path;
    view.card_present = sound_comm_sd_card_present();
    sd_browser_page_update(&view);
}

/* Directory navigation: enter the highlighted folder, ".." pops one
 * level (AUX2 does the same while inside a folder). */
static void bs_browser_enter_dir(const char *name)
{
    if (strcmp(name, "..") == 0) {
        if (!s_browser_path[0]) return;
        size_t L = strlen(s_browser_path);
        if (L && s_browser_path[L - 1] == '/') L--;
        while (L && s_browser_path[L - 1] != '/') L--;
        s_browser_path[L] = '\0';
    } else {
        size_t L = strlen(s_browser_path);
        size_t n = strlen(name);
        if (L + n + 2 >= sizeof(s_browser_path)) return;
        memcpy(&s_browser_path[L], name, n);
        s_browser_path[L + n] = '/';
        s_browser_path[L + n + 1] = '\0';
    }
    s_file_count  = 0;
    s_file_cursor = 0;
    s_browser_failed = false;
    sound_comm_sd_discard_responses();
    sound_comm_sd_request_list(s_browser_path);
    bs_browser_refresh();
    ESP_LOGI(TAG, "Picker: dir -> /%s", s_browser_path);
}

static void bs_browser_enter(uint16_t slot)
{
    /* The SD response poll runs on the app task — block it until this
     * entry sequence (motor config + page + initial refresh) is done,
     * otherwise its refresh races ours and the last render can use a
     * half-updated file list. */
    s_browser_busy = true;
    s_browser_slot         = (uint8_t)(slot - SFX_NUM_FX);
    s_file_explorer_active = true;
    s_browser_loading      = false;
    s_browser_failed       = false;
    s_file_count           = 0;
    s_file_cursor          = 0;
    s_browser_path[0]      = '\0';    /* always open at the card root */
    s_browser_notch_m0     = 0xFF;    /* resync from the next real frame */
    s_browser_notch_m1     = 0xFF;

    sound_comm_sd_discard_responses();
    sound_comm_sd_request_list(s_browser_path);

    /* M0 becomes the file scroll knob (detents matched to the list) */
    motor_comm_set_mode(0, MOTOR_MODE_DETENT);
    motor_comm_set_detents(0, 1);

    synthesizer_app_show_page(PAGE_SD_BROWSER);
    bs_browser_refresh();
    ESP_LOGI(TAG, "Picker: SD list for slot %u", (unsigned)slot);
    s_browser_busy = false;
}

/* Back to the loader (cancel or after a successful load) */
static void bs_browser_return(void)
{
    s_file_explorer_active = false;
    s_browser_loading      = false;
    sound_comm_sd_discard_responses();
    bs_loader_enter();                 /* re-enter the passive loader view */
}

/* ── DEBUG: remote picker testing ── */
void beat_sampler_debug_cursor(int row)
{
    if (!s_file_explorer_active) return;
    if (row < 0) row = 0;
    if (row >= s_file_count) row = s_file_count - 1;
    if (row < 0) row = 0;
    s_file_cursor = row;
    bs_browser_refresh();
}

void beat_sampler_debug_browser(void)
{
    ESP_LOGI(TAG, "browser: active=%d path='/%s' count=%d cursor=%d",
             (int)s_file_explorer_active, s_browser_path,
             s_file_count, s_file_cursor);
    for (int i = 0; i < s_file_count && i < 12; i++) {
        ESP_LOGI(TAG, "  [%d] %s%s", i, s_file_entries[i].name,
                 (s_file_entries[i].flags & 0x04) ? "/" : "");
    }
}

/* AUX button guidance for the extra LEDs 14-17: which buttons act on the
 * current page and in what state colour (see board_led.h). */
void beat_sampler_led_aux_hints(uint8_t h[3], uint8_t *hold_mask)
{
    h[0] = LED_AUX_OFF;
    h[1] = LED_AUX_OFF;
    h[2] = LED_AUX_OFF;
    if (hold_mask) *hold_mask = 0;

    /* Trim editor: save · back · zoom */
    if (s_trim_active) {
        h[0] = LED_AUX_TAP;
        h[1] = LED_AUX_TAP;
        h[2] = LED_AUX_TAP;
        return;
    }

    /* SD picker: open/load · up/back */
    if (s_file_explorer_active) {
        h[0] = (s_browser_loading || s_browser_failed) ? LED_AUX_ATTN
                                                       : LED_AUX_TAP;
        h[1] = LED_AUX_TAP;
        return;
    }

    switch (s_bs_ui) {
    case BS_UI_MIC:
        if (s_mic_state == MIC_ST_REC) {
            h[0] = LED_AUX_REC;                  /* recording             */
        } else if (s_mic_state == MIC_ST_NO_MIC ||
                   s_mic_state == MIC_ST_ERROR) {
            h[0] = LED_AUX_ATTN;                 /* plug mic / retry      */
        } else if (s_mic_state == MIC_ST_SAVING) {
            h[0] = LED_AUX_ATTN;                 /* saving, please wait   */
        } else {
            h[0] = LED_AUX_GO;                   /* start recording       */
        }
        h[1] = LED_AUX_TAP;                      /* cancel / back         */
        break;
    case BS_UI_LOADER:
        h[0] = LED_AUX_TAP;                      /* tap picker, hold trim */
        h[1] = LED_AUX_TAP;                      /* close                 */
        h[2] = LED_AUX_TAP;                      /* REC USB mic           */
        if (hold_mask) *hold_mask |= 0x01;
        break;
    case BS_UI_PICKER:
        h[0] = LED_AUX_TAP;                      /* assign to key         */
        h[1] = LED_AUX_TAP;                      /* close                 */
        h[2] = LED_AUX_ATTN;                     /* clear key             */
        break;
    default:                                     /* KIT page              */
        h[0] = LED_AUX_TAP;                      /* open FX loader        */
        h[1] = LED_AUX_TAP;                      /* assign picker         */
        break;
    }
}

static void bs_browser_load_selected(void)
{
    if (s_browser_loading) return;
    if (s_file_count <= 0) {
        sound_comm_sd_discard_responses();
        sound_comm_sd_request_list(s_browser_path);
        return;
    }
    const sd_file_info_t *e = &s_file_entries[s_file_cursor];
    if (e->flags & 0x04) {              /* folder (or "..")  — navigate */
        bs_browser_enter_dir(e->name);
        return;
    }
    s_browser_loading = true;
    s_browser_failed  = false;
    uint16_t slot = (uint16_t)(SFX_NUM_FX + s_browser_slot);
    /* Slot file record = path relative to the card root */
    snprintf(s_browser_load_rel, sizeof(s_browser_load_rel), "%s%s",
             s_browser_path, e->name);
    ESP_LOGI(TAG, "Picker: set slot %u <- %s (file record, no bank)",
             (unsigned)slot, s_browser_load_rel);
    sound_comm_slot_set(slot, s_browser_load_rel);
    bs_browser_refresh();
}

void beat_sampler_mode_enter(void)
{
    if (!s_file_entries) s_file_entries = sound_comm_sd_alloc_list();
    sound_comm_sd_discard_responses();
    piano_keyboard_set_bitmask_sender(sound_comm_send_keypress_bits);
    sound_comm_send(CMD_ALL_NOTES_OFF, NULL, 0);
    /* Keys play the loaded SD WAV (Board C sampler mode) — bank 0xFF =
     * whatever was loaded last (DJ decks).  Kit one-shots keep their
     * original pitch (keytrack off). */
    sound_comm_set_sampler_mode(true, 0xFF, false);
    /* Re-assert this page's octave (exit left the global bend neutral). */
    sound_comm_send_fast(CMD_SET_OCTAVE,
                         (const uint8_t *)&s_sampler_octave, 1);

    s_bs_ui = BS_UI_KIT;
    s_file_explorer_active = false;
    s_browser_loading      = false;
    s_browser_failed       = false;
    s_file_count           = 0;
    s_file_cursor          = 0;
    s_picker_last_fx       = 0xFFFF;
    s_slot_info_valid      = false;
    s_info_req_slot        = 0xFFFF;
    s_trim_active          = false;
    s_aux1_armed           = false;
    s_mic_handled          = false;
    s_mic_wait_ack         = false;
    s_mic_state            = MIC_ST_IDLE;

    sfx_page_set_hooks(bs_slot_name_cb, bs_slot_marker_cb);
    sfx_page_set_view(SFX_VIEW_PATCH, NULL, NULL);
    sfx_page_set_actions(NULL, NULL, NULL);

    /* Kit page: keys start on C (mirrors the M0 snap to detent 0).
     * Banks are playback resources and slots are file records — clear
     * Board C's kit bank pool (0/1 = DJ decks, never touched), then
     * load every assigned slot's file and publish the slot/bank map. */
    /* One-time boot init: BSS zero is NOT a valid "empty" slot. */
    static bool s_map_initialised = false;
    if (!s_map_initialised) {
        for (int i = 0; i < BS_KEY_COUNT; i++) s_key_slot[i] = BS_SLOT_EMPTY;
        s_map_initialised = true;
    }

    /* The whole Beat & Sampler state (kit + slot records) lives in Board
     * C's SD manifest — pull both; assigned banks (re)load as soon as
     * they land.  Retries cover the cold-boot race (C may still be
     * parsing load_info.json). */
    bs_banks_reset();
    for (uint8_t b = BS_SD_BANK_FIRST; b <= BS_SD_BANK_LAST; b++)
        sound_comm_sd_unload(b);
    bs_resend_assignments();
    s_names_synced = false;
    s_kit_received = false;
    s_sl_retries = 0;
    s_sl_retry_us = esp_timer_get_time() + 2500000;
    sound_comm_slot_list_req();
    sound_comm_kit_get();
    s_c_last_alive = sound_comm_is_alive();
    s_cursor = 0;
    s_ui_dirty = true;
    beat_sampler_page_refresh();
    bs_request_slot_info(s_key_slot[0], true);
}

void beat_sampler_mode_exit(void)
{
    s_bs_ui = BS_UI_KIT;
    s_file_explorer_active = false;
    s_browser_loading      = false;
    s_trim_active          = false;
    s_aux1_armed           = false;
    s_mic_handled          = false;
    s_mic_wait_ack         = false;
    s_mic_state            = MIC_ST_IDLE;
    sfx_page_set_view(SFX_VIEW_PATCH, NULL, NULL);
    sfx_page_set_actions(NULL, NULL, NULL);
    sound_comm_set_sampler_mode(false, 0, false);   /* back to AMY patches */
    /* Hand the global pitch bend back neutral: the octave knob is a page
     * setting, but Board C applies it globally, so leaving it parked here
     * transposed every other page (the sequencer's tracks included). */
    {
        int8_t neutral = 0;
        sound_comm_send_fast(CMD_SET_OCTAVE, (const uint8_t *)&neutral, 1);
    }
}

void beat_sampler_handle_aux1(void)
{
    /* SD picker open: AUX1 loads the selected file into the target slot */
    if (s_file_explorer_active) {
        bs_browser_load_selected();
        return;
    }
    /* Trim editor: AUX1 saves the range */
    if (s_trim_active) {
        bs_trim_save();
        return;
    }
    /* USB mic page: AUX1 = START REC / STOP & SAVE */
    if (s_bs_ui == BS_UI_MIC) {
        if (s_mic_state == MIC_ST_REC) sound_comm_mic_cmd(0);
        else if (s_mic_state != MIC_ST_SAVING) sound_comm_mic_cmd(1);
        return;
    }
    if (sfx_mode_is_active()) {
        if (s_bs_ui == BS_UI_LOADER) {
            /* Arm the press: release = SD file picker, HOLD = Waveform Trim */
            uint16_t slot = sfx_get_current_fx();
            if (!bs_slot_is_user(slot)) {     /* range guard */
                sfx_mode_set_fx(SFX_NUM_FX);
                return;
            }
            s_aux1_armed = true;
            s_aux1_press_ms = esp_timer_get_time() / 1000;
            return;
        }
        else if (s_bs_ui == BS_UI_PICKER) bs_picker_assign();
        return;
    }
    /* Kit page: open the FX loader (AUX1 = Load WAV to Patch) */
    bs_loader_enter();
}

void beat_sampler_handle_aux2(void)
{
    /* Trim editor: BACK without saving */
    if (s_trim_active) {
        bs_trim_close();
        return;
    }
    /* USB mic page: cancel a live take, then back to the loader */
    if (s_bs_ui == BS_UI_MIC) {
        if (s_mic_state == MIC_ST_REC) sound_comm_mic_cmd(4);
        bs_mic_close();
        return;
    }
    /* SD picker → back to the loader; kit page → open the ASSIGN picker
     * (AUX2 = Assign Patch to Keys).
     * (Loader/picker close via the global AUX2 chain in the app.) */
    /* SD picker: inside a folder AUX2 goes up one level; at the root it
     * closes the picker back to the loader. */
    if (s_file_explorer_active) {
        if (s_browser_path[0]) bs_browser_enter_dir("..");
        else                   bs_browser_return();
    } else {
        bs_picker_enter();
    }
}

void beat_sampler_handle_aux3(void)
{
    /* Trim editor: cycle ZOOM x1/x2/x4/x8 */
    if (s_trim_active) {
        bs_trim_cycle_zoom();
        return;
    }
    /* FX loader: AUX3 = REC USB MIC (Figma 6:76) */
    if (s_bs_ui == BS_UI_LOADER) {
        bs_mic_enter();
        return;
    }
    if (s_bs_ui == BS_UI_MIC) return;   /* no AUX3 on the mic page */
    /* Only meaningful in the assign picker: clear the key */
    if (s_bs_ui != BS_UI_PICKER) return;
    if (s_key_slot[s_picker_key] != BS_SLOT_EMPTY) {
        s_key_slot[s_picker_key] = BS_SLOT_EMPTY;
        sound_comm_kit_set(s_key_slot);  /* persist into the SD manifest */
        bs_banks_prune();              /* free the bank if now unused */
        bs_send_kit_map();
        s_ui_dirty = true;
        sfx_page_update(sfx_get_current_fx(),
                        sfx_get_patch_name(sfx_get_current_fx()));
        ESP_LOGI(TAG, "PICKER: cleared key %u", (unsigned)s_picker_key);
    }
}

/* ── Slot-name cache (load_info.json sync) ──────────────────────────
 * Shared by the Beat & Sampler page, the freeplay SFX browser and the
 * pitch-tune view: Board C's SD manifest is the single source of truth.
 * Consumes whichever slot-list answer is pending and retries the request
 * until it lands (max 6).  Safe to call from any mode. */
const char *beat_sampler_slot_name_ro(uint16_t slot)
{
    if (!bs_slot_is_user(slot)) return "";
    return s_slot_name[slot - SFX_NUM_FX];
}

bool beat_sampler_names_synced(void)
{
    return s_names_synced;
}

void beat_sampler_request_names_sync(void)
{
    s_names_synced = false;
    s_sl_retries = 0;
    s_sl_retry_us = 0;
    sound_comm_slot_list_req();
}

void beat_sampler_slot_sync_poll(void)
{
    EXT_RAM_BSS_ATTR static sound_comm_slot_name_t s_sl_buf[BS_SLOT_COUNT];
    bool sl_timed_out = false;
    int sl_n = sound_comm_poll_slot_list(s_sl_buf, BS_SLOT_COUNT,
                                         &sl_timed_out);
    if (sl_n >= 0) {
        /* A TIMED-OUT answer always means Board C was not ready (its
         * boot parses load_info.json for ~2 s and stays silent until
         * then) — keep the old cache and retry instead of believing an
         * empty list.  An immediate empty answer is only suspect while
         * keys carry assignments (empty-manifest race).  After the
         * retry budget, accept it. */
        bool any_assigned = false;
        for (int i = 0; i < BS_KEY_COUNT; i++) {
            if (bs_slot_is_user(s_key_slot[i])) { any_assigned = true; break; }
        }
        bool suspect = (s_sl_retries < 6) &&
                       (sl_timed_out || (any_assigned && sl_n == 0));
        if (suspect) {
            ESP_LOGW(TAG, "slot list %s with assignments — retrying",
                     sl_timed_out ? "incomplete" : "empty");
            s_names_synced = false;
            s_sl_retry_us = esp_timer_get_time() + 1500000;
        } else {
            for (int i = 0; i < BS_SLOT_COUNT; i++) s_slot_name[i][0] = '\0';
            for (int i = 0; i < sl_n; i++) {
                if (!bs_slot_is_user(s_sl_buf[i].slot)) continue;
                strncpy(s_slot_name[s_sl_buf[i].slot - SFX_NUM_FX],
                        s_sl_buf[i].name, 20);
                s_slot_name[s_sl_buf[i].slot - SFX_NUM_FX][20] = '\0';
            }
            s_names_synced = true;
            s_sl_retries = 0;
            ESP_LOGI(TAG, "slot list synced: %d record(s)", sl_n);
            bs_resend_assignments(); /* load banks for assigned slots */
            s_ui_dirty = true;
            if (sfx_mode_is_active()) {
                sfx_page_update(sfx_get_current_fx(),
                                sfx_get_patch_name(sfx_get_current_fx()));
            }
        }
    }

    /* Names retry watchdog (covers freeplay, where beat_sampler_poll
     * never runs). */
    if (!s_names_synced && s_sl_retries < 6) {
        int64_t now_us = esp_timer_get_time();
        if (now_us >= s_sl_retry_us) {
            s_sl_retries++;
            ESP_LOGW(TAG, "slot names not synced — retry %u/6",
                     (unsigned)s_sl_retries);
            sound_comm_slot_list_req();
            s_sl_retry_us = now_us + 1500000;
        }
    }
}

void beat_sampler_card_changed(void)
{
    bs_banks_reset();
    bs_resend_assignments();
    /* SD state may have changed (card swap, sync) — re-sync both */
    s_names_synced = false;
    s_kit_received = false;
    s_sl_retries = 0;
    s_sl_retry_us = esp_timer_get_time() + 2500000;
    sound_comm_slot_list_req();
    sound_comm_kit_get();
    s_slot_info_valid = false;
    s_info_req_slot = 0xFFFF;

    /* The SD picker lists the old card (or nothing): empty it and ask for
     * the current folder again.  The reply rebuilds the list. */
    if (s_file_explorer_active) {
        s_file_count = 0;
        s_file_cursor = 0;
        s_browser_failed = false;
        s_browser_loading = false;
        sound_comm_sd_request_list(s_browser_path);
        bs_browser_refresh();
    }
}

void beat_sampler_poll(void)
{
    /* ── Board C (re)boot detection: banks are gone, sampler mode off ──
     * A long WAV scan in Board C's UART task blocks its PING replies for
     * several seconds — do not mistake that for a reboot while a waveform
     * request is in flight. */
    bool c_alive = sound_comm_is_alive() || sound_comm_waveform_busy();
    if (c_alive && !s_c_last_alive) {
        ESP_LOGW(TAG, "Board C (re)booted — re-sending sampler state");
        sound_comm_set_sampler_mode(true, 0xFF, false);
        beat_sampler_card_changed();
    }
    s_c_last_alive = c_alive;

    /* ── Slot-name list from Board C (load_info.json is authoritative) ── */
    beat_sampler_slot_sync_poll();

    /* ── Kit watchdog: retry the manifest read until it lands (the slot
     * name list has its own retry in beat_sampler_slot_sync_poll) ── */
    if (!s_kit_received) {
        int64_t now_us = esp_timer_get_time();
        if (now_us >= s_sl_retry_us) {
            if (s_sl_retries < 6) {
                s_sl_retries++;
                ESP_LOGW(TAG, "kit not synced — retry %u/6",
                         (unsigned)s_sl_retries);
                sound_comm_kit_get();
                s_sl_retry_us = now_us + 1500000;
            } else if (s_sl_retries == 6) {
                s_sl_retries++;        /* log the give-up once */
                ESP_LOGW(TAG, "kit not synced after 6 retries — giving up");
            }
        }
    }

    /* ── Key→slot kit from Board C (the SD manifest is the truth) ── */
    uint16_t kit_map[BS_KEY_COUNT];
    bool kit_ok = false;
    if (sound_comm_poll_kit_get(kit_map, &kit_ok)) {
        if (kit_ok) {
            /* One-time migration: an empty SD kit + a saved NVS map
             * (pre-split builds) → push NVS to the SD, then retire it. */
            if (!s_nvs_migrated) {
                bool sd_empty = true;
                for (int i = 0; i < BS_KEY_COUNT; i++) {
                    if (kit_map[i] != BS_SLOT_EMPTY) { sd_empty = false; break; }
                }
                if (sd_empty) {
                    uint16_t nvs_map[BS_KEY_COUNT];
                    if (bs_nvs_read_map(nvs_map)) {
                        bool nvs_empty = true;
                        for (int i = 0; i < BS_KEY_COUNT; i++) {
                            if (nvs_map[i] != BS_SLOT_EMPTY) {
                                nvs_empty = false;
                                break;
                            }
                        }
                        if (!nvs_empty) {
                            memcpy(kit_map, nvs_map, sizeof(kit_map));
                            sound_comm_kit_set(kit_map);
                            ESP_LOGI(TAG, "kit migrated NVS → SD");
                        }
                    }
                }
                bs_nvs_erase_map();
                s_nvs_migrated = true;
            }
            bool changed = (memcmp(s_key_slot, kit_map, sizeof(kit_map)) != 0);
            memcpy(s_key_slot, kit_map, sizeof(s_key_slot));
            s_kit_received = true;
            ESP_LOGI(TAG, "kit synced from SD (%s)",
                     changed ? "changed" : "same");
            bs_resend_assignments();
            s_ui_dirty = true;
            if (sfx_mode_is_active()) {
                sfx_page_update(sfx_get_current_fx(),
                                sfx_get_patch_name(sfx_get_current_fx()));
            }
        } else {
            ESP_LOGW(TAG, "kit get: Board C not ready — will retry");
        }
    }

    /* Kit save result (assign/clear persist into the SD manifest) */
    bool ks_ok = false;
    if (sound_comm_poll_kit_set(&ks_ok) && !ks_ok) {
        ESP_LOGW(TAG, "kit save to SD failed");
    }

    /* ── Kit bank load results from Board C ──
     * ok  → publish the kit map (keys may use the bank now)
     * fail → drop the claim so a retry can happen, publish the fallback */
    uint16_t sb_slot = 0;
    uint8_t  sb_bank = 0;
    bool     sb_ok = false;
    while (sound_comm_poll_slot_bank_load(&sb_slot, &sb_bank, &sb_ok) &&
           bs_slot_is_user(sb_slot) &&
           s_slot_bank[sb_slot - SFX_NUM_FX] == sb_bank) {
        int idx = sb_slot - SFX_NUM_FX;
        if (sb_ok) {
            s_slot_bank_ok[idx] = true;
            bs_send_kit_map();
        } else {
            if (s_slot_bank_fails[idx] < 3) s_slot_bank_fails[idx]++;
            ESP_LOGW(TAG, "bank %u load failed for slot %u (%u/3)",
                     (unsigned)sb_bank, (unsigned)sb_slot,
                     (unsigned)s_slot_bank_fails[idx]);
            s_slot_bank[idx] = 0xFF;
            bs_send_kit_map();
        }
    }

    /* ── Reconciliation tick (3 s): (re)load any assigned slot whose
     *  bank load failed or was never requested (cold-boot races, lost
     *  acks — max 3 attempts per slot per entry). ── */
    {
        static int64_t s_recon_us = -1;
        int64_t now_us = esp_timer_get_time();
        if (s_recon_us < 0) s_recon_us = now_us;   /* first tick after 3 s */
        if (now_us - s_recon_us >= 3000000) {
            s_recon_us = now_us;
            for (int i = 0; i < BS_KEY_COUNT; i++) {
                uint16_t s2 = s_key_slot[i];
                if (!bs_slot_is_user(s2)) continue;
                int idx = s2 - SFX_NUM_FX;
                if (!s_slot_name[idx][0]) continue;          /* no record  */
                if (s_slot_bank_fails[idx] >= 3) continue;   /* gave up    */
                if (s_slot_bank[idx] == 0xFF) {
                    bs_ensure_bank(s2);      /* claims a bank + loads it */
                    bs_send_kit_map();
                    break;                   /* one per tick is plenty   */
                } else if (!s_slot_bank_ok[idx]) {
                    sound_comm_slot_bank_load(s2, s_slot_bank[idx]);
                    break;
                }
            }
        }
    }

    /* ── Slot-info responses (kit format line + trim editor) ── */
    sound_comm_slot_info_t si;
    if (sound_comm_poll_slot_info(&si)) {
        s_slot_info = si;
        s_slot_info_valid = true;
        if (si.slot == s_key_slot[s_cursor]) s_ui_dirty = true;
        if (s_trim_active && si.slot == s_trim_slot) bs_trim_apply_info(&si);
    }

    /* ── Waveform Trim editor owns the poll while open ── */
    if (s_trim_active) {
        bs_trim_poll();
        return;
    }

    /* ── USB mic recorder page ── */
    if (s_bs_ui == BS_UI_MIC) {
        int64_t now_us = esp_timer_get_time();

        /* Release M1 from the SET_ANGLE spring-hold once the entry snap
         * has settled — otherwise the disc springs back and the input
         * gain cannot be adjusted (same release as the nav volume snap). */
        if (s_mic_vol_settle_until > 0 &&
            now_us / 1000 >= s_mic_vol_settle_until) {
            s_mic_vol_settle_until = 0;
            motor_comm_set_mode(1, MOTOR_MODE_DETENT);
            motor_comm_set_detents(1, 101);
            ESP_LOGI(TAG, "MIC M1 -> detents (in-vol %u%%)",
                     (unsigned)s_mic_vol_last);
        }

        /* Slot-set ack from a saved take → open the sample editor */
        if (s_mic_wait_ack) {
            uint16_t ack = 0;
            bool ok = false;
            if (sound_comm_poll_slot_set(&ack, &ok) && ack == s_mic_slot) {
                s_mic_wait_ack = false;
                if (ok) {
                    ESP_LOGI(TAG, "MIC take bound to slot %u",
                             (unsigned)s_mic_slot);
                    bs_loader_enter();
                    bs_trim_enter();   /* design: opens in the editor */
                } else {
                    ESP_LOGW(TAG, "MIC slot record failed");
                    bs_mic_close();
                }
                return;
            }
            if (now_us > s_mic_ack_deadline) {
                s_mic_wait_ack = false;
                ESP_LOGW(TAG, "MIC slot record timed out");
                bs_mic_close();
                return;
            }
        }

        /* Status poll at 10 Hz (drives level meter + timer) */
        if (now_us >= s_mic_next_poll_us) {
            s_mic_next_poll_us = now_us + 100000;
            sound_comm_mic_cmd(2);
        }

        uint8_t st = 0, lv = 0, pk = 0;
        uint16_t secs = 0;
        char nm[MIC_NAME_MAX];
        if (sound_comm_poll_mic(&st, &lv, &pk, &secs, nm, sizeof(nm))) {
            s_mic_state = st;
            mic_page_update(st, lv, pk, secs, nm, s_mic_slot);
            if (st == MIC_ST_SAVED && !s_mic_handled) {
                /* The take is on the SD — bind it to the target slot,
                 * refresh the bank if the slot is assigned, then open
                 * the sample editor (design 9:436). */
                s_mic_handled = true;
                sound_comm_mic_cmd(3);              /* clear C result */
                int idx = s_mic_slot - SFX_NUM_FX;
                strncpy(s_slot_name[idx], nm, 20);
                s_slot_name[idx][20] = '\0';
                ESP_LOGI(TAG, "MIC take %s -> slot %u",
                         nm, (unsigned)s_mic_slot);
                sound_comm_slot_set(s_mic_slot, nm);
                if (s_slot_bank[idx] != 0xFF) {
                    s_slot_bank_ok[idx] = false;
                    sound_comm_slot_bank_load(s_mic_slot, s_slot_bank[idx]);
                }
                bs_request_slot_info(s_mic_slot, true);
                s_mic_wait_ack = true;
                s_mic_ack_deadline = now_us + 2000000;
            }
        }
        return;   /* the mic page owns the poll while open */
    }

    /* ── Loader AUX1: release = SD picker, hold ≥1.2 s = Waveform Trim ── */
    if (s_aux1_armed) {
        int64_t now_ms = esp_timer_get_time() / 1000;
        if (!s_btn_aux1_pressed) {
            s_aux1_armed = false;
            bs_loader_load_file();
        } else if (now_ms - s_aux1_press_ms >= 1200) {
            s_aux1_armed = false;
            bs_trim_enter();
            return;
        }
    }

    /* ── ASSIGN picker: keys audition the highlighted slot ── */
    if (s_bs_ui == BS_UI_PICKER) {
        uint16_t fx = sfx_get_current_fx();
        if (fx != s_picker_last_fx) {
            s_picker_last_fx = fx;
            bs_send_audition_map(fx);
        }
    }

    if (s_ui_dirty) beat_sampler_page_refresh();

    /* ── SD browser responses ── */
    if (!s_file_explorer_active) return;
    if (s_browser_busy) return;    /* bs_browser_enter still running */

    /* Slot-set ack first — it returns to the loader when it lands. */
    uint16_t ss_slot = 0;
    bool ss_ok = false;
    if (s_browser_loading && sound_comm_poll_slot_set(&ss_slot, &ss_ok)) {
        s_browser_loading = false;
        uint16_t want = (uint16_t)(SFX_NUM_FX + s_browser_slot);
        if (ss_ok && ss_slot == want) {
            const char *name = s_browser_load_rel[0]
                                   ? s_browser_load_rel
                                   : s_file_entries[s_file_cursor].name;
            strncpy(s_slot_name[s_browser_slot], name,
                    sizeof(s_slot_name[0]) - 1);
            s_slot_name[s_browser_slot][sizeof(s_slot_name[0]) - 1] = '\0';
            /* The name now lives on C's SD only (load_info.json) — no NVS save. */
            ESP_LOGI(TAG, "Slot %u <- %s (file record saved)",
                     (unsigned)want, name);
            /* The slot may already own a playback bank (assigned to a
             * key) — refresh its copy from the new file. */
            if (s_slot_bank[s_browser_slot] != 0xFF) {
                s_slot_bank_ok[s_browser_slot] = false;
                sound_comm_slot_bank_load(want, s_slot_bank[s_browser_slot]);
            }
            bs_request_slot_info(want, true);
            bs_browser_return();
        } else {
            s_browser_failed = true;
            bs_browser_refresh();
            ESP_LOGE(TAG, "Slot set failed (slot %u ok=%d)",
                     (unsigned)ss_slot, (int)ss_ok);
        }
        return;
    }

    int count = 0;
    uint8_t loaded_bank = 0xFF;
    char loaded_name[SD_FILENAME_MAX] = {0};
    bool loaded_ok = false;

    bool had = sound_comm_poll_sd_response(s_file_entries, SD_RESP_QUEUE_MAX,
                                            &count,
                                            &loaded_bank, loaded_name,
                                            SD_FILENAME_MAX, &loaded_ok,
                                            NULL, NULL, NULL, NULL, NULL);
    if (!had) return;

    /* ── File listing arrived — keep folders + WAVs, folders first ──
     * count == 0 is a valid answer too (empty folder, or no card in the
     * socket) and must clear the list and redraw; -1 means none arrived. */
    if (count >= 0) {
        int kept = 0;
        for (int i = 0; i < count && i < SD_RESP_QUEUE_MAX; i++) {
            uint8_t f = s_file_entries[i].flags;
            if (!(f & (0x01 | 0x04))) continue;      /* WAV or folder */
            if (!s_file_entries[i].name[0]) continue;
            if (kept != i) s_file_entries[kept] = s_file_entries[i];
            kept++;
        }
        /* Folders before files, then alphabetical */
        for (int a = 0; a < kept; a++) {
            for (int b = a + 1; b < kept; b++) {
                bool da = (s_file_entries[a].flags & 0x04) != 0;
                bool db = (s_file_entries[b].flags & 0x04) != 0;
                int cmp = (da != db) ? (da ? -1 : 1)
                        : strcasecmp(s_file_entries[a].name,
                                     s_file_entries[b].name);
                if (cmp > 0) {
                    sd_file_info_t tmp = s_file_entries[a];
                    s_file_entries[a] = s_file_entries[b];
                    s_file_entries[b] = tmp;
                }
            }
        }
        /* Inside a folder: prepend the ".." row to go back up */
        if (s_browser_path[0] && kept < SD_RESP_QUEUE_MAX) {
            memmove(&s_file_entries[1], &s_file_entries[0],
                    (size_t)kept * sizeof(sd_file_info_t));
            s_file_entries[0].name[0] = '.';
            s_file_entries[0].name[1] = '.';
            s_file_entries[0].name[2] = '\0';
            s_file_entries[0].flags = 0x04;
            s_file_entries[0].name_len = 2;
            kept++;
        }
        s_file_count  = kept;
        s_file_cursor = 0;
        motor_comm_set_detents(0, kept > 0 ? (uint16_t)kept : 1);
        bs_browser_refresh();
        ESP_LOGI(TAG, "Browser: %d item(s) in /%s", kept, s_browser_path);
    }
}

void beat_sampler_update_notches(uint8_t m0_notch, uint8_t m1_notch)
{
    /* Trim editor reads raw motor angles — notch updates do not apply. */
    if (s_trim_active) return;

    /* ── Mic page: M1 (101-detent absolute knob) = input gain 0-100 ── */
    if (s_bs_ui == BS_UI_MIC) {
        uint8_t vol = m1_notch > 100 ? 100 : m1_notch;
        if (esp_timer_get_time() / 1000 < s_mic_vol_settle_until) {
            s_mic_vol_last = vol;   /* disc self-moving after the snap */
            return;
        }
        if (vol != s_mic_vol_last) {
            s_mic_vol_last = vol;
            synthesizer_app_set_mic_vol(vol);
            mic_page_set_volume(vol);
        }
        return;
    }

    /* ── SD browser: M0 scrolls the list, M1 = octave ──
     * Board B re-reports its physical position; a REPEATED notch value
     * must not re-apply (that snapped the cursor back to the disc's
     * position and undid M0 scrolling).  Only changed notches act. */
    if (s_file_explorer_active) {
        bool m0_new = (m0_notch != s_browser_notch_m0);
        bool m1_new = (m1_notch != s_browser_notch_m1);
        s_browser_notch_m0 = m0_notch;
        s_browser_notch_m1 = m1_notch;
        if (m0_new && s_file_count > 0) {
            int cursor = m0_notch % s_file_count;
            if (cursor != s_file_cursor) {
                s_file_cursor = cursor;
                bs_browser_refresh();
            }
        }
        if (m1_new) {
            int8_t octave = (int8_t)(m1_notch % 5) - 2;
            if (octave != s_sampler_octave) {
                s_sampler_octave = octave;
                sound_comm_send_fast(CMD_SET_OCTAVE, (const uint8_t *)&octave, 1);
            }
        }
        return;
    }

    /* ── Kit cursor (M0, 13 detents — one per key) ── */
    uint8_t cursor = (uint8_t)(m0_notch % BS_KEY_COUNT);
    if (cursor != s_cursor) {
        s_cursor = cursor;
        s_ui_dirty = true;
        bs_request_slot_info(s_key_slot[s_cursor], false);
    }

    /* ── Octave shift (M1, 5 detents → -2..+2) ── */
    int8_t octave = (int8_t)(m1_notch % 5) - 2;
    if (octave != s_sampler_octave) {
        s_sampler_octave = octave;
        sound_comm_send_fast(CMD_SET_OCTAVE, (const uint8_t *)&octave, 1);
        s_ui_dirty = true;
    }
}

/* ═══════════════════════════════════════════════════
 *  DEBUG — remote Waveform Trim testing (console t1/t2/t3)
 * ═══════════════════════════════════════════════════ */

void beat_sampler_debug_trim_enter(void)
{
    if (sfx_mode_is_active() && s_bs_ui == BS_UI_LOADER) bs_trim_enter();
}

void beat_sampler_debug_trim_nudge(int which, float percent)
{
    if (!s_trim_active || !s_trim_info_ok) return;
    float delta = (float)s_trim_frames * percent / 100.0f;
    if (which == 0) {
        s_trim_cursor = 0;
        s_trim_start_f += delta;
        float hi = s_trim_end_f - TRIM_MIN_GAP_FRAMES;
        if (hi < 0) hi = 0;
        if (s_trim_start_f > hi) s_trim_start_f = hi;
        if (s_trim_start_f < 0) s_trim_start_f = 0;
    } else {
        s_trim_cursor = 1;
        s_trim_end_f -= delta;
        float lo = s_trim_start_f + TRIM_MIN_GAP_FRAMES;
        if (s_trim_end_f < lo) s_trim_end_f = lo;
    }
    bs_trim_view_from_values();
    bs_trim_render(true);
    ESP_LOGI(TAG, "TRIM nudge: start=%.0f end=%.0f (of %u)",
             (double)s_trim_start_f, (double)s_trim_end_f,
             (unsigned)s_trim_frames);
}
