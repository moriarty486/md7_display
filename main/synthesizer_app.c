/*
 * synthesizer_app.c — Multi-ESP32 Synthesizer Application (Board A)
 *
 * Refactored from main/lvgl.c. Integrates:
 *   - NV3007 LCD via SPI (verified working init from lvgl.c)
 *   - LVGL v9 display with custom flush callback
 *   - WS2812 LED strip
 *   - I²C master bus (to motor/audio boards)
 *   - I²C connection monitor (Board B & C status)
 *   - Piano keyboard scanner
 *   - Battery monitor
 *
 * LCD / NV3007 code copied verbatim from lvgl.c — do not modify.
 */
#include "synthesizer_app.h"
#include "pin_config_a.h"
#include "i2c_protocol.h"
#include "i2c_master.h"
#include "i2c_connection_monitor.h"
#include "motor_comm.h"
#include "sound_comm.h"
#include "synth_state.h"
#include "piano_keyboard.h"
#include "battery_monitor.h"
#include "ui_components.h"
#include "ui_main_screen.h"
#include "ui_src/include/ui_main_big_screen.h"
#include "ui_synth_panel.h"
#include "screen_capture.h"

/* ESP-IDF */
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "rom/ets_sys.h"

/* LVGL */
#include "lvgl.h"
#include "src/drivers/display/lcd/lv_lcd_generic_mipi.h"

/* Espressif LVGL port (handles lv_tick + lv_timer_handler task) */
#include "esp_lvgl_port.h"

/* WS2812 LED strip */
#include "led_strip.h"

static const char *TAG = "SYNTH";

/* ── LCD parameters (from lvgl.c) ───────────────── */
#define LCD_HOST      SPI2_HOST
#define LCD_H_RES     428
#define LCD_V_RES     142
#define LCD_SPI_CLK_HZ (10 * 1000 * 1000) /* 10 MHz */
#define LED_STRIP_NUM_LEDS 14

/* ── SPI handle (used by the send callbacks) ────── */
static spi_device_handle_t spi_dev;

/* ── LED strip handle ──────────────────────────── */
static led_strip_handle_t s_led_strip = NULL;

/* ── Per-key octave tracking for LED colours ───── */
#define NUM_KEYS            12
static int8_t s_key_octave[NUM_KEYS];  /* octave at press time, or -99 = off */

/* ── UI objects for cross-task updates ─────────── */
static lv_obj_t *s_status_bar = NULL;
static lv_obj_t *s_battery_label = NULL;

/* ── Global synthesis state ────────────────────── */
synth_state_t s_synth_state;

/* ── Forward declarations ────────────────────────── */
static void lcd_hw_reset(void);
static void pwr_supply_init(void);
static void spi_init(void);
static void lcd_raw_init(void);
static void lcd_cmd(uint8_t cmd);
static void lcd_data(uint8_t data);
static void lcd_data_buf(const uint8_t *buf, size_t len);
static void spi_pre_transfer_cb(spi_transaction_t *t);
static void nv3007_send_cmd(lv_display_t *disp, const uint8_t *cmd,
                            size_t cmd_size, const uint8_t *param,
                            size_t param_size);
static void nv3007_send_color(lv_display_t *disp, const uint8_t *cmd,
                              size_t cmd_size, uint8_t *param,
                              size_t param_size);
static void my_flush_cb(lv_display_t *disp, const lv_area_t *area,
                        uint8_t *px_map);
static void led_strip_init_white(void);
static void create_ui(lv_display_t *disp);
static void kb_note_handler(uint8_t note, uint8_t velocity, bool on, void *user_data);
static void bat_level_handler(int mv, int percent, void *user_data);
static void i2c_status_update_task(void *pvParameters);
static void synth_octave_poll_task(void *pvParameters);

/* ================================================================ */
/*  Power supply pin initialization  (from lvgl.c)                  */
/* ================================================================ */
static void pwr_supply_init(void) {
    gpio_config_t pwr_cfg = {
        .pin_bit_mask = (1ULL << PIN_5V_EN_AMP) |
                        (1ULL << PIN_TFT_3V0_EN) | (1ULL << PIN_5V_EN) |
                        (1ULL << PIN_AVDD_EN),
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&pwr_cfg);

    /* Set all power supply pins HIGH */
    gpio_set_level(PIN_5V_EN_AMP, 1);
    gpio_set_level(PIN_TFT_3V0_EN, 1);
    gpio_set_level(PIN_5V_EN, 1);
    gpio_set_level(PIN_AVDD_EN, 1);

    ESP_LOGI(TAG, "Power supply pins initialized (all HIGH)");
}

