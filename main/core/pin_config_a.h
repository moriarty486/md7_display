/*
 * pin_config_a.h — Board A hardware pin definitions
 * Multi-ESP32 Synthesizer
 *
 * Board A: LVGL Display + Encoder Knobs + Piano Keyboard + Master I²C
 * Display: NV3007 428×142 via SPI3
 *
 * ALL pin assignments match docs/SYNTHESIZER_ARCHITECTURE.md Section 2.1.
 */
#pragma once

#include "driver/gpio.h"

/* ── POWER SUPPLY (per MD §2.1) ──────────────── */
#define PIN_5V_EN_AMP     4   /* Enable dual NS4150C power supply   */
#define PIN_TFT_3V0_EN    5   /* Enable display 3.0V power supply   */
#define PIN_5V_EN         6   /* Enable MOSFET driver & WS2811 LED   */
#define PIN_AVDD_EN       7   /* Enable ES8388 power supply         */

/* ── NV3007 DISPLAY SPI (per MD §2.1) ────────── */
#define PIN_LCD_MOSI    38   /* SDA_DISPLAY   — MOSI data line       */
#define PIN_LCD_CLK     48   /* SCL_DISPLAY   — Serial clock         */
#define PIN_LCD_CS      47   /* CS_DISPLAY    — Chip select          */
#define PIN_LCD_DC      39   /* RS_DISPLAY    — Data/Command (DC)    */
#define PIN_LCD_RST     40   /* RESET_DISPLAY — Hardware reset       */
#define PIN_LCD_BL      -1   /* Backlight PWM — not wired on this board */

/* ── SHARED I²C BUS (per MD §2.1) ────────────── */
#define PIN_I2C_MASTER_SDA  42
#define PIN_I2C_MASTER_SCL  41
#define I2C_MASTER_PORT     I2C_NUM_1
#define I2C_MASTER_FREQ_HZ  100000   /* 100 kHz (Standard Mode) — matches SW slave timing */

/* ── UART Inter-Board to Board B (UART1) ──────────── */
/* TX=GPIO3 → Board B GPIO16(RX), RX=GPIO46 ← Board B GPIO4(TX) */
/* UART1 is free; console uses USB CDC via UART0 */
#define PIN_UART_B_TX        3
#define PIN_UART_B_RX        46
#define UART_B_PORT          UART_NUM_1
#define UART_B_BAUD_DEFAULT  460800

/* ── UART Inter-Board to Board C (UART2) ──────────── */
/* Reuses former I²C pins: same GPIOs, now UART framing */
/* TX=GPIO42 → Board C GPIO39(RX), RX=GPIO41 ← Board C GPIO38(TX) */
#define PIN_UART_C_TX        42
#define PIN_UART_C_RX        41
#define UART_C_PORT          UART_NUM_2
#define UART_C_BAUD_DEFAULT  460800

/* ── WS2812 LED STRIP (per MD §2.1) ──────────── */
#define PIN_LED_STRIP   8    /* Data line for 14-LED strip */

/* ── ENCODER KNOBS (4) ────────────────────────── */
/* ⚠  Not yet in MD — future hardware; these pin choices avoid all MD-listed pins. */
#define PIN_ENC1_A      -1   /* placeholder */
#define PIN_ENC1_B      -1
#define PIN_ENC2_A      -1
#define PIN_ENC2_B      -1
#define PIN_ENC3_A      -1
#define PIN_ENC3_B      -1
#define PIN_ENC4_A      -1
#define PIN_ENC4_B      -1

/* ── PIANO KEYBOARD (12 keys, per MD §2.1) ───── */
#define PIN_KEY_1       15   /* C   — BUTTON_0  LED14 */
#define PIN_KEY_2       16   /* C#  — BUTTON_1  LED1*/
#define PIN_KEY_3       17   /* D   — BUTTON_2  LED13*/
#define PIN_KEY_4       18   /* D#  — BUTTON_3  LED2*/
#define PIN_KEY_5       9    /* E   — BUTTON_4  LED12*/
#define PIN_KEY_6       10   /* F   — BUTTON_5  LED11*/
#define PIN_KEY_7       11   /* F#  — BUTTON_6  LED3*/
#define PIN_KEY_8       12   /* G   — BUTTON_7  LED10*/
#define PIN_KEY_9       13   /* G#  — BUTTON_8  LED4*/
#define PIN_KEY_10      14   /* A   — BUTTON_9  LED9*/
#define PIN_KEY_11      21   /* A#  — BUTTON_10 LED5*/
#define PIN_KEY_12      2    /* B   — BUTTON_11 LED8*/
#define PIN_BTN_C_HIGH   /* Board C —  LED7*/
#define PIN_BTN_FN       /* Board C —  LED6*/
#define PIN_BTN_AUX1     /* Board C —  NO LED*/
#define PIN_BTN_AUX3     /* Board C —  NO LED*/
#define PIN_BTN_AUX2     /* Board C —  NO LED*/


#define NUM_PIANO_KEYS  12

/* ── BATTERY MONITOR (per MD §2.1) ───────────── */
#define PIN_BAT_ADC     GPIO_NUM_1   /* VOLTAGE_DET — B+ via 3.3k/1k divider */
#define ADC_BAT_CHANNEL ADC_CHANNEL_0
#define BAT_ADC_UNIT    ADC_UNIT_1
#define BAT_ADC_ATTEN   ADC_ATTEN_DB_12
#define BAT_FULL_MV     4200
#define BAT_EMPTY_MV    3000
#define BAT_UPDATE_MS   20
