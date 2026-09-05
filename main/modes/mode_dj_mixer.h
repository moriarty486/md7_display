#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void dj_mode_enter(void);
void dj_mode_exit(void);
void dj_mode_poll(void);
void dj_mode_handle_aux(uint8_t deck);
void dj_mode_handle_key(uint8_t note, bool on);
void dj_mode_update_angles(float m0_deg, float m1_deg, int8_t octave);

#ifdef __cplusplus
}
#endif