/* ================================================================ */
/*  WS2812 LED strip init                                          */
/*  WS2812B-2020 (LCSC C965555): reset > 280 us, DMA for glitch-free*/
/* ================================================================ */
static SemaphoreHandle_t s_led_mutex = NULL;

static void led_strip_init_white(void) {
    led_strip_config_t strip_config = {
        .strip_gpio_num = PIN_LED_STRIP,
        .max_leds = LED_STRIP_NUM_LEDS,
        .led_pixel_format = LED_PIXEL_FORMAT_GRB,
        .led_model = LED_MODEL_WS2812,
        .flags.invert_out = false,
    };
    led_strip_rmt_config_t rmt_config = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10 * 1000 * 1000, /* 10 MHz */
        .flags.with_dma = true,  /* DMA prevents IRQ glitches during waveform */
    };
    ESP_ERROR_CHECK(
        led_strip_new_rmt_device(&strip_config, &rmt_config, &s_led_strip));

    s_led_mutex = xSemaphoreCreateMutex();

    /* Set all 14 LEDs to white (R=50, G=50, B=50) */
    for (int i = 0; i < LED_STRIP_NUM_LEDS; i++) {
        led_strip_set_pixel(s_led_strip, i, 50, 50, 50);
    }
    led_strip_refresh(s_led_strip);
    ets_delay_us(300);  /* WS2812B-2020 reset > 280 us */

    ESP_LOGI(TAG, "WS2812 LED strip: all %d LEDs set to WHITE (GPIO %d)",
             LED_STRIP_NUM_LEDS, PIN_LED_STRIP);
}

/* ================================================================ */
/*  Hardware reset  (from lvgl.c)                                   */
/* ================================================================ */
static void lcd_hw_reset(void) {
    gpio_config_t rst_cfg = {
        .pin_bit_mask = 1ULL << PIN_LCD_RST,
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&rst_cfg);

    gpio_set_level(PIN_LCD_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(100));
    gpio_set_level(PIN_LCD_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(120));
    gpio_set_level(PIN_LCD_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(120));
}

/* ================================================================ */
/*  SPI pre-transfer callback – sets DC (RS) line  (from lvgl.c)   */
/* ================================================================ */
static void spi_pre_transfer_cb(spi_transaction_t *t) {
    int dc = (int)(intptr_t)t->user;
    gpio_set_level(PIN_LCD_DC, dc);
}

/* ================================================================ */
/*  SPI bus + device initialisation  (from lvgl.c)                  */
/* ================================================================ */
static void spi_init(void) {
    /* Configure DC (RS) pin as output */
    gpio_config_t dc_cfg = {
        .pin_bit_mask = 1ULL << PIN_LCD_DC,
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&dc_cfg);

    /* Initialise SPI bus */
    const spi_bus_config_t bus_cfg = {
        .mosi_io_num = PIN_LCD_MOSI,
        .miso_io_num = -1,
        .sclk_io_num = PIN_LCD_CLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = LCD_H_RES * LCD_V_RES * 2 + 8,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_HOST, &bus_cfg, SPI_DMA_CH_AUTO));

    /* Attach the LCD as an SPI device */
    const spi_device_interface_config_t dev_cfg = {
        .clock_speed_hz = LCD_SPI_CLK_HZ,
        .mode = 0,
        .spics_io_num = PIN_LCD_CS,
        .queue_size = 7,
        .pre_cb = spi_pre_transfer_cb,
    };
    ESP_ERROR_CHECK(spi_bus_add_device(LCD_HOST, &dev_cfg, &spi_dev));

    ESP_LOGI(TAG, "SPI initialised at %d MHz", (int)(LCD_SPI_CLK_HZ / 1000000));
}

/* ================================================================ */
/*  Raw SPI helpers  (from lvgl.c)                                  */
/* ================================================================ */

/** Send a single command byte (no params) */
static void lcd_cmd(uint8_t cmd) {
    spi_transaction_t t = {
        .length = 8,
        .tx_data = {cmd},
        .flags = SPI_TRANS_USE_TXDATA,
        .user = (void *)0, /* DC=0 command */
    };
    spi_device_polling_transmit(spi_dev, &t);
}

/** Send a single data byte */
static void lcd_data(uint8_t data) {
    spi_transaction_t t = {
        .length = 8,
        .tx_data = {data},
        .flags = SPI_TRANS_USE_TXDATA,
        .user = (void *)1, /* DC=1 data */
    };
    spi_device_polling_transmit(spi_dev, &t);
}

