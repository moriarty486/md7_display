/*
 * screen_capture.h — LVGL Snapshot → BMP over Serial
 *
 * Takes an lv_snapshot of the active screen, encodes as BMP,
 * and streams it over UART0 as hex-encoded chunks with framing.
 * A Python script on the host side decodes and saves the BMP.
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/** Capture the active LVGL screen and stream as hex-BMP over serial.
 *  Call from any task context. The LVGL lock must NOT be held.
 *  Blocks for ~2-5 seconds while the data is transmitted. */
void screen_capture(void);

#ifdef __cplusplus
}
#endif
