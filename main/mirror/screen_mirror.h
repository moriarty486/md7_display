/*
 * screen_mirror.h — the MD-7's screen for the SysEx editor (spec §7):
 * SCREEN_STATE (mode, page, highlighted row and the text on screen) and
 * SCREEN_TILE (the pixels, or the objects LVGL draws: screen_draw.h), sent
 * only while a USB host has subscribed.
 *
 * Nothing here may slow the device down.  The LVGL flush only copies the
 * redrawn area into a shadow frame in PSRAM, and only while tiles are on;
 * a priority-1 task encodes and sends.  The stream is capped at SCREEN_RATE
 * bytes a second of the A -> C UART, sends a frame only when the line is idle
 * and nothing else went for SCREEN_QUIET_US, and stops during a card sync
 * and while Board C is away.
 */
#pragma once

#include <stdint.h>

/** Starts the encoder task, which sleeps until a host subscribes. */
void screen_mirror_init(void);

/** MD7_SCREEN_* flags from a SCREEN_SUBSCRIBE (0 stops), on the Board C
 *  receive task.  Asking again with tiles on sends a whole frame again. */
void screen_mirror_subscribe(uint8_t flags);

/** From the LVGL flush callback, before lv_display_flush_ready: the area
 *  (inclusive) and its pixels, RGB565 byte-swapped as LVGL drew them. */
void screen_mirror_flush(int x1, int y1, int x2, int y2, const uint8_t *px);