/* ================================================================ */
/*  Platform callbacks for LVGL NV3007 driver  (from lvgl.c)        */
/* ================================================================ */

/**
 * Send a command + optional parameters to the NV3007 (blocking / polling).
 */
static void nv3007_send_cmd(lv_display_t *disp, const uint8_t *cmd,
                            size_t cmd_size, const uint8_t *param,
                            size_t param_size) {
    (void)disp;
    esp_err_t ret;
    spi_transaction_t t;

    /* --- send command byte(s) with DC=0 --- */
    memset(&t, 0, sizeof(t));
    t.length = cmd_size * 8;
    t.tx_buffer = cmd;
    t.user = (void *)0; /* DC=0 → command */
    ret = spi_device_polling_transmit(spi_dev, &t);
    assert(ret == ESP_OK);

    /* --- send parameter byte(s) with DC=1 (if any) --- */
    if (param && param_size > 0) {
        memset(&t, 0, sizeof(t));
        t.length = param_size * 8;
        t.tx_buffer = param;
        t.user = (void *)1; /* DC=1 → data */
        ret = spi_device_polling_transmit(spi_dev, &t);
        assert(ret == ESP_OK);
    }
}

/**
 * Send pixel data to the NV3007 (DMA transfer, non-blocking).
 * Must call lv_display_flush_ready() when the transfer finishes.
 */
static void nv3007_send_color(lv_display_t *disp, const uint8_t *cmd,
                              size_t cmd_size, uint8_t *param,
                              size_t param_size) {
    esp_err_t ret;
    spi_transaction_t t;

    /* --- send command (RAMWR 0x2C) with DC=0 --- */
    memset(&t, 0, sizeof(t));
    t.length = cmd_size * 8;
    t.tx_buffer = cmd;
    t.user = (void *)0;
    ret = spi_device_polling_transmit(spi_dev, &t);
    assert(ret == ESP_OK);

    /* --- send pixel data with DC=1, chunked to stay within SPI DMA limits --- */
#define SPI_MAX_CHUNK 32768 /* 32 KB per transaction */
    size_t remaining = param_size;
    uint8_t *ptr = param;
    while (remaining > 0) {
        size_t chunk = remaining > SPI_MAX_CHUNK ? SPI_MAX_CHUNK : remaining;
        memset(&t, 0, sizeof(t));
        t.length = chunk * 8;
        t.tx_buffer = ptr;
        t.user = (void *)1;
        ret = spi_device_polling_transmit(spi_dev, &t);
        assert(ret == ESP_OK);
        ptr += chunk;
        remaining -= chunk;
    }

    /* Tell LVGL the flush is complete */
    lv_display_flush_ready(disp);
}

/* ================================================================ */
/*  Custom flush callback  (from lvgl.c)                            */
/* ================================================================ */
static void my_flush_cb(lv_display_t *disp, const lv_area_t *area,
                        uint8_t *px_map) {
    /* With MADCTL 0xA0 (MV+MY):
     * SET_COLUMN_ADDRESS → physical rows (after MV swap)
     * SET_PAGE_ADDRESS   → physical columns (after MV swap, offset +12) */
    uint16_t x1 = area->x1;
    uint16_t x2 = area->x2;
    uint16_t y1 =
        area->y1 +
        12;   /* column VRAM offset – no MX mirror, gap is at physical col 0-11 */
    uint16_t y2 = area->y2 + 12;

    /* SET_COLUMN_ADDRESS (0x2A) */
    uint8_t ca_data[4] = {x1 >> 8, x1 & 0xFF, x2 >> 8, x2 & 0xFF};
    nv3007_send_cmd(disp, (uint8_t[]){0x2A}, 1, ca_data, 4);

    /* SET_PAGE_ADDRESS (0x2B) */
    uint8_t pa_data[4] = {y1 >> 8, y1 & 0xFF, y2 >> 8, y2 & 0xFF};
    nv3007_send_cmd(disp, (uint8_t[]){0x2B}, 1, pa_data, 4);

    /* WRITE_MEMORY_START (0x2C) + pixel data */
    size_t len = (area->x2 - area->x1 + 1) * (area->y2 - area->y1 + 1) * 2;
    nv3007_send_color(disp, (uint8_t[]){0x2C}, 1, px_map, len);
}

