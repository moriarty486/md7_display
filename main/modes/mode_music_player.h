#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── Music Player mode (single-deck WAV player, no Board B) ──
 *
 * Plays root-directory WAV files from Board C's SD card at native speed
 * with both motors left free-spinning — playback never depends on any
 * Board B movement.  Controls:
 *   AUX1  play / pause     AUX2  stop     AUX3  next track
 *   C key play/pause       C# stop        D next  D# previous
 * EOF advances to the next track automatically (wraps around).
 */

struct _lv_obj_t;

void music_player_mode_enter(void);
void music_player_mode_exit(void);
void music_player_poll(void);
void music_player_handle_aux1(void);   /* play / pause */
void music_player_handle_aux2(void);   /* stop */
void music_player_handle_aux3(void);   /* next track */
void music_player_handle_key(uint8_t note, bool on);
void music_player_page_create(struct _lv_obj_t *parent);

#ifdef __cplusplus
}
#endif
