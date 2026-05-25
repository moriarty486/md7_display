#ifndef UI_MAIN_BIG_SCREEN_H
#define UI_MAIN_BIG_SCREEN_H
#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>
#include "lvgl.h"

// ------------------------------
// LIFECYCLE
// ------------------------------
void ui_main_big_screen_init(void);
void ui_main_big_screen_load(void);

// ------------------------------
// SETTERS
// ------------------------------
void ui_main_big_screen_app_main_container_header_bar_set_value(int value, uint32_t duration_ms);
void ui_main_big_screen_osc_section_osc_label_osc_text_set_text(const char *text);
void ui_main_big_screen_osc_section_wave_panel_wave_icon_display(void);
void ui_main_big_screen_filter_section_filter_label_filter_text_set_text(const char *text);
void ui_main_big_screen_output_section_output_label_output_text_set_text(const char *text);
void ui_main_big_screen_waveform_buttons_sin_button_sin_button_text_set_text(const char *text);
void ui_main_big_screen_waveform_buttons_saw_button_saw_button_text_set_text(const char *text);
void ui_main_big_screen_waveform_buttons_sqr_button_sqr_button_text_set_text(const char *text);
void ui_main_big_screen_waveform_buttons_tri_button_tri_button_text_set_text(const char *text);
void ui_main_big_screen_filter_knobs_row_cutoff_knob_cutoff_icon_display(void);
void ui_main_big_screen_filter_knobs_row_reso_knob_reso_icon_display(void);
void ui_main_big_screen_filter_values_row_cutoff_val_label_cutoff_value_set_text(const char *text);
void ui_main_big_screen_filter_values_row_reso_val_label_reso_value_set_text(const char *text);
void ui_main_big_screen_output_content_row_volume_knob_volume_icon_display(void);
void ui_main_big_screen_cutoff_knob_cutoff_label_cutoff_text_set_text(const char *text);
void ui_main_big_screen_reso_knob_reso_label_reso_text_set_text(const char *text);
void ui_main_big_screen_volume_knob_volume_label_volume_text_set_text(const char *text);
void ui_main_big_screen_bpm_box_bpm_val_label_bpm_value_set_text(const char *text);
void ui_main_big_screen_bpm_box_bpm_label_bpm_text_set_text(const char *text);

// ------------------------------
// EVENT CALLBACKS
// ------------------------------


#ifdef __cplusplus
}
#endif
#endif
