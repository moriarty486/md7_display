/*
 * mode_beat_sampler.c — Beat & Sampler mode (13-key kit · FX loader)
 *
 * Flow (matches the Figma loader mocks):
 *   KIT page   AUX1 = ASSIGN SLOT → picker (browse slots, assign / clear)
 *              AUX2 = FX LOADER (360-slot browser; user slots 258–270)
 *   LOADER     AUX1 = LOAD FILE → SD picker → WAV loads into that slot
 *              (slot 258+n ↔ Board C WAV bank 2+n; streams from SD)
 *              AUX2 = close · AUX3 = REC USB MIC (reserved for later)
 *   Keys play the kit: key k → its assigned slot's Board C WAV bank.
 */
#include "mode_beat_sampler.h"
#include "comm/sound_comm.h"
#include "comm/motor_comm.h"
#include "core/cmd_protocol.h"
#include "core/synthesizer_app.h"
#include "input/piano_keyboard.h"
#include "modes/mode_sfx.h"
#include "ui/ui_beat_sampler.h"
#include "ui/ui_sd_browser.h"
#include "ui/ui_sfx.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs_flash.h"
#include "nvs.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>

static const char *TAG = "BEAT_SMP";

/* ── Beat & Sampler sub-views (kit page vs SFX page) ── */
typedef enum {
    BS_UI_KIT = 0,   /* 13-key kit page                          */
    BS_UI_LOADER,    /* FX loader (PAGE_SFX, passive sfx_mode)   */
    BS_UI_PICKER,    /* assign-slot picker (PAGE_SFX, passive)   */
} bs_ui_state_t;

/* ═══════════════════════════════════════════════════
 *  Sampler mode state
 * ═══════════════════════════════════════════════════ */
static int8_t   s_sampler_octave = 0;

/* ── SD file picker state (opened from the FX loader) ── */
static bool           s_file_explorer_active = false;   /* picker page shown */
static sd_file_info_t s_file_entries[SD_RESP_QUEUE_MAX];
static int            s_file_count  = 0;                /* WAV files found    */
static int            s_file_cursor = 0;
static uint8_t        s_browser_slot = 0;               /* slot it loads into */
static bool           s_browser_loading = false;
static bool           s_browser_failed  = false;
static volatile bool  s_browser_busy    = false;        /* enter in progress  */

/* ── Kit / slot state ──
 * User slot SFX_NUM_FX+n loads Board C WAV bank BS_SD_BANK_BASE+n (2+n —
 * banks 0/1 are the DJ decks).  The kit stores, per key, which slot it
 * plays; the slot table stores each user slot's loaded WAV name.
 * Factory slots (< SFX_NUM_FX) fall back to the default (last-loaded)
 * bank on Board C. */
#define BS_SD_BANK_BASE   2           /* first kit WAV bank on Board C */
#define BS_NVS_NAMESPACE  "synth"
#define BS_NVS_KEY_V1     "kit13"     /* legacy: slots only             */
#define BS_NVS_KEY_V2     "kit13b"    /* v2: slots + per-key names      */
#define BS_NVS_KEY        "kit13c"    /* v3: slots + per-slot WAV names */
static uint16_t s_key_slot[BS_KEY_COUNT];
static char     s_slot_name[BS_KEY_COUNT][21];  /* WAV name per user slot */
static uint8_t  s_cursor     = 0;    /* key 0..12 (0 = C4)           */
static bool     s_ui_dirty   = true;
static bs_ui_state_t s_bs_ui = BS_UI_KIT;
static uint8_t  s_picker_key = 0;    /* key the assign picker serves */
static uint16_t s_picker_last_fx = 0xFFFF;  /* audition-map sync    */

/* Persisted kit: key→slot table + per-slot WAV names */
typedef struct {
    uint16_t slot[BS_KEY_COUNT];
    char     slot_name[BS_KEY_COUNT][21];
} bs_kit_blob_t;

static const char *s_key_names[BS_KEY_COUNT] = {
    "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B", "C-HIGH"
};

/* ═══════════════════════════════════════════════════
 *  Kit persistence + page refresh
 * ═══════════════════════════════════════════════════ */