/* ================================================================ */
/*  Raw NV3007 init sequence  (from lvgl.c — DO NOT MODIFY)        */
/* ================================================================ */
static void lcd_raw_init(void) {
    /* Unlock extended registers */
    lcd_cmd(0xFF);
    lcd_data(0xA5);

    lcd_cmd(0x9A);
    lcd_data(0x08);
    lcd_cmd(0x9B);
    lcd_data(0x08);
    lcd_cmd(0x9C);
    lcd_data(0xB0);
    lcd_cmd(0x9D);
    lcd_data(0x17);
    lcd_cmd(0x9E);
    lcd_data(0xC2);
    lcd_cmd(0x8F);
    lcd_data(0x22);
    lcd_data(0x04);
    lcd_cmd(0x84);
    lcd_data(0x90);
    lcd_cmd(0x83);
    lcd_data(0x7B);
    lcd_cmd(0x85);
    lcd_data(0x4F);

    /* Gamma */
    lcd_cmd(0x6E);
    lcd_data(0x0F);
    lcd_cmd(0x7E);
    lcd_data(0x0F);
    lcd_cmd(0x60);
    lcd_data(0x00);
    lcd_cmd(0x70);
    lcd_data(0x00);
    lcd_cmd(0x6D);
    lcd_data(0x39);
    lcd_cmd(0x7D);
    lcd_data(0x31);
    lcd_cmd(0x61);
    lcd_data(0x0A);
    lcd_cmd(0x71);
    lcd_data(0x0A);
    lcd_cmd(0x6C);
    lcd_data(0x35);
    lcd_cmd(0x7C);
    lcd_data(0x29);
    lcd_cmd(0x62);
    lcd_data(0x0F);
    lcd_cmd(0x72);
    lcd_data(0x0F);
    lcd_cmd(0x68);
    lcd_data(0x4F);
    lcd_cmd(0x78);
    lcd_data(0x45);
    lcd_cmd(0x66);
    lcd_data(0x33);
    lcd_cmd(0x76);
    lcd_data(0x33);
    lcd_cmd(0x6B);
    lcd_data(0x14);
    lcd_cmd(0x7B);
    lcd_data(0x14);
    lcd_cmd(0x63);
    lcd_data(0x09);
    lcd_cmd(0x73);
    lcd_data(0x09);
    lcd_cmd(0x6A);
    lcd_data(0x13);
    lcd_cmd(0x7A);
    lcd_data(0x16);
    lcd_cmd(0x64);
    lcd_data(0x08);
    lcd_cmd(0x74);
    lcd_data(0x08);
    lcd_cmd(0x69);
    lcd_data(0x07);
    lcd_cmd(0x79);
    lcd_data(0x0D);
    lcd_cmd(0x65);
    lcd_data(0x05);
    lcd_cmd(0x75);
    lcd_data(0x05);
    lcd_cmd(0x67);
    lcd_data(0x33);
    lcd_cmd(0x77);
    lcd_data(0x33);
    lcd_cmd(0x6F);
    lcd_data(0x00);
    lcd_cmd(0x7F);
    lcd_data(0x00);

    lcd_cmd(0x50);
    lcd_data(0x00);
    lcd_cmd(0x52);
    lcd_data(0xD6);
    lcd_cmd(0x53);
    lcd_data(0x04);
    lcd_cmd(0x54);
    lcd_data(0x04);
    lcd_cmd(0x55);
    lcd_data(0x1B);
    lcd_cmd(0x56);
    lcd_data(0x1B);

    lcd_cmd(0xA0);
    lcd_data(0x2A);
    lcd_data(0x24);
    lcd_data(0x00);
    lcd_cmd(0xA1);
    lcd_data(0x84);
    lcd_cmd(0xA2);
    lcd_data(0x85);
    lcd_cmd(0xA8);
    lcd_data(0x34);
    lcd_cmd(0xA9);
    lcd_data(0x80);
    lcd_cmd(0xAA);
    lcd_data(0x73);
    lcd_cmd(0xAB);
    lcd_data(0x03);
    lcd_data(0x61);
    lcd_cmd(0xAC);
    lcd_data(0x03);
    lcd_data(0x65);
    lcd_cmd(0xAD);
    lcd_data(0x03);
    lcd_data(0x60);
    lcd_cmd(0xAE);
    lcd_data(0x03);
    lcd_data(0x64);

    lcd_cmd(0xB9);
    lcd_data(0x82);
    lcd_cmd(0xBA);
    lcd_data(0x83);
    lcd_cmd(0xBB);
    lcd_data(0x80);
    lcd_cmd(0xBC);
    lcd_data(0x81);
    lcd_cmd(0xBD);
    lcd_data(0x02);
    lcd_cmd(0xBE);
    lcd_data(0x01);
    lcd_cmd(0xBF);
    lcd_data(0x04);
    lcd_cmd(0xC0);
    lcd_data(0x03);
    lcd_cmd(0xC4);
    lcd_data(0x33);
    lcd_cmd(0xC5);
    lcd_data(0x80);
    lcd_cmd(0xC6);
    lcd_data(0x73);
    lcd_cmd(0xC7);
    lcd_data(0x00);
    lcd_cmd(0xC8);
    lcd_data(0x33);
    lcd_data(0x33);
    lcd_cmd(0xC9);
    lcd_data(0x5B);
    lcd_cmd(0xCA);
    lcd_data(0x5A);
    lcd_cmd(0xCB);
    lcd_data(0x5D);
    lcd_cmd(0xCC);
    lcd_data(0x5C);
    lcd_cmd(0xCD);
    lcd_data(0x33);
    lcd_data(0x33);
    lcd_cmd(0xCE);
    lcd_data(0x5F);
    lcd_cmd(0xCF);
    lcd_data(0x5E);
    lcd_cmd(0xD0);
    lcd_data(0x61);
    lcd_cmd(0xD1);
    lcd_data(0x60);

    lcd_cmd(0xB0);
    lcd_data(0x3A);
    lcd_data(0x3A);
    lcd_data(0x00);
    lcd_data(0x00);
    lcd_cmd(0xB6);
    lcd_data(0x32);
    lcd_cmd(0xB7);
    lcd_data(0x80);
    lcd_cmd(0xB8);
    lcd_data(0x73);

    lcd_cmd(0xE0);
    lcd_data(0x00);
    lcd_cmd(0xE1);
    lcd_data(0x03);
    lcd_data(0x0F);
    lcd_cmd(0xE2);
    lcd_data(0x04);
    lcd_cmd(0xE3);
    lcd_data(0x01);
    lcd_cmd(0xE4);
    lcd_data(0x0E);
    lcd_cmd(0xE5);
    lcd_data(0x01);
    lcd_cmd(0xE6);
    lcd_data(0x19);
    lcd_cmd(0xE7);
    lcd_data(0x10);
    lcd_cmd(0xE8);
    lcd_data(0x10);
    lcd_cmd(0xE9);
    lcd_data(0x21);
    lcd_cmd(0xEA);
    lcd_data(0x12);
    lcd_cmd(0xEB);
    lcd_data(0xD0);
    lcd_cmd(0xEC);
    lcd_data(0x04);
    lcd_cmd(0xED);
    lcd_data(0x07);
    lcd_cmd(0xEE);
    lcd_data(0x07);
    lcd_cmd(0xEF);
    lcd_data(0x09);
    lcd_cmd(0xF0);
    lcd_data(0xD0);
    lcd_cmd(0xF1);
    lcd_data(0x0E);
    lcd_cmd(0xF9);
    lcd_data(0x56);
    lcd_cmd(0xF2);
    lcd_data(0x26);
    lcd_data(0x1B);
    lcd_data(0x0B);
    lcd_data(0x20);
    lcd_cmd(0xEC);
    lcd_data(0x04);

    lcd_cmd(0x35);
    lcd_data(0x00); /* TE on */
    lcd_cmd(0x44);
    lcd_data(0x00);
    lcd_data(0x10);
    lcd_cmd(0x46);
    lcd_data(0x10);

    /* Lock extended registers */
    lcd_cmd(0xFF);
    lcd_data(0x00);

    /* Pixel format: 0x05 = RGB565, 0x06 = RGB666 */
    lcd_cmd(0x3A);
    lcd_data(0x05);

    /* Sleep out */
    lcd_cmd(0x11);
    vTaskDelay(pdMS_TO_TICKS(200));

    /* Display on */
    lcd_cmd(0x29);
    vTaskDelay(pdMS_TO_TICKS(150));

    ESP_LOGI(TAG, "NV3007 LCD initialised");
}

