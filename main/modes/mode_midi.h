/*
 * mode_midi.h — MIDI / USB Out mode (Board A)
 *
 * Owns the transports' on/off state, the MIDI channel and the M0/M1
 * behaviours: the physical law of each knob (detents, spring, clicks) and
 * what it sends to a PC (scroll wheel, horizontal scroll, pointer, CC).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void midi_mode_enter(void);
void midi_mode_exit(void);
/** Refresh the status from Board C and repaint when it changed. */
void midi_mode_poll(void);

/* Inputs */
void midi_mode_handle_key(uint8_t note, bool on);
/* AUX1/AUX2 move the selection, AUX3 cycles the highlighted value.
 * Keys: C/C# = row back/forward, D/D# = value back/forward. */
void midi_mode_handle_aux1(void);
void midi_mode_handle_aux2(void);
void midi_mode_handle_aux3(void);

/** Re-apply the configured motor laws (used when leaving the page or when
 *  Board B came back after a reset). */
void midi_mode_restore_motors(void);

/** Knob → PC fan-out for the rest of the instrument: call with the live
 *  angles while the MIDI page is NOT active. Does nothing when both actions
 *  are Off. */
void midi_mode_hid_pump(float m0_deg, float m1_deg);

/** Switch the USB transport without the knobs (also used by the page's
 *  AUX3 shortcut when the USB row is highlighted). */
void midi_mode_set_usb(bool on);

/** The SysEx editor's view of this page (md7_midi_param_t).  A set that a row
 *  would refuse (a transport while the other is on) or that is out of range
 *  changes nothing.  The USB transport restarts Board C: the caller delays it
 *  until the reply has left. */
int16_t midi_mode_host_get(uint8_t id);
void midi_mode_host_set(uint8_t id, int16_t value);

/** The MIDI channel set on this page, 1..16 (loads it if needed). */
uint8_t midi_mode_channel(void);

/** Highlighted row index (0..MIDI_ROW_COUNT-1); test/debug aid. */
int midi_mode_cursor(void);

/** The PC action configured for a motor (midi_pc_action_t). */
uint8_t midi_mode_pc_action(uint8_t motor);

#ifdef __cplusplus
}
#endif
