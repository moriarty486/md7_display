/* ui_dj_mixer.h — compact dual-deck DJ screen */
#pragma once

#include "lvgl.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
	const char *selected[2];
	const char *loaded[2];
	uint8_t file_count;
	bool list_ready;
	uint8_t cursor[2];
	bool is_loaded[2];
	bool is_loading[2];
	bool is_playing[2];
	bool is_held[2];
	uint32_t current_frame[2];
	uint32_t total_frames[2];
	uint8_t crossfader;
	uint8_t master;
	uint8_t eq_tilt;
} dj_mixer_view_t;

void dj_mixer_page_create(lv_obj_t *parent);
void dj_mixer_page_update(const dj_mixer_view_t *view);

#ifdef __cplusplus
}
#endif