/* ================================================================ */
/*  UI creation                                                     */
/* ── Screen capture one-shot timer callback ──────── */
static void screen_capture_timer_cb(lv_timer_t *t) {
    (void)t;
    screen_capture();
    lv_timer_delete(t);
}

/* ================================================================ */
static void create_ui(lv_display_t *disp) {
    (void)disp;

    /* Synth panel from Figma MD-1 design */
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0a0a0e), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(scr, 0, 0);
    ui_synth_panel_create(lv_scr_act());

    /* One-shot screen capture after 3 seconds */
    static lv_timer_t *cap_timer = NULL;
    cap_timer = lv_timer_create(screen_capture_timer_cb, 3000, NULL);
    (void)cap_timer;
}

/* ================================================================ */
/*  Keyboard callback                                               */
/*  Keypresses are transmitted to Board C via CMD_KEYPRESS_BITS     */
/*  bitmask at scan rate (10 ms) — see piano_keyboard_set_bitmask_  */
/*  sender() in synthesizer_app_init().                             */
/*  This callback is used for local UI / logging only.              */
/* ================================================================ */
/* ── Octave‑to‑RGB helper ─────────────────────── */
static void octave_to_rgb(int8_t octave, uint8_t *r, uint8_t *g, uint8_t *b)
{
    static const struct { uint8_t r, g, b; } oct_colors[] = {
        {  0,  30, 180 },   /* -1: deep blue   */
        { 120, 120, 120 },   /*  0: white        */
        { 180, 180,   0 },   /* +1: yellow       */
        { 200,  60,   0 },   /* +2: orange       */
        { 200,   0,   0 },   /* +3: red          */
    };
    int idx = octave + 1;
    if (idx < 0) idx = 0;
    if (idx > 4) idx = 4;
    *r = oct_colors[idx].r;
    *g = oct_colors[idx].g;
    *b = oct_colors[idx].b;
}

