/*
 * mode_beat_sampler.h — Beat & Sampler mode (SD file browser + preset picker)
 * Extracted from synthesizer_app.c
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── Public API ─────────────────────────────────── */

/** Enter Beat & Sampler mode — switch engine, reset UI state. */
void beat_sampler_mode_enter(void);

/** Exit Beat & Sampler mode — clean up file explorer state. */
void beat_sampler_mode_exit(void);

/* ── DEBUG: remote Waveform Trim testing (console commands t1/t2/t3) ── */
/** Open the trim editor for the loader's current slot. */
void beat_sampler_debug_trim_enter(void);
/** Move a trim cursor by `percent` of the file (which: 0 = start moves
 *  +percent, 1 = end moves -percent). */
void beat_sampler_debug_trim_nudge(int which, float percent);

/* ── DEBUG: remote SD-picker testing (console commands sbN / bs?) ── */
/** Move the picker cursor to `row` (clamped) and refresh the page. */
void beat_sampler_debug_cursor(int row);
/** Log the picker state: path, count, cursor and the first rows. */
void beat_sampler_debug_browser(void);

/** Motor notch handler (called from mode callback). */
void beat_sampler_update_notches(uint8_t m0_notch, uint8_t m1_notch);

/** AUX button hint states for the extra LEDs 14-17 (P0 guidance layer).
 *  h[0..2] = AUX1..3 (led_aux_hint_t values); hold_mask bit0/1/2 = the
 *  button also has a hold gesture on this page. */
void beat_sampler_led_aux_hints(uint8_t h[3], uint8_t *hold_mask);

/** AUX1 button handler (SD picker = load the selected file into the
 *  target slot; loader = open the SD picker; picker = assign the
 *  highlighted slot to the key.  Kit page: open the FX loader
 *  ("Load WAV to Patch")). */
void beat_sampler_handle_aux1(void);

/** AUX2 button handler (kit page: open the assign picker — "Assign Patch
 *  to Keys"; SD picker: back to the loader).  Loader/picker close via
 *  the app's global AUX2 chain. */
void beat_sampler_handle_aux2(void);

/** AUX3 button handler (assign picker only: clear the key). */
void beat_sampler_handle_aux3(void);

/** True when the slot is a user slot (258..359).  User slots are pure
 *  file records — they do not imply a Board C WAV bank. */
bool beat_sampler_slot_is_user(uint16_t slot);

/** The app's AUX2 chain just closed the SFX view (loader/picker) — reset
 *  the view, restore the real key→slot map and mark the kit dirty. */
void beat_sampler_on_sfx_closed(void);

/** Poll SD responses and update sampler UI. */
void beat_sampler_poll(void);

/** Rebuild + repaint the kit page (call when the page becomes visible). */
void beat_sampler_page_refresh(void);

/** Returns true if file explorer is active (blocks key routing). */
bool beat_sampler_is_file_explorer_active(void);

/* ── Slot-name cache (load_info.json sync — single source of truth) ──
 * Shared by the Beat & Sampler pages, the freeplay SFX browser and the
 * pitch-tune view. */

/** Name of a user slot (258..359); "" = unknown/empty, non-user. */
const char *beat_sampler_slot_name_ro(uint16_t slot);

/** True once the slot list synced from Board C this session. */
bool beat_sampler_names_synced(void);

/** Bank holding a user slot's WAV, loading it on demand.
 *  0xFF = not a user slot, no file record yet, or no bank available. */
uint8_t beat_sampler_slot_bank_ensure(uint16_t slot);

/** Keep a slot's bank loaded while another page (the Drum Looper's
 *  voices) plays it — balanced with hold=false.  A held slot survives
 *  bs_banks_prune(). */
void beat_sampler_slot_hold(uint16_t slot, bool hold);

/** (Re)request the slot-name list from Board C (reset retry budget). */
void beat_sampler_request_names_sync(void);

/** Consume a pending slot-list answer + retry watchdog.  Safe to call
 *  from any mode; no-ops when nothing is pending. */
void beat_sampler_slot_sync_poll(void);

/** The card's contents changed, or Board C rebooted: forget every bank and
 *  fetch the slot names and kit again. */
void beat_sampler_card_changed(void);

#ifdef __cplusplus
}
#endif
