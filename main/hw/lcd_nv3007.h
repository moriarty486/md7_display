/*
 * lcd_nv3007.h — NV3007 LCD hardware driver (extracted from synthesizer_app.c)
 *
 * Provides init, reset, SPI transport, and LVGL flush callback
 * for the 428×142 landscape display.  The register sequence must
 * match the vender reference — do not modify blindly.
 */
#pragma once

#include "driver/spi_master.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ── LCD parameters ───────────────────────────── */
#define LCD_HOST      SPI2_HOST
#define LCD_H_RES     428
#define LCD_V_RES     142
#define LCD_SPI_CLK_HZ (40 * 1000 * 1000)  /* 40 MHz — NV3007 max safe */
#define DRAW_BUF_LINES 71                   /* half-screen lines per buffer */
#define DRAW_BUF_SIZE  (LCD_H_RES * DRAW_BUF_LINES * sizeof(uint16_t))  /* ~60 KB */

/* ── SPI device handle (needed by LVGL flush cb) ── */
extern spi_device_handle_t lcd_spi_dev;

/* ── Public API ────────────────────────────────── */

/** Hardware reset sequence (RST pin). */
void lcd_hw_reset(void);

/** Enable all power-supply rails.  Must be called before SPI/LCD init. */
void pwr_supply_init(void);

/** Initialise the SPI bus and attach the LCD device. */
void lcd_spi_init(void);

/** Run the full NV3007 register-init sequence.  Assumes SPI is ready. */
void lcd_raw_init(void);

/** Send a raw command byte (DC=0). */
void lcd_cmd(uint8_t cmd);

/** Send a raw data byte (DC=1). */
void lcd_data(uint8_t data);

/** LVGL display flush callback — registered with lv_display_set_flush_cb(). */
void my_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map);

#ifdef __cplusplus
}
#endif
