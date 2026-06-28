/*
 * mode_sampler.h — Sampler mode (SD file browser + preset picker)
 * Extracted from synthesizer_app.c
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── Public API ─────────────────────────────────── */

/** Enter sampler mode — switch engine, reset UI state. */
void sampler_mode_enter(void);

/** Exit sampler mode — clean up file explorer state. */
void sampler_mode_exit(void);

/** Motor notch handler (called from mode callback). */
void sampler_update_notches(uint8_t m0_notch, uint8_t m1_notch);

/** AUX1 button handler (file explorer toggle / load). */
void sampler_handle_aux1(void);

/** AUX2 button handler (back / cancel). */
void sampler_handle_aux2(void);

/** Poll SD responses and update sampler UI. */
void sampler_poll(void);

/** Returns true if file explorer is active (blocks key routing). */
bool sampler_is_file_explorer_active(void);

#ifdef __cplusplus
}
#endif
