/*
 * mode_freeplay.h — Free Play mode handler (extracted from synthesizer_app.c)
 *
 * M0 tracks pressed notes (auto-positioning + cycling).
 * M1 provides expression control (bend/mod/filter/resonance).
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stdatomic.h>
#include "lvgl.h"
#include "modes/midi_echo.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ── Shared state (extern for synthesizer_app.c + motor_comm.c) ─ */
extern atomic_bool s_m0_manual_override;
extern int   s_held_note_count;
extern int64_t s_last_cycle_us;
extern int64_t s_m0_cycle_dwell_us;
extern int   s_m0_cycle_idx;
extern lv_obj_t *s_fp_engine_label;
extern lv_obj_t *s_fp_pitch_label;

/* ── Public API ────────────────────────────────── */

/** Debug: pin the VU meter at a bar count (0 = back to live audio). */
void freeplay_debug_force_vu(uint8_t level);

/** Set the top chip's patch-name text (handles font/height for long names). */
void freeplay_set_engine_name(const char *name);

/** Send current patch to Board C if changed, update display. */
void freeplay_update(float m0_deg, float m1_deg, int8_t octave);

/** M0 cycling timer check (called from octave poll task). */
void freeplay_cycle_tick(void);

/** Record a key press for M0 tracking + send immediate SET_ANGLE. */
void freeplay_note_on(uint8_t note, int8_t octave);

/** Record a key release for M0 tracking. */
void freeplay_note_off(uint8_t idx);

/** Browse to next patch (AUX2 button). */
void freeplay_patch_next(void);

/** Browse to previous patch. */
void freeplay_patch_prev(void);

/** Get current patch index. */
uint16_t freeplay_get_current_patch(void);

/** Get current patch name string. */
const char *freeplay_get_patch_name(void);

/** Set the current patch index (sync from SFX browser / NVS). */
void freeplay_set_patch(uint16_t fx_id);

/** Poll the pending user-slot patch-arm ack (RAM load on Board C).
 *  The SFX browser calls this while browsing (freeplay_update is
 *  suspended then — without it a live preview would stall half-way). */
void freeplay_sample_poll(void);

/** Repaint the main page's user-slot readout (#id + name).  Called when
 *  the slot-name cache syncs from Board C's load_info.json — the boot
 *  restore paints the chip before the names have arrived. */
void freeplay_refresh_sample_labels(void);

/** AUX3 settings menu: step to the next parameter (BEND / MOD / FILT /
 *  RES / VIB / ATK / DEC / SUS / REL), show the bottom settings strip
 *  and hand M1 to that parameter.  Global across the disc modes
 *  (FREE PLAY / STRUM / ARP). */
void freeplay_menu_next(void);

/** Cycle the disc mode (AUX1 button).
 *  FREE PLAY = M0 note tracker + M1 expression (original behaviour);
 *  STRUM = keys fret silently, M1 (20 detents) strums the held notes;
 *  ARP   = keys fret silently, M1 free-spins to set the arp tempo. */
void freeplay_cycle_disc_mode(void);

/** Disc mode index (0 = FREE PLAY, 1 = STRUM, 2 = ARP).  Non-zero modes
 *  silence the keys — the disc plays the held set instead. */
int freeplay_get_disc_mode(void);

/** Route M1 notch updates (strum triggers in STRUM mode). */
void freeplay_disc_notches(uint8_t m0_notch, uint8_t m1_notch);

/** Replay active Free Play motor overrides after Board B reconnects. */
void freeplay_restore_motor_state(void);

/** MIDI: set one AUX3 sound parameter (PARAM_*, 0..127), as turning its
 *  disc would.  Does not change which parameter AUX3 has selected. */
void freeplay_midi_param(uint8_t param_id, uint8_t value);

/** MIDI: pitch bend, 14-bit, 8192 = centre. */
void freeplay_midi_bend(uint16_t raw);

/** Send MIDI changes still waiting, at most every 20 ms. */
void freeplay_midi_flush(void);

/** MIDI: the patch and sound parameters as they are now. */
void freeplay_midi_snapshot(midi_state_t *out);

/** SysEx editor: a Free Play sound parameter (MD7_SOUND_*, apart from the
 *  octave) in the protocol's units. */
int16_t freeplay_host_get(uint8_t id);

/** SysEx editor: set one, already in range, as its knob would.  Outside Free
 *  Play it is kept and sent on the way back in. */
void freeplay_host_set(uint8_t id, int16_t value);

/* ── UI lifecycle (vibrant Free Play decoration) ── */

/** Create Free Play UI objects under the page (called with LVGL lock held). */
void freeplay_ui_create(lv_obj_t *parent);

/** Show Free Play UI (mode entered). */
void freeplay_ui_enter(void);

/** Hide Free Play UI (mode exited). */
void freeplay_ui_exit(void);

/** Hide/show Free Play's always-visible shared objects (patch chip +
 *  octave label) so other modes sharing PAGE_MAIN can own the space. */
void freeplay_ui_hide_shared(bool hidden);

/** The card changed: re-arm a user sample slot.  Outside Free Play, entering
 *  it does that. */
void freeplay_card_changed(void);

#ifdef __cplusplus
}
#endif
