/* mode_dj_mixer.h — Turntable mode (single WAV/MP3, M1 platter, M0 pitch) */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void dj_mode_enter(void);
void dj_mode_exit(void);

/** True while the deck is playing in the background: the page was left while
 *  a WAV record was playing, so it keeps streaming at the current pitch while
 *  another mode runs on top of it.  MP3 never plays in the background. */
bool dj_mode_bg_playing(void);

/** Stop that background playback (no-op when the page owns the deck).
 *  Called when a mode that shares the SD WAV banks takes over. */
void dj_mode_stop_background(void);
void dj_mode_poll(void);
void dj_mode_handle_aux1(void);   /* next track */
void dj_mode_handle_aux2(void);   /* file browser */
void dj_mode_handle_aux3(void);   /* play / stop */

/* LED guidance state (extra LEDs 14-17): is the file browser open and is
 * the deck currently playing? */
bool dj_led_browser_active(void);
bool dj_led_playing(void);
void dj_mode_handle_key(uint8_t note, bool on);
void dj_mode_handle_notches(uint8_t m0_notch, uint8_t m1_notch);
void dj_mode_update_angles(float m0_deg, float m1_deg, int8_t octave);
void dj_mode_restore_motors(void);
/** The card changed: load the deck's file again, stopped. */
void dj_mode_card_changed(void);

#ifdef __cplusplus
}
#endif