/* ── Physical LED‑strip‑index for each piano key (from pin_config_a.h) ── */
static const int s_key_led_index[NUM_KEYS] = {
    13,  // Key 0: C   → physical LED 14 → strip index 13
     0,  // Key 1: C#  → physical LED 1  → strip index 0
    12,  // Key 2: D   → physical LED 13 → strip index 12
     1,  // Key 3: D#  → physical LED 2  → strip index 1
    11,  // Key 4: E   → physical LED 12 → strip index 11
    10,  // Key 5: F   → physical LED 11 → strip index 10
     2,  // Key 6: F#  → physical LED 3  → strip index 2
     9,  // Key 7: G   → physical LED 10 → strip index 9
     3,  // Key 8: G#  → physical LED 4  → strip index 3
     8,  // Key 9: A   → physical LED 9  → strip index 8
     4,  // Key 10: A# → physical LED 5  → strip index 4
     7,  // Key 11: B  → physical LED 8  → strip index 7
};
#define LED_BTN_FN       5   /* Board C BTN_FN      → physical LED 6  */
#define LED_BTN_C_HIGH   6   /* Board C BTN_C_HIGH  → physical LED 7  */

/* Board C button state (updated by sound_comm RX task) */
bool s_btn_fn_pressed     = false;
bool s_btn_c_high_pressed = false;
int8_t s_btn_c_high_octave = 0;   /* octave locked at press time */

/* ── Refresh all 14 LEDs (called from sound_comm RX task too) ── */
void led_refresh(void)
{
    if (s_led_strip == NULL) return;

    /* Guard against concurrent RMT transmissions from kb_note_handler
     * (piano scan task) and sound_comm_rx_task (CMD_BTN_EVENT). */
    if (s_led_mutex && xSemaphoreTake(s_led_mutex, pdMS_TO_TICKS(10)) != pdTRUE) {
        return;  /* busy — skip this frame, next one will catch up */
    }

    uint8_t cur_r, cur_g, cur_b;
    octave_to_rgb(s_synth_state.current_octave, &cur_r, &cur_g, &cur_b);

    /* Piano keys: pressed → locked colour, unpressed → current octave */
    for (int i = 0; i < NUM_KEYS; i++) {
        int led = s_key_led_index[i];
        if (s_key_octave[i] >= -1) {
            uint8_t kr, kg, kb;
            octave_to_rgb(s_key_octave[i], &kr, &kg, &kb);
            led_strip_set_pixel(s_led_strip, led, kr, kg, kb);
        } else {
            led_strip_set_pixel(s_led_strip, led, cur_r, cur_g, cur_b);
        }
    }

    /* Board C BTN_FN → LED6 (index 5): bright white when pressed, current octave when idle */
    led_strip_set_pixel(s_led_strip, LED_BTN_FN,
        s_btn_fn_pressed ? 200 : cur_r,
        s_btn_fn_pressed ? 200 : cur_g,
        s_btn_fn_pressed ? 200 : cur_b);

    /* Board C BTN_C_HIGH → LED7 (index 6): locks octave at press time */
    if (s_btn_c_high_pressed) {
        uint8_t lr, lg, lb;
        octave_to_rgb(s_btn_c_high_octave, &lr, &lg, &lb);
        led_strip_set_pixel(s_led_strip, LED_BTN_C_HIGH, lr, lg, lb);
    } else {
        led_strip_set_pixel(s_led_strip, LED_BTN_C_HIGH, cur_r, cur_g, cur_b);
    }

    led_strip_refresh(s_led_strip);
    ets_delay_us(300);  /* WS2812B-2020 reset > 280 us */
    if (s_led_mutex) xSemaphoreGive(s_led_mutex);
}

