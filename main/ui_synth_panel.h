/*
 * ui_synth_panel.h — Synth Dashboard Panel (POLY-1)
 * Pixel-perfect implementation from Figma design MD-1 (node 9:3)
 * Design: 428×142px dark synth UI with OSC / FILTER / OUTPUT sections
 */
#pragma once
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Create the synth panel as a child of parent.
 *  Intended size: 428×142 (fits 480×320 and larger displays).
 *  Returns the panel object. */
lv_obj_t *ui_synth_panel_create(lv_obj_t *parent);

/** Update dynamic values on the synth panel.
 *  @param cutoff_val   CUTOFF value string (e.g. "CUT 70")
 *  @param reso_val     RESO value string  (e.g. "RES 30")
 *  @param bpm_val      BPM value string   (e.g. "BPM 128")
 *  @param wave_select  Waveform index: 0=SIN, 1=SAW, 2=SQR, 3=TRI
 *  @param volume_pct   Volume knob 0-100
 *  @param cutoff_pct   Cutoff knob 0-100
 *  @param reso_pct     Resonance knob 0-100
 */
void ui_synth_panel_refresh(const char *cutoff_val, const char *reso_val,
                            const char *bpm_val, int wave_select,
                            int volume_pct, int cutoff_pct, int reso_pct);

#ifdef __cplusplus
}
#endif
