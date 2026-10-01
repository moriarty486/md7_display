/*
 * lcd_nv3007.h — NV3007 LCD hardware driver (extracted from synthesizer_app.c)
 *
 * Provides init, reset, and blocking SPI transport for the
 * 428×142 landscape display.  The register sequence must
 * match the vender reference — do not modify blindly.
 */
#pragma once

#include "driver/spi_master.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ── LCD parameters ───────────────────────────── */
#define LCD_HOST      SPI2_HOST
#define LCD_H_RES     428
#define LCD_V_RES     142
#define LCD_SPI_CLK_HZ (80 * 1000 * 1000)  /* 80 MHz — NV3007 handles it; halves
                                            * render transfer time vs 40 MHz */
#define LCD_SPI_CHUNK_SIZE (32 * 1024)      /* bounded polling transfer */
#define DRAW_BUF_LINES 32                   /* strip lines per buffer — kept
                                            * small (~27 KB) so the buffer sits
                                            * in internal DMA RAM; PSRAM-enabled
                                            * builds fragment internal heap, and
                                            * the SPI driver needs internal
                                            * bounce space otherwise. */
#define DRAW_BUF_SIZE  (LCD_H_RES * DRAW_BUF_LINES * sizeof(uint16_t))  /* ~27 KB */

/* ── SPI device handle (needed by LVGL flush cb) ── */
extern spi_device_handle_t lcd_spi_dev;

/* ── Public API ────────────────────────────────── */

/** Hardware reset sequence (RST pin). */
void lcd_hw_reset(void);

/** Prepare board outputs required before SPI/LCD initialization. */
void pwr_supply_init(void);

/** Initialise the SPI bus and attach the LCD device. */
void lcd_spi_init(void);

/** Run the full NV3007 register-init sequence.  Assumes SPI is ready. */
void lcd_raw_init(void);

/** Send a raw command byte (DC=0). */
void lcd_cmd(uint8_t cmd);

/** Send a raw data byte (DC=1). */
void lcd_data(uint8_t data);

/** Send a command followed by 4 parameter bytes (2 SPI transactions). */
void lcd_cmd4(uint8_t cmd, const uint8_t *params);

#ifdef __cplusplus
}
#endif