/* ── Keyboard callback ────────────────────────── */
static void kb_note_handler(uint8_t note, uint8_t velocity, bool on, void *user_data)
{
    int idx = (int)note - 60;  /* C4=60 → index 0, B4=71 → index 11 */
    if (idx < 0 || idx >= NUM_KEYS) return;

    if (on) {
        s_key_octave[idx] = s_synth_state.current_octave;
        ESP_LOGI(TAG, "Note ON:  %d  vel %d  oct=%d", note, velocity,
                 s_synth_state.current_octave);
    } else {
        s_key_octave[idx] = -99;  /* off */
        ESP_LOGI(TAG, "Note OFF: %d", note);
    }
    led_refresh();
}

/* ================================================================ */
/*  Battery callback  (runs in battery monitor task)                */
/* ================================================================ */
static void bat_level_handler(int mv, int percent, void *user_data) {
    (void)user_data;
    /* Directly update the cached battery label — bypass the text search.
     * lvgl_port_lock(0) blocks until the LVGL mutex is available, ensuring
     * the update is never dropped (even during long SPI flush operations). */
    if (s_battery_label != NULL && lvgl_port_lock(0)) {
        char buf[32];
        snprintf(buf, sizeof(buf), "BAT: %.2fV %d%%",
                 mv / 1000.0f, percent);
        lv_label_set_text(s_battery_label, buf);
        lv_obj_invalidate(s_battery_label);
        lvgl_port_unlock();
    }
}

/* ================================================================ */
/*  I²C connection status UI update task                            */
/* ================================================================ */
static void i2c_status_update_task(void *pvParameters) {
    (void)pvParameters;
    ESP_LOGI(TAG, "I2C status UI update task started");

    for (;;) {
        i2c_connection_status_t status;
        i2c_connection_monitor_get_status(&status);

        bool motor_ok = (status.motor_board == BOARD_STATUS_CONNECTED);
        bool audio_ok = (status.audio_board == BOARD_STATUS_CONNECTED);

        if (s_status_bar != NULL && lvgl_port_lock(0)) {
            ui_status_bar_update_i2c(s_status_bar, motor_ok, audio_ok);
            lvgl_port_unlock();
        }

        vTaskDelay(pdMS_TO_TICKS(500));
    }
}

/* ================================================================ */
/*  LED strip refresh — called by key handler + octave poll         */
/*  LEDs 0‑11: per-key colour (locked at press-time octave)         */
/*  LEDs 12‑13: always show current octave (for new keys)           */
/* ================================================================ */

