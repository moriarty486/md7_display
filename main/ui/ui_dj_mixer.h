/* ui_dj_mixer.h — single-deck Turntable screen */
#pragma once

#include "lvgl.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
	const char *file;        /* loaded file, or the current selection    */
	bool list_ready;
	bool is_loaded;
	bool is_loading;
	bool is_playing;
	bool transport_on;
	bool at_end;
	uint8_t file_count;
	uint8_t cursor;
	int8_t pitch_pct;        /* -50 … +50                                 */
	float platter_deg;       /* live M1 angle, 0 … 360                    */
	uint32_t current_frame;
	uint32_t total_frames;
	uint32_t sample_rate;    /* Hz; 0 until the deck reports it          */
} dj_mixer_view_t;

void dj_mixer_page_create(lv_obj_t *parent);
void dj_mixer_page_update(const dj_mixer_view_t *view);

#ifdef __cplusplus
}
#endif