static void bs_load_kit(void)
{
    for (int i = 0; i < BS_KEY_COUNT; i++) {
        s_key_slot[i] = BS_SLOT_EMPTY;
        s_slot_name[i][0] = '\0';
    }

    nvs_handle_t h;
    if (nvs_open(BS_NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) return;

    bs_kit_blob_t blob;
    size_t sz = sizeof(blob);
    if (nvs_get_blob(h, BS_NVS_KEY, &blob, &sz) == ESP_OK && sz == sizeof(blob)) {
        memcpy(s_key_slot, blob.slot, sizeof(s_key_slot));
        memcpy(s_slot_name, blob.slot_name, sizeof(s_slot_name));
        ESP_LOGI(TAG, "NVS: kit restored");
    } else if (nvs_get_blob(h, BS_NVS_KEY_V2, &blob, &sz) == ESP_OK &&
               sz == sizeof(blob)) {
        /* v2 stored the loaded file name per KEY (its own bank's file) —
         * in the slot model that is slot 258+i's name. */
        memcpy(s_key_slot, blob.slot, sizeof(s_key_slot));
        memcpy(s_slot_name, blob.slot_name, sizeof(s_slot_name));
        ESP_LOGI(TAG, "NVS: kit restored (v2 names migrated)");
    } else {
        size_t osz = sizeof(s_key_slot);
        if (nvs_get_blob(h, BS_NVS_KEY_V1, s_key_slot, &osz) == ESP_OK &&
            osz == sizeof(s_key_slot)) {
            ESP_LOGI(TAG, "NVS: kit restored (legacy, names unknown)");
        } else {
            ESP_LOGI(TAG, "NVS: no kit saved — 13 keys start empty");
        }
    }
    nvs_close(h);
}

static void bs_save_kit(void)
{
    nvs_handle_t h;
    if (nvs_open(BS_NVS_NAMESPACE, NVS_READWRITE, &h) == ESP_OK) {
        bs_kit_blob_t blob;
        memcpy(blob.slot, s_key_slot, sizeof(blob.slot));
        memcpy(blob.slot_name, s_slot_name, sizeof(blob.slot_name));
        nvs_set_blob(h, BS_NVS_KEY, &blob, sizeof(blob));
        nvs_commit(h);
        nvs_close(h);
    }
}

/* Map the kit table to Board C WAV banks: user slot SFX_NUM_FX+n (0..12)
 * maps to kit bank BS_SD_BANK_BASE+n; anything else = default bank.
 * 13 keys → banks 2..14, inside the 16-bank pool (0/1 = DJ decks). */
static void bs_send_kit_map(void)
{
    uint8_t banks[BS_KEY_COUNT];
    for (int i = 0; i < BS_KEY_COUNT; i++) {
        uint16_t slot = s_key_slot[i];
        if (slot >= SFX_NUM_FX && slot < SFX_NUM_FX + BS_KEY_COUNT) {
            banks[i] = (uint8_t)(BS_SD_BANK_BASE + (slot - SFX_NUM_FX));
        } else {
            banks[i] = 0xFF;
        }
    }
    sound_comm_set_sampler_kit(banks);
}

/* Does this slot have a Board C WAV bank (user slots 258..270)? */
static bool bs_slot_has_bank(uint16_t slot)
{
    return slot >= SFX_NUM_FX && slot < SFX_NUM_FX + BS_KEY_COUNT;
}

bool beat_sampler_slot_has_bank(uint16_t slot)
{
    return bs_slot_has_bank(slot);
}

static uint8_t bs_slot_bank(uint16_t slot)
{
    return (uint8_t)(BS_SD_BANK_BASE + (slot - SFX_NUM_FX));
}

/* ui_sfx hook: user-slot WAV name ("" empty, NULL no WAV bank) */
static const char *bs_slot_name_cb(uint16_t slot)
{
    if (!bs_slot_has_bank(slot)) return NULL;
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
 * the assign picker browses (the real kit map is re-sent on close). */
static void bs_send_audition_map(uint16_t slot)
{
    uint8_t bank = bs_slot_has_bank(slot) ? bs_slot_bank(slot) : 0xFF;
    uint8_t banks[BS_KEY_COUNT];
    for (int i = 0; i < BS_KEY_COUNT; i++) banks[i] = bank;
    sound_comm_set_sampler_kit(banks);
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

    uint16_t sel = s_key_slot[s_cursor];
    if (sel == BS_SLOT_EMPTY) {
        view.name = "- EMPTY -";
    } else if (bs_slot_has_bank(sel)) {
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
    /* Land on the remembered user slot, else the first user slot */
    uint16_t fx = sfx_get_current_fx();
    sfx_mode_set_fx(bs_slot_has_bank(fx) ? fx : SFX_NUM_FX);
    sfx_page_set_view(SFX_VIEW_LOADER, "FX LOADER",
                      "M0 = BROWSE #258-270");
    sfx_page_set_actions("AUX1 = LOAD FILE", "AUX3 = USB MIC",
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

    /* Land on the key's own slot, else the remembered user slot,
     * else the first user slot */
    uint16_t cur = s_key_slot[s_picker_key];
    uint16_t fx  = sfx_get_current_fx();
    uint16_t target = bs_slot_has_bank(cur) ? cur
                    : (bs_slot_has_bank(fx) ? fx : SFX_NUM_FX);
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

/* Loader: AUX1 on a user slot opens the SD picker for it.  On a slot
 * without a WAV bank (outside #258-270) it visibly jumps to #258 so the
 * press never ends in silence. */
static void bs_loader_load_file(void)
{
    uint16_t slot = sfx_get_current_fx();
    if (!bs_slot_has_bank(slot)) {
        ESP_LOGW(TAG, "Slot %u has no WAV bank — jumping to #%u",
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
    bs_save_kit();
    ESP_LOGI(TAG, "ASSIGN: key %u ← slot %u (%s)", (unsigned)s_picker_key,
             (unsigned)slot, sfx_get_patch_name(slot));
    bs_slot_view_close();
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
    for (int i = 0; i < BS_BROWSER_ROWS; i++) {
        int idx = start + i;
        view.rows[i] = (idx >= 0 && idx < s_file_count)
                           ? s_file_entries[idx].name : "";
    }

    view.cursor_row = (uint8_t)crow;
    view.count      = (uint16_t)s_file_count;
    view.loading    = s_browser_loading;
    view.failed     = s_browser_failed;
    view.slot       = (uint16_t)(SFX_NUM_FX + s_browser_slot);
    sd_browser_page_update(&view);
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

    sound_comm_sd_discard_responses();
    sound_comm_sd_request_list();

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

static void bs_browser_load_selected(void)
{
    if (s_browser_loading) return;
    if (s_file_count <= 0) {
        sound_comm_sd_discard_responses();
        sound_comm_sd_request_list();
        return;
    }
    s_browser_loading = true;
    s_browser_failed  = false;
    ESP_LOGI(TAG, "Picker: load %s → slot %u (bank %u)",
             s_file_entries[s_file_cursor].name,
             (unsigned)(SFX_NUM_FX + s_browser_slot),
             (unsigned)(BS_SD_BANK_BASE + s_browser_slot));
    sound_comm_sd_load((uint8_t)(BS_SD_BANK_BASE + s_browser_slot),
                       s_file_entries[s_file_cursor].name, 0);
    bs_browser_refresh();
}

void beat_sampler_mode_enter(void)
{
    sound_comm_sd_discard_responses();
    piano_keyboard_set_bitmask_sender(sound_comm_send_keypress_bits);
    sound_comm_send(CMD_ALL_NOTES_OFF, NULL, 0);
    /* Keys play the loaded SD WAV (Board C sampler mode) — bank 0xFF =
     * whatever was loaded last (DJ decks). */
    sound_comm_set_sampler_mode(true, 0xFF);

    s_bs_ui = BS_UI_KIT;
    s_file_explorer_active = false;
    s_browser_loading      = false;
    s_browser_failed       = false;
    s_file_count           = 0;
    s_file_cursor          = 0;
    s_picker_last_fx       = 0xFFFF;

    sfx_page_set_hooks(bs_slot_name_cb, bs_slot_marker_cb);
    sfx_page_set_view(SFX_VIEW_PATCH, NULL, NULL);
    sfx_page_set_actions(NULL, NULL, NULL);

    /* Kit page: keys start on C (mirrors the M0 snap to detent 0) */
    bs_load_kit();
    bs_send_kit_map();
    s_cursor = 0;
    s_ui_dirty = true;
    beat_sampler_page_refresh();
}

void beat_sampler_mode_exit(void)
{
    s_bs_ui = BS_UI_KIT;
    s_file_explorer_active = false;
    s_browser_loading      = false;
    sound_comm_sd_discard_responses();
    sfx_page_set_view(SFX_VIEW_PATCH, NULL, NULL);
    sfx_page_set_actions(NULL, NULL, NULL);
    sound_comm_set_sampler_mode(false, 0);   /* back to AMY patches */
}

void beat_sampler_handle_aux1(void)
{
    /* SD picker open: AUX1 loads the selected file into the target slot */
    if (s_file_explorer_active) {
        bs_browser_load_selected();
        return;
    }
    if (sfx_mode_is_active()) {
        /* Slot views own AUX1: loader loads a file, picker assigns */
        if (s_bs_ui == BS_UI_LOADER)      bs_loader_load_file();
        else if (s_bs_ui == BS_UI_PICKER) bs_picker_assign();
        return;
    }
    /* Kit page: open the ASSIGN SLOT picker for the cursor key */
    bs_picker_enter();
}

void beat_sampler_handle_aux2(void)
{
    /* SD picker → back to the loader; kit page → open the FX loader.
     * (Loader/picker close via the global AUX2 chain in the app.) */
    if (s_file_explorer_active) {
        bs_browser_return();
    } else {
        bs_loader_enter();
    }
}

void beat_sampler_handle_aux3(void)
{
    /* Only meaningful in the assign picker: clear the key */
    if (s_bs_ui != BS_UI_PICKER) return;
    if (s_key_slot[s_picker_key] != BS_SLOT_EMPTY) {
        s_key_slot[s_picker_key] = BS_SLOT_EMPTY;
        bs_save_kit();
        bs_send_kit_map();
        s_ui_dirty = true;
        sfx_page_update(sfx_get_current_fx(),
                        sfx_get_patch_name(sfx_get_current_fx()));
        ESP_LOGI(TAG, "PICKER: cleared key %u", (unsigned)s_picker_key);
    }
}

void beat_sampler_poll(void)
{
    /* ── ASSIGN picker: keys audition the highlighted slot ── */
    if (s_bs_ui == BS_UI_PICKER) {
        uint16_t fx = sfx_get_current_fx();
        if (fx != s_picker_last_fx) {
            s_picker_last_fx = fx;
            bs_send_audition_map(fx);
        }
    }

    if (s_ui_dirty) beat_sampler_page_refresh();

    /* ── SD browser responses (list + load confirm) ── */
    if (!s_file_explorer_active) return;
    if (s_browser_busy) return;    /* bs_browser_enter still running */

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

    /* ── Load confirmation (handled first — it returns to the loader) ── */
    if (loaded_bank != 0xFF && s_browser_loading) {
        s_browser_loading = false;
        uint8_t want = (uint8_t)(BS_SD_BANK_BASE + s_browser_slot);
        if (loaded_ok && loaded_bank == want) {
            strncpy(s_slot_name[s_browser_slot], loaded_name, 20);
            s_slot_name[s_browser_slot][20] = '\0';
            bs_save_kit();
            ESP_LOGI(TAG, "Loaded %s → slot %u (bank %u)",
                     loaded_name, (unsigned)(SFX_NUM_FX + s_browser_slot),
                     (unsigned)want);
            bs_browser_return();
        } else {
            s_browser_failed = true;
            bs_browser_refresh();
            ESP_LOGE(TAG, "Load failed: %s (bank %u ok=%d)",
                     loaded_name, (unsigned)loaded_bank, (int)loaded_ok);
        }
        return;
    }

    /* ── File listing arrived — keep WAVs only, alphabetical ── */
    if (loaded_bank == 0xFF && count > 0) {
        int wavs = 0;
        for (int i = 0; i < count && i < SD_RESP_QUEUE_MAX; i++) {
            if (s_file_entries[i].flags & 0x01) {
                if (wavs != i) s_file_entries[wavs] = s_file_entries[i];
                wavs++;
            }
        }
        for (int a = 0; a < wavs; a++) {
            for (int b = a + 1; b < wavs; b++) {
                if (strcasecmp(s_file_entries[a].name,
                               s_file_entries[b].name) > 0) {
                    sd_file_info_t tmp = s_file_entries[a];
                    s_file_entries[a] = s_file_entries[b];
                    s_file_entries[b] = tmp;
                }
            }
        }
        s_file_count  = wavs;
        s_file_cursor = 0;
        motor_comm_set_detents(0, wavs > 0 ? (uint16_t)wavs : 1);
        bs_browser_refresh();
        ESP_LOGI(TAG, "Browser: %d WAV file(s)", wavs);
    }
}

void beat_sampler_update_notches(uint8_t m0_notch, uint8_t m1_notch)
{
    /* ── SD browser: M0 scrolls the file list ── */
    if (s_file_explorer_active) {
        if (s_file_count > 0) {
            int cursor = m0_notch % s_file_count;
            if (cursor != s_file_cursor) {
                s_file_cursor = cursor;
                bs_browser_refresh();
            }
        }
        int8_t octave = (int8_t)(m1_notch % 5) - 2;
        if (octave != s_sampler_octave) {
            s_sampler_octave = octave;
            sound_comm_send_fast(CMD_SET_OCTAVE, (const uint8_t *)&octave, 1);
        }
        return;
    }

    /* ── Kit cursor (M0, 13 detents — one per key) ── */
    uint8_t cursor = (uint8_t)(m0_notch % BS_KEY_COUNT);
    if (cursor != s_cursor) {
        s_cursor = cursor;
        s_ui_dirty = true;
    }

    /* ── Octave shift (M1, 5 detents → -2..+2) ── */
    int8_t octave = (int8_t)(m1_notch % 5) - 2;
    if (octave != s_sampler_octave) {
        s_sampler_octave = octave;
        sound_comm_send_fast(CMD_SET_OCTAVE, (const uint8_t *)&octave, 1);
        s_ui_dirty = true;
    }
}
