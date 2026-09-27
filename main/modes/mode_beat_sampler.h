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

/** Motor notch handler (called from mode callback). */
void beat_sampler_update_notches(uint8_t m0_notch, uint8_t m1_notch);

/** AUX1 button handler (slot views: SD picker = load the selected file
 *  into the target slot; loader = open the SD picker; picker = assign
 *  the highlighted slot to the key.  Kit page: open the picker). */
void beat_sampler_handle_aux1(void);

/** AUX2 button handler (kit page: open the FX loader; SD picker: back to
 *  the loader).  Loader/picker close via the app's global AUX2 chain. */
void beat_sampler_handle_aux2(void);

/** AUX3 button handler (assign picker only: clear the key). */
void beat_sampler_handle_aux3(void);

/** True when the slot has a Board C WAV bank (user slots 258..270). */
bool beat_sampler_slot_has_bank(uint16_t slot);

/** The app's AUX2 chain just closed the SFX view (loader/picker) — reset
 *  the view, restore the real key→slot map and mark the kit dirty. */
void beat_sampler_on_sfx_closed(void);

/** Poll SD responses and update sampler UI. */
void beat_sampler_poll(void);

/** Rebuild + repaint the kit page (call when the page becomes visible). */
void beat_sampler_page_refresh(void);

/** Returns true if file explorer is active (blocks key routing). */
bool beat_sampler_is_file_explorer_active(void);

#ifdef __cplusplus
}
#endif