/* ================================================================ */
/*  Octave poll task — watches for Board B knob changes             */
/* ================================================================ */
static void synth_octave_poll_task(void *pvParameters)
{
    (void)pvParameters;
    ESP_LOGI(TAG, "Octave poll task started (50 ms interval)");

    /* Init per‑key state and set initial LED colours */
    for (int i = 0; i < NUM_KEYS; i++) s_key_octave[i] = -99;
    led_refresh();

    for (;;) {
        synth_state_poll_octave(&s_synth_state);
        led_refresh();
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

/* ================================================================ */
/*  Public API                                                      */
/* ================================================================ */
void synthesizer_app_show_page(synthesizer_page_t page) {
    ESP_LOGI(TAG, "show_page: %d", (int)page);
    /* TODO: implement page switching */
    (void)page;
}

void synthesizer_app_run(void) {
    /* LVGL runs in its own task spawned by lvgl_port_init() */
    ESP_LOGI(TAG, "synthesizer_app_run (no-op, LVGL task handles UI)");
}

esp_err_t synthesizer_app_init(void) {
    esp_err_t ret;

    /* 1. Hardware reset (before power supply, as in lvgl.c) */
    ESP_LOGI(TAG, "Hardware reset");
    lcd_hw_reset();

    /* 2. Power supply */
    ESP_LOGI(TAG, "Initialising power supply pins");
    pwr_supply_init();

    /* 3. SPI */
    ESP_LOGI(TAG, "Initialising SPI bus @ %d Hz", LCD_SPI_CLK_HZ);
    spi_init();

    /* 4. LVGL port — spawns dedicated LVGL task */
    ESP_LOGI(TAG, "Initialising LVGL port");
    lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    port_cfg.task_stack = 16384;  /* increased for figma2lvgl nested widgets */
    ESP_ERROR_CHECK(lvgl_port_init(&port_cfg));

    ESP_LOGI(TAG, "Creating LVGL display (428x142 landscape, 180° rotated)");

    if (lvgl_port_lock(0)) {
        /* Run vendor init first */
        ESP_LOGI(TAG, "Running vendor init sequence");
        lcd_raw_init();

        /* MADCTL 0xA0 (MV+MY) for landscape rotated 180° from 0x60.
         * 0x60 = MV+MX (original), 0xA0 = V+MY (flipped both axes). */
        lcd_cmd(0x36);
        lcd_data(0xA0);

        /* Create bare LVGL display — no MIPI driver event callbacks,
         * so set_rotation only does software pixel reorder, not MADCTL. */
        lv_display_t *disp = lv_display_create(LCD_H_RES, LCD_V_RES);

        lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565_SWAPPED);

        /* Full-screen buffer for software rotation */
        size_t buf_size = LCD_H_RES * LCD_V_RES * sizeof(uint16_t);
        void *buf1 =
            heap_caps_malloc(buf_size, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        assert(buf1 != NULL);
        lv_display_set_buffers(disp, buf1, NULL, buf_size,
                               LV_DISPLAY_RENDER_MODE_FULL);

        /* Custom flush callback with gap offset baked in */
        lv_display_set_flush_cb(disp, my_flush_cb);

        /* Software-only 180° rotation — MADCTL stays at 0xA0 */
        lv_display_set_rotation(disp, LV_DISPLAY_ROTATION_0);

        create_ui(disp);
        lvgl_port_unlock();
    }

    /* 5. I²C master */
    ret = i2c_master_init(I2C_MASTER_PORT, PIN_I2C_MASTER_SDA, PIN_I2C_MASTER_SCL,
                          I2C_MASTER_FREQ_HZ);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "I²C init failed: %s", esp_err_to_name(ret));
        return ret;
    }

    /* 6. Sound engine comm (I²C → Board C) */
    ret = sound_comm_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Sound comm init failed: %s", esp_err_to_name(ret));
    }

    /* 7. LED strip */
    led_strip_init_white();

    /* 8. Piano keyboard */
    ret = piano_keyboard_init(kb_note_handler, NULL);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "keyboard init failed: %s", esp_err_to_name(ret));
    }

    /* Register fire-and-forget bitmask sender for responsive keypress */
    piano_keyboard_set_bitmask_sender(sound_comm_send_keypress_bits);
    ESP_LOGI(TAG, "Keypress bitmask sender registered");

    /* 8. Battery monitor */
    ret = battery_monitor_init(bat_level_handler, NULL);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "battery monitor init failed: %s", esp_err_to_name(ret));
    }

    /* 9. Motor comm (UART to Board B) */
    ret = motor_comm_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Motor comm init failed: %s", esp_err_to_name(ret));
    }

    /* 10. Connection monitor (UART→B, I²C→C) */
    ret = i2c_connection_monitor_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "I2C connection monitor init failed: %s", esp_err_to_name(ret));
    }

    /* 11. Start connection status UI update task */
    xTaskCreate(i2c_status_update_task, "i2c_status_ui", 4096, NULL, 3, NULL);

    /* 12. Initialise synth state and start octave poll task */
    synth_state_init(&s_synth_state);
    xTaskCreate(synth_octave_poll_task, "octave_poll", 4096, NULL, 4, NULL);
    ESP_LOGI(TAG, "Synth state initialised, octave poll task started");

    ESP_LOGI(TAG, "========================================");
    ESP_LOGI(TAG, "  Synthesizer app initialised OK");
    ESP_LOGI(TAG, "========================================");

    return ESP_OK;
}

/* ── ESP-IDF entry point ────────────────────────── */
void app_main(void) {
    ESP_LOGI(TAG, "Starting Synthesizer Application...");
    esp_err_t ret = synthesizer_app_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Init failed: %s", esp_err_to_name(ret));
        return;
    }
    /* lvgl_port_init() runs LVGL in its own task — main task returns to idle. */
}