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
/* Per-mode handler forward decls (needed by motor_table.h callbacks) */
static void mode_freeplay_angles(float m0, float m1, int8_t oct);
static void mode_chord_notches(uint8_t m0n, uint8_t m1n);
static void mode_sampler_notches(uint8_t m0n, uint8_t m1n);
static void mode_settings_notches(uint8_t m0n, uint8_t m1n);
static void sampler_mode_enter(void);
#include "motor_table.h"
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
#include "screen_capture.h"

/* Custom fonts */
LV_FONT_DECLARE(md7_boot);

/* ESP-IDF */
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "nvs_flash.h"
#include "nvs.h"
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
#include <math.h>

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

/* ── Free Play mode overlay (Phase 1.2) ─────────── */
static lv_obj_t *s_fp_engine_label = NULL;
static lv_obj_t *s_fp_octave_label = NULL;
static lv_obj_t *s_fp_pitch_label  = NULL;
/* ── AMY stock patch names (auto-generated from patches.h) ── */
#include "patch_names.h"
#define NUM_PATCHES  258

/* Current patch index (0-257) browsed via buttons */
static uint16_t s_current_patch = 0;     /* 0-257 */
static int16_t  s_last_sound_fx  = -1;   /* for engine change detection */

/* ── M0 auto-positioning state (note-tracking) ── */
static bool     s_m0_auto_active     = false;  /* Board B is auto-positioning */
bool            s_m0_manual_override = false;  /* user grabbed knob (extern in motor_comm.c) */
static int      s_held_note_count    = 0;
static uint8_t  s_held_midi_notes[12] = {0};   /* MIDI notes currently held (0=empty) */
static int64_t  s_last_key_activity_us = 0;
static int64_t  s_m0_cycle_dwell_us    = 300000;   /* 0.3s per position — enough for motor transit */
static int      s_m0_cycle_idx         = 0;
static int64_t  s_last_cycle_us        = -1;       /* timestamp of last cycle advance */
#define M0_IDLE_TIMEOUT_US  3000000  /* 3s idle → reset auto-positioning */

/* ── M1 expression role state ── */
typedef enum { M1_BEND=0, M1_MOD, M1_FILTER, M1_RES, M1_ROLE_COUNT } m1_role_t;
static m1_role_t s_m1_role = M1_BEND;
static const char *s_m1_role_names[M1_ROLE_COUNT] = {
    "BEND", "MOD", "FILTER", "RES"
};
static uint8_t s_m1_value = 0;  /* 0-127, for display bar */

/* ── Mode display label (on main screen) ───────── */
static lv_obj_t *s_mode_label = NULL;

/* ── Chord mode overlay (Phase 2) ──────────────── */
static lv_obj_t *s_chord_label = NULL;
static uint8_t  s_chord_quality = 0;    /* chord quality (0-7), from M0 */
static int8_t   s_chord_octave  = 0;    /* octave shift, from M1 */
static bool     s_chord_active  = false; /* currently sounding */
static uint8_t  s_last_chord_root = 0;  /* root of last played chord (from key) */

/* ── Sampler mode state ────────────────────────── */
static uint8_t  s_sampler_bank   = 0;   /* current slot (0-3) for legacy compat */
static int8_t   s_sampler_octave = 0;
static char     s_sampler_file[SD_FILENAME_MAX] = {0};   /* loaded SF2/WAV filename */
static char     s_sampler_preset_name[21] = {0};         /* loaded preset name */

/* Sampler UI flow: browse → pick preset → loading → play */
typedef enum { SAMPLER_UI_BROWSE, SAMPLER_UI_PICK_PRESET,
               SAMPLER_UI_LOADING, SAMPLER_UI_PLAY } sampler_ui_t;
static sampler_ui_t s_sampler_ui = SAMPLER_UI_BROWSE;
static uint8_t  s_sampler_preset_count = 0;
static uint8_t  s_sampler_preset_idx[4] = {0};
static char     s_sampler_preset_names[4][21] = {{0}};
static int      s_sampler_preset_cursor = 0;

/* ── SD file explorer state ───────────────────── */
static bool       s_file_explorer_active = false;
static bool       s_file_list_loaded     = false;
static sd_file_info_t s_file_entries[SD_RESP_QUEUE_MAX];
static int        s_file_count           = 0;
static int        s_file_cursor          = 0;
static bool       s_file_load_pending    = false;

/* ── Retry state for preset list / load requests ── */
static int64_t    s_sampler_req_time     = 0;    /* esp_timer_get_time() when sent */
static int        s_sampler_req_retries  = 0;
static uint8_t    s_sampler_load_idx     = 0;    /* file_idx for load retry */
#define SAMPLER_REQ_TIMEOUT_MS  800
#define SAMPLER_REQ_MAX_RETRIES 3

/* ── Boot logo label (for progress animation) ─── */
static lv_obj_t *s_boot_logo = NULL;
static lv_obj_t *s_boot_bar  = NULL;

/* Helper: update boot progress bar (thread-safe, skips if no lock) */
static void boot_bar_set(int pct) {
    if (!s_boot_bar) return;
    if (lvgl_port_lock(pdMS_TO_TICKS(100))) {
        lv_bar_set_value(s_boot_bar, pct, LV_ANIM_ON);
        lvgl_port_unlock();
    }
}

/* ── Global synthesis state ────────────────────── */
synth_state_t s_synth_state;

/* ── Mode & page state (Phase 0.3) ─────────────── */
static synth_mode_t     s_current_mode = SYNTH_MODE_FREE_PLAY;
static synth_mode_t     s_prev_mode    = SYNTH_MODE_FREE_PLAY; /* for settings exit */
static lv_obj_t        *s_page_objs[PAGE_COUNT] = { NULL };
static synthesizer_page_t s_current_page = PAGE_MAIN;

/* ── Fn key state for mode switching ───────────── */
static bool     s_fn_long_press_pending = false;
static uint32_t s_fn_press_start_ms     = 0;
#define FN_LONG_PRESS_MS   800   /* hold duration for settings toggle */
#define FN_COOLDOWN_MS     300   /* debounce after mode switch */
static uint32_t s_mode_switch_cooldown_ms = 0;

/* ── Settings navigation state ─────────────────── */
static int      s_settings_cursor = 0;
static bool     s_settings_editing = false;  /* true = editing a value */
#define SETTINGS_ITEM_COUNT  5
static const char *s_settings_names[SETTINGS_ITEM_COUNT] = {
    "Bluetooth", "LED Bright", "Speaker Vol", "HP Volume", "Calibration"
};
static lv_obj_t *s_settings_labels[SETTINGS_ITEM_COUNT] = { NULL };
static lv_obj_t *s_settings_title = NULL;

/* ── Settings motor tracking ───────────────────── */
static int s_last_m0_detent = -1;
static int s_last_m1_detent = -1;

/* ── Settings values ────────────────────────────── */
static uint8_t s_setting_speaker_vol = 80;  /* 0-100% */
static uint8_t s_setting_hp_vol     = 60;  /* 0-100% */
static uint8_t s_setting_brightness = 80;  /* 0-100% */
static bool    s_calibration_active = false;  /* true = motors free, user positioning */
static bool    s_calibration_saving = false;  /* true = confirming */

/* ── Forward declarations ────────────────────────── */
static void lcd_hw_reset(void);
static void pwr_supply_init(void);
static void spi_init(void);
static void lcd_raw_init(void);
static void lcd_cmd(uint8_t cmd);
static void lcd_data(uint8_t data);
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

/* Phase 0.3 forward declarations */
static void fn_key_state_update(bool pressed);
static void settings_nav_up(void);
static void settings_nav_down(void);
static void settings_nav_select(void);
static void settings_refresh_ui(void);
static void fn_key_poll(void);
static void chord_update(float m0_deg, float m1_deg);
static void chord_note_on(uint8_t note, uint8_t velocity);
static void chord_note_off(void);

/* Freeplay patch browsing */
static void freeplay_patch_next(void);
static void freeplay_patch_prev(void);

/* M0/M1 helpers */
static void m0_update_position(uint8_t note, int8_t octave);
static void m0_update_cycling(void);
static void m1_cycle_role(void);
static uint16_t key_octave_to_centideg(uint8_t note, int8_t octave);

/* ================================================================ */
/*  Power supply pin initialization  (from lvgl.c)                  */
/* ================================================================ */
static void pwr_supply_init(void) {
    /* Drive LED data line LOW before power-up — prevents WS2812
     * from latching floating-line noise as colour data.         */
    gpio_config_t led_cfg = {
        .pin_bit_mask = 1ULL << PIN_LED_STRIP,
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&led_cfg);
    gpio_set_level(PIN_LED_STRIP, 0);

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

    /* All LEDs off during boot — lit after init complete */
    for (int i = 0; i < LED_STRIP_NUM_LEDS; i++) {
        led_strip_set_pixel(s_led_strip, i, 0, 0, 0);
    }
    led_strip_refresh(s_led_strip);
    ets_delay_us(300);  /* WS2812B-2020 reset > 280 us */

    ESP_LOGI(TAG, "WS2812 LED strip: all %d LEDs OFF (GPIO %d)",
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

    /* Synth panel from Figma MD-1 design (PAGE_MAIN) */
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0a0a0e), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(scr, 0, 0);

    /* PAGE_BOOT — splash screen shown during init */
    s_page_objs[PAGE_BOOT] = lv_obj_create(scr);
    lv_obj_set_size(s_page_objs[PAGE_BOOT], LCD_H_RES, LCD_V_RES);
    lv_obj_set_pos(s_page_objs[PAGE_BOOT], 0, 0);
    lv_obj_set_style_bg_color(s_page_objs[PAGE_BOOT], lv_color_hex(0x0a0a0e), 0);
    lv_obj_set_style_bg_opa(s_page_objs[PAGE_BOOT], LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_page_objs[PAGE_BOOT], 0, 0);
    {
        s_boot_logo = lv_label_create(s_page_objs[PAGE_BOOT]);
        lv_label_set_text(s_boot_logo, "MD-7");
        lv_obj_set_style_text_font(s_boot_logo, &md7_boot, 0);
        lv_obj_set_style_text_letter_space(s_boot_logo, 1, 0);
        lv_obj_set_style_text_color(s_boot_logo, lv_color_hex(0x00FFCC), 0);
        lv_obj_align(s_boot_logo, LV_ALIGN_CENTER, 0, -20);

        /* Progress bar below logo */
        s_boot_bar = lv_bar_create(s_page_objs[PAGE_BOOT]);
        lv_obj_set_size(s_boot_bar, 200, 4);
        lv_obj_align(s_boot_bar, LV_ALIGN_CENTER, 0, 14);
        lv_bar_set_range(s_boot_bar, 0, 100);
        lv_bar_set_value(s_boot_bar, 0, LV_ANIM_OFF);
        /* Visible empty-state: grey track, teal fill, thin border */
        lv_obj_set_style_bg_color(s_boot_bar, lv_color_hex(0x333333), LV_PART_MAIN);
        lv_obj_set_style_bg_color(s_boot_bar, lv_color_hex(0xCCCCCC), LV_PART_INDICATOR);
        lv_obj_set_style_border_width(s_boot_bar, 1, 0);
        lv_obj_set_style_border_color(s_boot_bar, lv_color_hex(0x555555), 0);
    }

    /* PAGE_MAIN — synth panel (hidden until init complete) */
    s_page_objs[PAGE_MAIN] = lv_obj_create(scr);
    lv_obj_set_size(s_page_objs[PAGE_MAIN], LCD_H_RES, LCD_V_RES);
    lv_obj_set_pos(s_page_objs[PAGE_MAIN], 0, 0);
    lv_obj_set_style_bg_opa(s_page_objs[PAGE_MAIN], LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_page_objs[PAGE_MAIN], 0, 0);
    lv_obj_set_style_pad_all(s_page_objs[PAGE_MAIN], 0, 0);
    lv_obj_add_flag(s_page_objs[PAGE_MAIN], LV_OBJ_FLAG_HIDDEN);  /* hidden until init done */

    /* Phase 1.2: Free Play dynamic overlay (no old Figma UI) */
    s_fp_engine_label = lv_label_create(s_page_objs[PAGE_MAIN]);
    lv_label_set_text(s_fp_engine_label, "Engine: --");
    lv_obj_set_style_text_color(s_fp_engine_label, lv_color_hex(0x00FF88), 0);
    lv_obj_set_pos(s_fp_engine_label, 4, 4);

    s_fp_octave_label = lv_label_create(s_page_objs[PAGE_MAIN]);
    lv_label_set_text(s_fp_octave_label, "Oct: 0");
    lv_obj_set_style_text_color(s_fp_octave_label, lv_color_hex(0x8888FF), 0);
    lv_obj_set_pos(s_fp_octave_label, 4, LCD_V_RES - 18);

    s_fp_pitch_label = lv_label_create(s_page_objs[PAGE_MAIN]);
    lv_label_set_text(s_fp_pitch_label, "Bend: --");
    lv_obj_set_style_text_color(s_fp_pitch_label, lv_color_hex(0xFFAA00), 0);
    lv_obj_set_pos(s_fp_pitch_label, LCD_H_RES - 100, LCD_V_RES - 18);

    /* Mode indicator — top-right corner of main screen */
    s_mode_label = lv_label_create(s_page_objs[PAGE_MAIN]);
    lv_label_set_text(s_mode_label, "Free Play");
    lv_obj_set_style_text_color(s_mode_label, lv_color_hex(0x00FF88), 0);
    lv_obj_set_pos(s_mode_label, LCD_H_RES - 100, 4);

    /* Chord display — center of main screen (Phase 2) */
    s_chord_label = lv_label_create(s_page_objs[PAGE_MAIN]);
    lv_label_set_text(s_chord_label, "");
    lv_obj_set_style_text_color(s_chord_label, lv_color_hex(0x4488FF), 0);
    lv_obj_add_flag(s_chord_label, LV_OBJ_FLAG_HIDDEN);
    lv_obj_center(s_chord_label);

    /* PAGE_EFFECTS — effects config page (placeholder) */
    s_page_objs[PAGE_EFFECTS] = lv_obj_create(scr);
    lv_obj_set_size(s_page_objs[PAGE_EFFECTS], LCD_H_RES, LCD_V_RES);
    lv_obj_set_pos(s_page_objs[PAGE_EFFECTS], 0, 0);
    lv_obj_set_style_bg_color(s_page_objs[PAGE_EFFECTS], lv_color_hex(0x0a0a0e), 0);
    lv_obj_set_style_bg_opa(s_page_objs[PAGE_EFFECTS], LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_page_objs[PAGE_EFFECTS], 0, 0);
    lv_obj_add_flag(s_page_objs[PAGE_EFFECTS], LV_OBJ_FLAG_HIDDEN);
    {
        lv_obj_t *label = lv_label_create(s_page_objs[PAGE_EFFECTS]);
        lv_label_set_text(label, "Effects");
        lv_obj_set_style_text_color(label, lv_color_hex(0xFFFFFF), 0);
        lv_obj_center(label);
    }

    /* PAGE_MOTOR_ASSIGN — motor assignment page (placeholder) */
    s_page_objs[PAGE_MOTOR_ASSIGN] = lv_obj_create(scr);
    lv_obj_set_size(s_page_objs[PAGE_MOTOR_ASSIGN], LCD_H_RES, LCD_V_RES);
    lv_obj_set_pos(s_page_objs[PAGE_MOTOR_ASSIGN], 0, 0);
    lv_obj_set_style_bg_color(s_page_objs[PAGE_MOTOR_ASSIGN], lv_color_hex(0x0a0a0e), 0);
    lv_obj_set_style_bg_opa(s_page_objs[PAGE_MOTOR_ASSIGN], LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_page_objs[PAGE_MOTOR_ASSIGN], 0, 0);
    lv_obj_add_flag(s_page_objs[PAGE_MOTOR_ASSIGN], LV_OBJ_FLAG_HIDDEN);
    {
        lv_obj_t *label = lv_label_create(s_page_objs[PAGE_MOTOR_ASSIGN]);
        lv_label_set_text(label, "Motor Assign");
        lv_obj_set_style_text_color(label, lv_color_hex(0xFFFFFF), 0);
        lv_obj_center(label);
    }

    /* PAGE_SETTINGS — scrollable settings list (Phase 1.1) */
    s_page_objs[PAGE_SETTINGS] = lv_obj_create(scr);
    lv_obj_set_size(s_page_objs[PAGE_SETTINGS], LCD_H_RES, LCD_V_RES);
    lv_obj_set_pos(s_page_objs[PAGE_SETTINGS], 0, 0);
    lv_obj_set_style_bg_color(s_page_objs[PAGE_SETTINGS], lv_color_hex(0x0a0a0e), 0);
    lv_obj_set_style_bg_opa(s_page_objs[PAGE_SETTINGS], LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_page_objs[PAGE_SETTINGS], 0, 0);
    lv_obj_set_style_pad_all(s_page_objs[PAGE_SETTINGS], 4, 0);
    lv_obj_add_flag(s_page_objs[PAGE_SETTINGS], LV_OBJ_FLAG_HIDDEN);
    {
        /* Title bar */
        s_settings_title = lv_label_create(s_page_objs[PAGE_SETTINGS]);
        lv_label_set_text(s_settings_title, "DiskL:choose  DiskR:value  Fn:exit");
        lv_obj_set_style_text_color(s_settings_title, lv_color_hex(0x888888), 0);
        lv_obj_set_pos(s_settings_title, 4, 2);

        /* 6 scrollable item labels */
        for (int i = 0; i < SETTINGS_ITEM_COUNT; i++) {
            s_settings_labels[i] = lv_label_create(s_page_objs[PAGE_SETTINGS]);
            char buf[128];
            snprintf(buf, sizeof(buf), "  %s", s_settings_names[i]);
            lv_label_set_text(s_settings_labels[i], buf);
            lv_obj_set_style_text_color(s_settings_labels[i], lv_color_hex(0xAAAAAA), 0);
            lv_obj_set_pos(s_settings_labels[i], 4, 22 + i * 24);
        }
        /* Enable recolor on calibration label for yellow "C" */
        lv_label_set_recolor(s_settings_labels[4], true);
    }

    s_current_page = PAGE_BOOT;

    /* One-shot screen capture after 3 seconds — disabled for now */
    // static lv_timer_t *cap_timer = NULL;
    // cap_timer = lv_timer_create(screen_capture_timer_cb, 3000, NULL);
    // (void)cap_timer;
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
        { 100,   0, 100 },   /* -2: purple       */
        {  0,  30, 180 },   /* -1: deep blue     */
        { 120, 120, 120 },   /*  0: white        */
        { 180, 180,   0 },   /* +1: yellow       */
        { 200,  60,   0 },   /* +2: orange       */
        { 200,   0,   0 },   /* +3: red          */
    };
    int idx = octave + 2;  /* shift: octave -2 → idx 0 */
    if (idx < 0) idx = 0;
    if (idx > 5) idx = 5;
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
bool s_btn_aux1_pressed   = false;
bool s_btn_aux2_pressed   = false;
bool s_btn_aux3_pressed   = false;
int8_t s_btn_c_high_octave = 0;   /* octave locked at press time */

/* ── LED brightness control (0-100%) ───────────── */
static uint8_t s_led_brightness = 80;

static inline void led_set_scaled(uint8_t idx, uint8_t r, uint8_t g, uint8_t b) {
    led_strip_set_pixel(s_led_strip, idx,
        (uint8_t)((uint16_t)r * s_led_brightness / 100),
        (uint8_t)((uint16_t)g * s_led_brightness / 100),
        (uint8_t)((uint16_t)b * s_led_brightness / 100));
}

/* ── Boot state ────────────────────────────────── */
static bool s_boot_done = false;  /* true after init complete, LEDs stay dim until then */

/* ── Refresh all 14 LEDs (called from sound_comm RX task too) ── */
void led_refresh(void)
{
    if (s_led_strip == NULL) return;

    /* Dim during boot — don't light up until init complete */
    if (!s_boot_done) {
        if (s_led_mutex && xSemaphoreTake(s_led_mutex, pdMS_TO_TICKS(10)) != pdTRUE) return;
        for (int i = 0; i < LED_STRIP_NUM_LEDS; i++) {
            led_strip_set_pixel(s_led_strip, i, 0, 0, 0);
        }
        led_strip_refresh(s_led_strip);
        ets_delay_us(300);
        if (s_led_mutex) xSemaphoreGive(s_led_mutex);
        return;
    }

    /* Settings mode: special LED states per cursor item */
    if (s_current_mode == SYNTH_MODE_SETTINGS) {
        if (s_led_mutex && xSemaphoreTake(s_led_mutex, pdMS_TO_TICKS(10)) != pdTRUE) return;

        if (s_settings_cursor == 1 && !s_calibration_active) {
            /* LED Bright preview: all LEDs at selected brightness (white) */
            uint8_t b = s_setting_brightness * 255 / 100;
            for (int i = 0; i < LED_STRIP_NUM_LEDS; i++) {
                led_strip_set_pixel(s_led_strip, i, b, b, b);
            }
        } else if (s_settings_cursor == 4 && !s_calibration_active) {
            /* Calibration prompt: C_HIGH LED yellow */
            for (int i = 0; i < LED_STRIP_NUM_LEDS; i++) {
                led_strip_set_pixel(s_led_strip, i, 0, 0, 0);
            }
            led_strip_set_pixel(s_led_strip, LED_BTN_C_HIGH, 255, 255, 0);
        } else {
            /* Other settings items: all off */
            for (int i = 0; i < LED_STRIP_NUM_LEDS; i++) {
                led_strip_set_pixel(s_led_strip, i, 0, 0, 0);
            }
        }

        led_strip_refresh(s_led_strip);
        ets_delay_us(300);
        if (s_led_mutex) xSemaphoreGive(s_led_mutex);
        return;
    }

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
            led_set_scaled(led, kr, kg, kb);
        } else {
            led_set_scaled(led, cur_r, cur_g, cur_b);
        }
    }

    /* Board C BTN_FN → LED6 (index 5) */
    led_set_scaled(LED_BTN_FN,
        s_btn_fn_pressed ? 200 : cur_r,
        s_btn_fn_pressed ? 200 : cur_g,
        s_btn_fn_pressed ? 200 : cur_b);

    /* Board C BTN_C_HIGH → LED7 (index 6) */
    if (s_btn_c_high_pressed) {
        uint8_t lr, lg, lb;
        octave_to_rgb(s_btn_c_high_octave, &lr, &lg, &lb);
        led_set_scaled(LED_BTN_C_HIGH, lr, lg, lb);
    } else {
        led_set_scaled(LED_BTN_C_HIGH, cur_r, cur_g, cur_b);
    }

    led_strip_refresh(s_led_strip);
    ets_delay_us(300);  /* WS2812B-2020 reset > 280 us */
    if (s_led_mutex) xSemaphoreGive(s_led_mutex);
}

/* ── Keyboard callback ────────────────────────── */
static void kb_note_handler(uint8_t note, uint8_t velocity, bool on, void *user_data)
{
    (void)velocity;
    (void)user_data;

    int idx = (int)note - 60;  /* C4=60 → index 0, B4=71 → index 11 */
    if (idx < 0 || idx >= NUM_KEYS) return;

    /* ── Settings mode: keys muted, motors control menus ── */
    if (s_current_mode == SYNTH_MODE_SETTINGS) {
        return;  /* no sound in settings */
    }

    /* ── Chord mode: any key triggers the selected chord ── */
    if (s_current_mode == SYNTH_MODE_CHORD) {
        static int s_chord_key_count = 0;
        if (on) {
            if (s_chord_key_count == 0) chord_note_on(note, velocity);
            s_chord_key_count++;
        } else {
            if (s_chord_key_count > 0) s_chord_key_count--;
            if (s_chord_key_count == 0) chord_note_off();
        }
        led_refresh();
        return;
    }

    /* ── Normal note handling (Free Play / Looper / Beat) ── */
    if (on) {
        int8_t oct = s_synth_state.current_octave;  /* read once, atomic */
        s_key_octave[idx] = oct;

        /* ── M0 note-tracking ── */
        int midi_note = (int)note + (int)oct * 12;
        if (midi_note < 0) midi_note = 0;
        if (midi_note > 127) midi_note = 127;

        ESP_LOGI(TAG, "Note ON: %d vel %d oct=%d midi=%d ang=%.1f°",
                 note, velocity, oct, midi_note,
                 (double)(key_octave_to_centideg(note, oct) / 100.0));

        /* Add to held notes list — use raw key index (0-11), not octave-shifted.
         * This ensures note-off always finds the match regardless of
         * octave knob changes between press and release. */
        for (int i = 0; i < 12; i++) {
            if (s_held_midi_notes[i] == 0) {
                s_held_midi_notes[i] = (uint8_t)(idx + 1);  /* 1-12, 0=empty */
                break;
            }
        }
        s_held_note_count++;
        s_last_key_activity_us = esp_timer_get_time();
        /* Only reset cycle on first note of a new session, not on each add */
        if (s_held_note_count == 1) s_m0_cycle_idx = 0;

        /* Key press clears any prior manual override — user wants
         * M0 to track notes again.  Always send immediate snap. */
        s_m0_manual_override = false;
        m0_update_position(note, oct);

    } else {
        int8_t oct = s_synth_state.current_octave;  /* read once */
        s_key_octave[idx] = -99;  /* off */
        ESP_LOGI(TAG, "Note OFF: %d", note);

        /* Remove from held notes by raw key index (1-12) */
        uint8_t raw = (uint8_t)(idx + 1);
        for (int i = 0; i < 12; i++) {
            if (s_held_midi_notes[i] == raw) {
                s_held_midi_notes[i] = 0;
                if (s_held_note_count > 0) s_held_note_count--;
                break;
            }
        }
        s_last_key_activity_us = esp_timer_get_time();
    }
    led_refresh();
}

/* ── Fn key poll: called from octave poll task ──────── */
static void fn_key_poll(void) {
    static bool s_prev_fn = false;
    uint32_t now_ms = esp_timer_get_time() / 1000;

    /* Edge-triggered: press / release */
    if (s_btn_fn_pressed != s_prev_fn) {
        s_prev_fn = s_btn_fn_pressed;
        fn_key_state_update(s_btn_fn_pressed);
    }

    /* Level-triggered: fire long-press immediately when threshold
     * is crossed while the key is STILL HELD, not waiting for release. */
    if (s_btn_fn_pressed && s_fn_long_press_pending) {
        uint32_t held_ms = now_ms - s_fn_press_start_ms;
        if (held_ms >= FN_LONG_PRESS_MS) {
            /* Fire the long-press action once */
            s_fn_long_press_pending = false;
            if (s_current_mode == SYNTH_MODE_SETTINGS) {
                synthesizer_app_set_mode(s_prev_mode);
                ESP_LOGI(TAG, "Fn LONG HOLD → exit Settings → %s",
                         synthesizer_app_mode_name(s_current_mode));
            } else {
                synthesizer_app_set_mode(SYNTH_MODE_SETTINGS);
                ESP_LOGI(TAG, "Fn LONG HOLD → enter Settings");
            }
        }
    }

    /* C_HIGH: start calibration in settings menu, or trigger M0 in free play */
    static bool s_prev_c_high = false;
    if (s_btn_c_high_pressed != s_prev_c_high) {
        s_prev_c_high = s_btn_c_high_pressed;
        if (s_btn_c_high_pressed) {
            if (s_current_mode == SYNTH_MODE_SETTINGS &&
                s_settings_cursor == 4 && !s_calibration_active) {
                s_calibration_active = true;
                motor_comm_set_mode(0, MOTOR_MODE_FREE_SPIN);
                motor_comm_set_mode(1, MOTOR_MODE_FREE_SPIN);
                ESP_LOGI(TAG, "Calibration: motors freed, set zero then Fn");
                settings_refresh_ui();
            } else if (s_current_mode == SYNTH_MODE_FREE_PLAY) {
                /* C_HIGH as virtual key — add to held notes for cycling */
                s_m0_manual_override = false;  /* clear override like kb_note_handler */
                m0_update_position(72, s_synth_state.current_octave);  /* C5 */
                /* Track in held notes using key index 12 (virtual 13th key) */
                for (int i = 0; i < 12; i++) {
                    if (s_held_midi_notes[i] == 0) {
                        s_held_midi_notes[i] = 13;  /* marker for C_HIGH */
                        break;
                    }
                }
                s_held_note_count++;
                s_last_key_activity_us = esp_timer_get_time();
                /* Only reset cycle on first note */
                if (s_held_note_count == 1) s_m0_cycle_idx = 0;
            }
        } else {
            /* C_HIGH released — remove from held notes */
            if (s_current_mode == SYNTH_MODE_FREE_PLAY) {
                for (int i = 0; i < 12; i++) {
                    if (s_held_midi_notes[i] == 13) {
                        s_held_midi_notes[i] = 0;
                        if (s_held_note_count > 0) s_held_note_count--;
                        break;
                    }
                }
                s_last_key_activity_us = esp_timer_get_time();
            }
        }
    }

    /* ── AUX2/AUX3: patch navigation in Free Play mode ── */
    if (s_current_mode == SYNTH_MODE_FREE_PLAY && !s_file_explorer_active) {
        static bool s_prev_aux2 = false, s_prev_aux3 = false;
        if (s_btn_aux2_pressed != s_prev_aux2) {
            s_prev_aux2 = s_btn_aux2_pressed;
            if (s_btn_aux2_pressed) {
                freeplay_patch_next();
                ESP_LOGI(TAG, "AUX2 → next patch: %d %s",
                         s_current_patch, s_patch_names[s_current_patch]);
            }
        }
        if (s_btn_aux3_pressed != s_prev_aux3) {
            s_prev_aux3 = s_btn_aux3_pressed;
            if (s_btn_aux3_pressed) {
                m1_cycle_role();
            }
        }
    }
}

/* ═══════════════════════════════════════════════════════════
 *  Mode management (Phase 0.3)
 * ═══════════════════════════════════════════════════════════ */

synth_mode_t synthesizer_app_get_mode(void) {
    return s_current_mode;
}

const char *synthesizer_app_mode_name(synth_mode_t mode) {
    switch (mode) {
    case SYNTH_MODE_FREE_PLAY: return "Free Play";
    case SYNTH_MODE_CHORD:     return "Chord";
    case SYNTH_MODE_LOOPER:    return "Looper";
    case SYNTH_MODE_BEAT:      return "Beat";
    case SYNTH_MODE_SAMPLER:   return "Sampler";
    case SYNTH_MODE_SETTINGS:  return "Settings";
    default:                   return "Unknown";
    }
}

static void update_mode_label(void) {
    if (s_mode_label == NULL) return;
    if (!lvgl_port_lock(pdMS_TO_TICKS(20))) return;

    lv_label_set_text(s_mode_label, synthesizer_app_mode_name(s_current_mode));

    /* Per-mode colour */
    lv_color_t color;
    switch (s_current_mode) {
    case SYNTH_MODE_FREE_PLAY: color = lv_color_hex(0x00FF88); break;  /* green  */
    case SYNTH_MODE_CHORD:     color = lv_color_hex(0x4488FF); break;  /* blue   */
    case SYNTH_MODE_LOOPER:    color = lv_color_hex(0xFF8800); break;  /* orange */
    case SYNTH_MODE_BEAT:      color = lv_color_hex(0xFF4444); break;  /* red    */
    case SYNTH_MODE_SAMPLER:   color = lv_color_hex(0xFF44FF); break;  /* purple */
    case SYNTH_MODE_SETTINGS:  color = lv_color_hex(0xCCCCCC); break;  /* grey   */
    default:                   color = lv_color_hex(0xAAAAAA); break;  /* grey   */
    }
    lv_obj_set_style_text_color(s_mode_label, color, 0);

    lv_timer_handler();
    lvgl_port_unlock();
}

/* ── Apply motor config from the master table ─────
 *  Called on every mode switch.  Reads s_motor_table
 *  and sends the correct mode + detent count to Board B.
 *  Returns the entry pointer for use by poll handlers.   */
static const mode_motor_table_t *apply_motor_table(synth_mode_t mode)
{
    if (mode >= SYNTH_MODE_COUNT) return NULL;
    const mode_motor_table_t *tbl = &s_motor_table[mode];

    for (int i = 0; i < 2; i++) {
        const motor_slot_t *slot = &tbl->m[i];
        motor_mode_t b_mode;
        uint8_t detents = slot->detents;

        switch (slot->role) {
        case MOTOR_ROLE_DETENT_SELECTOR:
            b_mode = MOTOR_MODE_DETENT;
            break;
        case MOTOR_ROLE_SPRING_MOD:
        case MOTOR_ROLE_SPLIT_FX_MOD:
            b_mode = MOTOR_MODE_SPRING_RETURN;
            break;
        case MOTOR_ROLE_FREE_SPIN:
            b_mode = MOTOR_MODE_FREE_SPIN;
            break;
        default:
            b_mode = MOTOR_MODE_FREE_SPIN;
            break;
        }

        motor_comm_set_mode((uint8_t)i, b_mode);
        if (b_mode == MOTOR_MODE_DETENT) {
            motor_comm_set_detents((uint8_t)i, detents);
        }
        ESP_LOGI(TAG, "Motor %d (%s): role=%d → mode=%d det=%u snap=%d",
                 i, slot->label, (int)slot->role, (int)b_mode, detents, slot->snap_on_enter);
    }

    return tbl;
}

void synthesizer_app_set_mode(synth_mode_t mode) {
    if (mode == s_current_mode) return;
    if (mode >= SYNTH_MODE_COUNT) return;

    /* Save settings + unmute on exit */
    if (s_current_mode == SYNTH_MODE_SETTINGS) {
        s_settings_editing = false;
        synth_state_save_presets(&s_synth_state);
        synth_state_set_mute(&s_synth_state, false);
        piano_keyboard_set_bitmask_sender(sound_comm_send_keypress_bits);
        led_refresh();  /* restore LED colours */
        ESP_LOGI(TAG, "Settings exit: motors restored, LEDs on");
    }

    /* Stop any active chord when leaving chord mode */
    if (s_current_mode == SYNTH_MODE_CHORD) {
        chord_note_off();
        piano_keyboard_set_bitmask_sender(sound_comm_send_keypress_bits);
        if (lvgl_port_lock(pdMS_TO_TICKS(200))) {
            if (s_chord_label) {
                lv_obj_add_flag(s_chord_label, LV_OBJ_FLAG_HIDDEN);
            }
            lvgl_port_unlock();
        }
    }

    /* Cleanup settings-specific state */
    if (s_current_mode == SYNTH_MODE_SETTINGS) {
        s_settings_editing = false;
        synth_state_save_presets(&s_synth_state);
        synth_state_set_mute(&s_synth_state, false);
        piano_keyboard_set_bitmask_sender(sound_comm_send_keypress_bits);
        led_refresh();
    }

    /* Close file explorer when leaving sampler mode */
    if (s_current_mode == SYNTH_MODE_SAMPLER && mode != SYNTH_MODE_SAMPLER) {
        s_file_explorer_active = false;
        s_file_list_loaded = false;
        /* Hide the chord label — sampler uses it for file/preset UI,
         * other modes use it for their own purposes. */
        if (lvgl_port_lock(pdMS_TO_TICKS(20))) {
            if (s_chord_label) lv_obj_add_flag(s_chord_label, LV_OBJ_FLAG_HIDDEN);
            lvgl_port_unlock();
        }
    }

    ESP_LOGI(TAG, "Mode switch: %s → %s",
             synthesizer_app_mode_name(s_current_mode),
             synthesizer_app_mode_name(mode));

    s_prev_mode = s_current_mode;
    s_current_mode = mode;
    s_mode_switch_cooldown_ms = esp_timer_get_time() / 1000;

    /* ── Apply motor config from master table ──── */
    const mode_motor_table_t *tbl = apply_motor_table(mode);

    /* ── Mode-specific init ────────────────────── */
    switch (mode) {
    case SYNTH_MODE_FREE_PLAY:
        synthesizer_app_show_page(PAGE_MAIN);
        /* Send current patch immediately — don't wait for motor angle poll */
        s_last_sound_fx = -1;  /* force re-send */
        if (tbl && tbl->m[1].snap_on_enter) {
            uint8_t snap_mask = 0;
            if (tbl->m[0].snap_on_enter) snap_mask |= 0x01;
            if (tbl->m[1].snap_on_enter) snap_mask |= 0x02;
            motor_comm_snap_to_zero(snap_mask);
            vTaskDelay(pdMS_TO_TICKS(1000));
            apply_motor_table(mode);  /* re-apply after snap */
        }
        break;
    case SYNTH_MODE_CHORD:
        synthesizer_app_show_page(PAGE_MAIN);
        piano_keyboard_set_bitmask_sender(NULL);
        sound_comm_send(CMD_ALL_NOTES_OFF, NULL, 0);
        s_chord_active = false;
        if (lvgl_port_lock(pdMS_TO_TICKS(200))) {
            if (s_chord_label) lv_obj_remove_flag(s_chord_label, LV_OBJ_FLAG_HIDDEN);
            lvgl_port_unlock();
        }
        if (tbl && (tbl->m[0].snap_on_enter || tbl->m[1].snap_on_enter)) {
            uint8_t snap_mask = 0;
            if (tbl->m[0].snap_on_enter) snap_mask |= 0x01;
            if (tbl->m[1].snap_on_enter) snap_mask |= 0x02;
            motor_comm_snap_to_zero(snap_mask);
            vTaskDelay(pdMS_TO_TICKS(1000));
            apply_motor_table(mode);
        }
        ESP_LOGI(TAG, "Chord mode: M0=%u det, M1=%u det",
                 tbl ? tbl->m[0].detents : 0, tbl ? tbl->m[1].detents : 0);
        break;
    case SYNTH_MODE_LOOPER:
    case SYNTH_MODE_BEAT:
        synthesizer_app_show_page(PAGE_MAIN);
        break;
    case SYNTH_MODE_SAMPLER:
        synthesizer_app_show_page(PAGE_MAIN);
        sampler_mode_enter();
        break;
    case SYNTH_MODE_SETTINGS:
        s_settings_cursor = 0;
        s_settings_editing = false;
        s_setting_speaker_vol = s_synth_state.speaker_vol;
        s_calibration_active = false;
        s_last_m0_detent = -1;
        s_last_m1_detent = -1;
        piano_keyboard_set_bitmask_sender(NULL);
        synth_state_set_mute(&s_synth_state, true);
        for (int i = 0; i < LED_STRIP_NUM_LEDS; i++) {
            led_strip_set_pixel(s_led_strip, i, 0, 0, 0);
        }
        led_strip_refresh(s_led_strip);
        ets_delay_us(300);
        motor_comm_snap_to_zero(0x03);  /* both motors */
        vTaskDelay(pdMS_TO_TICKS(1000));
        apply_motor_table(mode);
        synthesizer_app_show_page(PAGE_SETTINGS);
        settings_refresh_ui();
        break;
    default:
        break;
    }

    update_mode_label();

    /* Persist current mode to NVS */
    nvs_handle_t nvs_h;
    if (nvs_open("synth", NVS_READWRITE, &nvs_h) == ESP_OK) {
        nvs_set_u8(nvs_h, "cur_mode", (uint8_t)s_current_mode);
        nvs_commit(nvs_h);
        nvs_close(nvs_h);
    }
}

/* ── Settings UI refresh ──────────────────────────── */
static void settings_refresh_ui(void) {
    if (s_current_mode != SYNTH_MODE_SETTINGS) return;
    if (!lvgl_port_lock(pdMS_TO_TICKS(100))) return;

    for (int i = 0; i < SETTINGS_ITEM_COUNT; i++) {
        if (s_settings_labels[i] == NULL) continue;

        char val_buf[16];
        const char *val_str = "";

        switch (i) {
        case 0: val_str = "---"; break;
        case 1: snprintf(val_buf, sizeof(val_buf), "%d%%", s_setting_brightness); val_str = val_buf; break;
        case 2: snprintf(val_buf, sizeof(val_buf), "%d%%", s_setting_speaker_vol); val_str = val_buf; break;
        case 3: snprintf(val_buf, sizeof(val_buf), "%d%%", s_setting_hp_vol); val_str = val_buf; break;
        case 4: val_str = s_calibration_active ? "Rotate Disks to Set Zero, Press Fn to Save" : "#FFD700 C# key to start"; break;
        }

        /* Use LVGL format helper */
        lv_label_set_text_fmt(s_settings_labels[i],
                 "%c%s: %s",
                 (i == s_settings_cursor) ? '>' : ' ',
                 s_settings_names[i], val_str);

        /* Highlight selected */
        if (i == s_settings_cursor) {
            lv_obj_set_style_text_color(s_settings_labels[i],
                lv_color_hex(0x00FF88), 0);
        } else {
            lv_obj_set_style_text_color(s_settings_labels[i],
                lv_color_hex(0xAAAAAA), 0);
        }
    }
    lv_timer_handler();
    lvgl_port_unlock();
}

/* ── Settings: motor-driven navigation (Phase 1.1 revised) ── */

static void settings_update_from_notches(uint8_t m0_notch, uint8_t m1_notch)
{
    if (s_current_mode != SYNTH_MODE_SETTINGS) return;
    if (s_calibration_active) return;  /* freeze UI during calibration */

    if (m0_notch != s_last_m0_detent) {
        s_last_m0_detent = m0_notch;
        s_settings_cursor = m0_notch;
        settings_refresh_ui();
        led_refresh();  /* update LED preview for new cursor item */
    }
    if (m1_notch != s_last_m1_detent) {
        s_last_m1_detent = m1_notch;
        uint8_t new_val = m1_notch;  /* 0-100 direct, 101 detents */
        if (new_val > 100) new_val = 100;
        switch (s_settings_cursor) {
        case 1: s_setting_brightness = new_val;
                s_led_brightness = new_val;
                s_synth_state.led_brightness = new_val;
                ESP_LOGI(TAG, "LED brightness → %u%%", new_val);
                synth_state_save_hw_settings(&s_synth_state);
                led_refresh();  /* show preview */
                break;
        case 2: s_setting_speaker_vol = new_val;
                s_synth_state.speaker_vol = new_val;
                ESP_LOGI(TAG, "Speaker vol → %u%%", new_val);
                sound_comm_set_speaker_vol(new_val);
                synth_state_save_hw_settings(&s_synth_state);
                break;
        case 3: s_setting_hp_vol = new_val;
                s_synth_state.hp_vol = new_val;
                ESP_LOGI(TAG, "HP vol → %u%%", new_val);
                sound_comm_set_hp_vol(new_val);
                synth_state_save_hw_settings(&s_synth_state);
                break;
        /* case 4 (Calibration): motor 1 does nothing — C_HIGH key activates it */
        default: break;
        }
        settings_refresh_ui();
    }
}

static void settings_nav_up(void)   {}
static void settings_nav_down(void) {}
static void settings_nav_select(void) {}

/* ── Fn key state tracking ────────────────────────
 *  Called on press AND release edges by fn_key_poll().
 *  Long-press is handled by the level-triggered timer
 *  in fn_key_poll() itself — this function only handles
 *  the short-press (mode cycle) on release.            */
static void fn_key_state_update(bool pressed) {
    uint32_t now_ms = esp_timer_get_time() / 1000;

    /* Cooldown: ignore Fn key for a short window after mode switch */
    if ((now_ms - s_mode_switch_cooldown_ms) < FN_COOLDOWN_MS) {
        return;
    }

    if (pressed) {
        /* Fn pressed — start long-press timer */
        if (!s_fn_long_press_pending) {
            s_fn_press_start_ms = now_ms;
            s_fn_long_press_pending = true;
            ESP_LOGI(TAG, "Fn key DOWN — waiting %d ms for long-press",
                     FN_LONG_PRESS_MS);
        }
    } else {
        /* Fn released — if still pending, it was a short press */
        if (s_fn_long_press_pending) {
            s_fn_long_press_pending = false;
            uint32_t held_ms = now_ms - s_fn_press_start_ms;

            if (held_ms < FN_LONG_PRESS_MS) {
                /* Short press */
                if (s_current_mode == SYNTH_MODE_SETTINGS && s_calibration_active) {
                    /* Confirm calibration: save zero point */
                    ESP_LOGW(TAG, "→ Calibration save: sending CMD_CALIBRATE_ZERO");
                    s_calibration_active = false;
                    motor_comm_calibrate_zero();
                    vTaskDelay(pdMS_TO_TICKS(1000));
                    /* Restore from table */
                    apply_motor_table(SYNTH_MODE_SETTINGS);
                    ESP_LOGI(TAG, "Calibration: saved → restored knob mode");
                    settings_refresh_ui();
                } else if (s_current_mode == SYNTH_MODE_SETTINGS) {
                    /* Short press in settings → exit to previous mode */
                    synthesizer_app_set_mode(s_prev_mode);
                    ESP_LOGI(TAG, "Fn SHORT press → exit Settings → %s",
                             synthesizer_app_mode_name(s_current_mode));
                } else {
                    synth_mode_t next = s_current_mode;
                    do {
                        next = (synth_mode_t)((int)next + 1);
                        if (next >= SYNTH_MODE_SETTINGS) next = SYNTH_MODE_FREE_PLAY;
                    } while (next == SYNTH_MODE_SETTINGS);
                    synthesizer_app_set_mode(next);
                    ESP_LOGI(TAG, "Fn SHORT press → cycle to %s",
                             synthesizer_app_mode_name(s_current_mode));
                }
            }
            /* Long-press was already handled by the level-triggered
             * timer in fn_key_poll() — nothing to do here. */
        }
    }
}

/* ── Freeplay state: patch browsing via buttons ── */
static void freeplay_patch_next(void) {
    if (s_current_patch < NUM_PATCHES - 1) s_current_patch++;
    else s_current_patch = 0;
    s_last_sound_fx = -1;  /* force re-send */
}

static void freeplay_patch_prev(void) {
    if (s_current_patch > 0) s_current_patch--;
    else s_current_patch = NUM_PATCHES - 1;
    s_last_sound_fx = -1;  /* force re-send */
}

/* ── M0 note-to-angle conversion ────────────────
 *  Maps MIDI notes 36-95 (C2-B6, 5 octaves) to 0-360°
 *  at 6° per semitone, expressed in centidegrees (0.01°). */
/* ── Map piano key + octave to motor angle (centidegrees) ──
 *  Detent = center of the 72° octave band.
 *  Lowest note (C) = detent − 36°, highest (B) = detent + 30°.
 *  oct=−2..+2,  note=60..71 (C4..B4)
 *  Result is 0..35999 centideg (0.00°–359.99°) */
static uint16_t key_octave_to_centideg(uint8_t note, int8_t octave)
{
    /* Board B sends negated octave (CCW = +octave), but the physical
     * detent centre is at −octave × 72°.  Negate here to match. */
    int32_t centre = (int32_t)(-octave) * 7200;
    /* note offset reversed: higher notes → lower angle (matches disc direction) */
    int32_t offset = ((int32_t)(60 - note)) * 600;  /* C4=0, B4=-6600 */
    /* centre the octave band: C = centre + 3600, F# = centre, B = centre − 3000 */
    int32_t cd = centre + offset + 3600;
    /* Normalise to [0, 36000) */
    while (cd < 0) cd += 36000;
    while (cd >= 36000) cd -= 36000;
    return (uint16_t)cd;
}

/* ── M0 position update — send target angle to Board B ── */
static void m0_update_position(uint8_t note, int8_t octave)
{
    if (s_m0_manual_override) return;
    uint16_t cd = key_octave_to_centideg(note, octave);
    motor_comm_set_angle_fast(0, cd);  /* fire-and-forget — no TX block */
    s_m0_auto_active = true;
}

/* ── M0 cycling update — simple round-robin through held notes ── */
static void m0_update_cycling(void)
{
    if (s_m0_manual_override || s_held_note_count == 0) return;

    /* Walk circularly through the 12-slot array, skip empty slots.
     * Each held note gets exactly one visit per full 12-step cycle. */
    for (int tries = 0; tries < 12; tries++) {
        s_m0_cycle_idx = (s_m0_cycle_idx + 1) % 12;
        uint8_t raw = s_held_midi_notes[s_m0_cycle_idx];
        if (raw != 0) {
            uint8_t key_note;
            if (raw == 13)
                key_note = 72;  /* BTN_C_HIGH → C5 */
            else
                key_note = (uint8_t)(59 + raw);  /* raw 1-12 → note 60-71 */
            m0_update_position(key_note, s_synth_state.current_octave);
            return;
        }
    }
}

/* ── M1 role cycling ──────────────────────────── */
static void m1_cycle_role(void)
{
    s_m1_role = (m1_role_t)(((int)s_m1_role + 1) % M1_ROLE_COUNT);
    /* Set FOC mode on Board B */
    motor_mode_t foc = (s_m1_role <= M1_MOD) ? MOTOR_MODE_SPRING_RETURN
                                              : MOTOR_MODE_FREE_SPIN;
    motor_comm_set_mode(1, foc);
    s_m1_value = 0;
    ESP_LOGI(TAG, "M1 role → %s (FOC=%s)", s_m1_role_names[s_m1_role],
             (foc == MOTOR_MODE_SPRING_RETURN) ? "spring" : "free");
}

static void freeplay_update(float m0_deg, float m1_deg, int8_t octave)
{
    /* ── Send current patch to Board C if changed ── */
    if ((int16_t)s_current_patch != s_last_sound_fx) {
        s_last_sound_fx = (int16_t)s_current_patch;
        uint16_t fx = s_current_patch;
        sound_comm_set_sound_fx(fx);
        ESP_LOGI(TAG, "FreePlay: patch %d → %s", fx,
                 (fx < NUM_PATCHES) ? s_patch_names[fx] : "?");
        /* Update engine label */
        if (lvgl_port_lock(pdMS_TO_TICKS(5))) {
            if (s_fp_engine_label) {
                const char *name = (fx < NUM_PATCHES) ? s_patch_names[fx] : "?";
                lv_label_set_text(s_fp_engine_label, name);
            }
            lv_timer_handler();
            lvgl_port_unlock();
        }
    }

    /* ── M1: map angle to active role parameter ── */
    {
        float norm = m1_deg / 360.0f;
        if (norm < 0.0f) norm = 0.0f;
        if (norm > 1.0f) norm = 1.0f;
        if (s_m1_role <= M1_MOD) {
            /* Spring-return: use 0-180° range, center at 0 */
            norm = m1_deg / 180.0f;
            if (norm < 0.0f) norm = 0.0f;
            if (norm > 1.0f) norm = 1.0f;
        }
        s_m1_value = (uint8_t)(norm * 127.0f);

        /* Forward to Board C based on role */
        static uint8_t s_last_m1_val = 255;
        if (s_m1_value != s_last_m1_val) {
            s_last_m1_val = s_m1_value;
            uint8_t param_id;
            switch (s_m1_role) {
                case M1_BEND: {
                    /* Pitch bend: 0-127 → -2 to +2 semitones */
                    int16_t bend = (int16_t)((norm - 0.5f) * 2.0f * 8192.0f);
                    if (bend < -8192) bend = -8192;
                    if (bend > 8191) bend = 8191;
                    uint8_t pb[2] = { (uint8_t)(bend & 0x7F),
                                      (uint8_t)((bend >> 7) & 0x7F) };
                    sound_comm_send(CMD_SET_PARAM, pb, 2);
                    break;
                }
                case M1_MOD:   param_id = PARAM_FX_TYPE;  goto send_param;
                case M1_FILTER: param_id = PARAM_FILTER_CUTOFF; goto send_param;
                case M1_RES:  param_id = PARAM_FILTER_RES; goto send_param;
                default: break;
                send_param:
                    sound_comm_set_param(param_id, s_m1_value);
                    break;
            }
        }

        /* Update display bar */
        if (lvgl_port_lock(pdMS_TO_TICKS(20))) {
            if (s_fp_pitch_label) {
                char pbuf[24];
                int bar = (s_m1_value * 10) / 128;  /* 0-10 bar segments */
                snprintf(pbuf, sizeof(pbuf), "%s ", s_m1_role_names[s_m1_role]);
                for (int i = 0; i < 10; i++)
                    pbuf[5+i] = (i < bar) ? '█' : '░';
                pbuf[15] = '\0';
                lv_label_set_text(s_fp_pitch_label, pbuf);
            }
            lv_timer_handler();
            lvgl_port_unlock();
        }
    }

    /* ── M0 cycling timer ── */
    /*  Moved to synth_octave_poll_task for consistent 10ms-granularity timing.
     *  freeplay_update is gated by angle-data arrival from Board B, which is
     *  irregular — timer checks here would quantize to those arrivals. */

    /* ── M0 idle timeout ── */
    /*  Removed: DETENT should only trigger on manual knob grab, never auto.
     *  M0 stays in PID-hold (auto-positioning) until the user physically
     *  moves the knob. */

    /* ── Octave display ── */
    static int8_t s_last_disp_octave = -99;
    if (octave != s_last_disp_octave) {
        s_last_disp_octave = octave;
        if (lvgl_port_lock(pdMS_TO_TICKS(20))) {
            if (s_fp_octave_label) {
                char obuf[24];
                if (s_m0_manual_override)
                    snprintf(obuf, sizeof(obuf), "Manual: Oct %+d", octave);
                else if (s_held_note_count >= 2)
                    snprintf(obuf, sizeof(obuf), "Oct: %+d", octave);
                else
                    snprintf(obuf, sizeof(obuf), "Oct: %+d", octave);
                lv_label_set_text(s_fp_octave_label, obuf);
            }
            lv_timer_handler();
            lvgl_port_unlock();
        }
    }
}

/* ── Chord mode update (Phase 2) ──────────────────
 *  Motors select root + quality; piano keys trigger playback. */
static const char *s_root_names[12] = {
    "C","C#","D","D#","E","F","F#","G","G#","A","A#","B"
};
static const char *s_qual_names[8] = {"Maj","Min","Dim","Aug","Dom7","Maj7","Min7","m7b5"};

static void chord_update_notches(uint8_t m0_notch, uint8_t m1_notch)
{
    uint8_t quality = m0_notch % 8;
    int8_t  octave  = (int8_t)(m1_notch % 5) - 2;  /* -2..+2 */

    if (quality == s_chord_quality && octave == s_chord_octave) return;

    /* If chord is sounding, re-trigger with new quality/octave */
    if (s_chord_active) {
        sound_comm_stop_chord(s_last_chord_root, s_chord_quality, s_chord_octave);
    }

    s_chord_quality = quality;
    s_chord_octave  = octave;

    if (s_chord_active) {
        sound_comm_play_chord(s_last_chord_root, s_chord_quality,
                              s_chord_octave, 100);
    }

    if (lvgl_port_lock(pdMS_TO_TICKS(20))) {
        if (s_chord_label) {
            char buf[32];
            if (s_chord_active) {
                snprintf(buf, sizeof(buf), "%s%s  Oct:%+d",
                         s_root_names[s_last_chord_root], s_qual_names[quality],
                         octave);
            } else {
                snprintf(buf, sizeof(buf), "%s  Oct:%+d",
                         s_qual_names[quality], octave);
            }
            lv_label_set_text(s_chord_label, buf);
            lv_obj_remove_flag(s_chord_label, LV_OBJ_FLAG_HIDDEN);
        }
        lv_timer_handler();
        lvgl_port_unlock();
    }
}

/* Called from kb_note_handler when a key is pressed in chord mode.
 * The pressed key determines the ROOT (C key → C chord, etc.);
 * Motor 0 selects the QUALITY, Motor 1 selects the octave. */
static void chord_note_on(uint8_t note, uint8_t velocity) {
    uint8_t root = (note - 60) % 12;  /* map MIDI note to root 0-11 */
    s_last_chord_root = root;
    ESP_LOGI(TAG, "Chord ON: %s%s oct=%d",
             s_root_names[root], s_qual_names[s_chord_quality],
             s_chord_octave);
    sound_comm_play_chord(root, s_chord_quality,
                          s_chord_octave, velocity);
    s_chord_active = true;

    /* Update display to show root */
    if (lvgl_port_lock(pdMS_TO_TICKS(20))) {
        if (s_chord_label) {
            char buf[32];
            snprintf(buf, sizeof(buf), "%s%s  Oct:%+d",
                     s_root_names[root], s_qual_names[s_chord_quality],
                     s_chord_octave);
            lv_label_set_text(s_chord_label, buf);
        }
        lvgl_port_unlock();
    }
}

/* Called from kb_note_handler when a key is released in chord mode */
static void chord_note_off(void) {
    if (s_chord_active) {
        ESP_LOGI(TAG, "Chord OFF: %s%s oct=%d",
                 s_root_names[s_last_chord_root], s_qual_names[s_chord_quality],
                 s_chord_octave);
        sound_comm_stop_chord(s_last_chord_root, s_chord_quality, s_chord_octave);
        s_chord_active = false;

        if (lvgl_port_lock(pdMS_TO_TICKS(20))) {
            if (s_chord_label) {
                char buf[32];
                snprintf(buf, sizeof(buf), "%s  Oct:%+d",
                         s_qual_names[s_chord_quality], s_chord_octave);
                lv_label_set_text(s_chord_label, buf);
            }
            lvgl_port_unlock();
        }
    }
}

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

/* ═══════════════════════════════════════════════════════
 *  Sampler mode — Motor notch handler
 *
 *  M0 selects the sample bank (0-3 → Sound FX IDs 31-34)
 *  M1 controls octave shift (-2 to +2)
 * ═══════════════════════════════════════════════════════ */

/* ── File explorer state ─────────────────────── */
static void sd_file_explorer_toggle(void);
static void sd_file_explorer_poll(void);

/* Shared sampler-mode init — called on mode switch AND on boot restore */
static void sampler_mode_enter(void)
{
    piano_keyboard_set_bitmask_sender(sound_comm_send_keypress_bits);
    sound_comm_send(CMD_ALL_NOTES_OFF, NULL, 0);
    sound_comm_set_sound_fx(31);  /* switch to sampler engine */
    s_sampler_ui = SAMPLER_UI_BROWSE;
    s_file_explorer_active = false;
    s_file_list_loaded = false;
    s_file_count = 0;
    s_file_cursor = 0;
    if (lvgl_port_lock(pdMS_TO_TICKS(200))) {
        if (s_chord_label) {
            lv_label_set_text(s_chord_label, "[AUX1] Browse SD card");
            lv_obj_remove_flag(s_chord_label, LV_OBJ_FLAG_HIDDEN);
        }
        lvgl_port_unlock();
    }
}

/* Called on AUX1 short press */
static void sd_file_explorer_toggle(void)
{
    if (s_current_mode != SYNTH_MODE_SAMPLER) return;

    /* ── PICK_PRESET: load the selected preset ── */
    if (s_sampler_ui == SAMPLER_UI_PICK_PRESET && s_sampler_preset_count > 0) {
        uint8_t n = (s_sampler_preset_count < 4) ? s_sampler_preset_count : 4;
        if (s_sampler_preset_cursor < n) {
            uint8_t file_idx = s_sampler_preset_idx[s_sampler_preset_cursor];
            ESP_LOGI(TAG, "AUX1: loading preset %d (file_idx=%d): %s",
                     s_sampler_preset_cursor, file_idx,
                     s_sampler_preset_names[s_sampler_preset_cursor]);
            strncpy(s_sampler_preset_name, s_sampler_preset_names[s_sampler_preset_cursor], 20);
            sound_comm_sd_load(s_sampler_bank, s_sampler_file, file_idx);
            s_file_load_pending = true;
            s_sampler_ui = SAMPLER_UI_LOADING;
            s_sampler_req_time = esp_timer_get_time();
            s_sampler_req_retries = 0;
            s_sampler_load_idx = file_idx;
            if (lvgl_port_lock(pdMS_TO_TICKS(100))) {
                if (s_chord_label) lv_label_set_text(s_chord_label, "Loading...");
                lvgl_port_unlock();
            }
        }
        return;
    }

    /* ── PLAY: go back to browse ── */
    if (s_sampler_ui == SAMPLER_UI_PLAY) {
        s_sampler_ui = SAMPLER_UI_BROWSE;
        s_file_explorer_active = true;
        s_file_list_loaded = false;
        s_file_count = 0;
        sound_comm_sd_request_list();
        if (lvgl_port_lock(pdMS_TO_TICKS(100))) {
            if (s_chord_label) lv_label_set_text(s_chord_label, "[AUX1] Browse SD card");
            lvgl_port_unlock();
        }
        return;
    }

    /* ── BROWSE: toggle file explorer ── */
    if (s_file_explorer_active && s_file_count > 0) {
        /* Exit file explorer — if a file was selected */
        if (s_file_cursor < s_file_count) {
            sd_file_info_t *sel = &s_file_entries[s_file_cursor];
            if (sel->flags & 0x02) {
                /* SF2: request preset list first */
                ESP_LOGI(TAG, "AUX1: SF2 selected, requesting presets: %s", sel->name);
                strncpy(s_sampler_file, sel->name, SD_FILENAME_MAX - 1);
                s_sampler_file[SD_FILENAME_MAX - 1] = '\0';
                sound_comm_sd_list_presets(sel->name);
                s_sampler_ui = SAMPLER_UI_LOADING;
                s_sampler_preset_count = 0;
                s_sampler_req_time = esp_timer_get_time();
                s_sampler_req_retries = 0;
                if (lvgl_port_lock(pdMS_TO_TICKS(100))) {
                    if (s_chord_label) {
                        lv_label_set_text(s_chord_label, "Loading presets...");
                    }
                    lvgl_port_unlock();
                }
            } else if (sel->flags & 0x01) {
                /* WAV: load directly */
                ESP_LOGI(TAG, "AUX1: loading WAV: %s", sel->name);
                sound_comm_sd_load(s_sampler_bank, sel->name, 0);
                s_file_load_pending = true;
                s_sampler_ui = SAMPLER_UI_LOADING;
                s_sampler_req_time = esp_timer_get_time();
                s_sampler_req_retries = 0;
                s_sampler_load_idx = 0;
                if (lvgl_port_lock(pdMS_TO_TICKS(100))) {
                    if (s_chord_label) {
                        lv_label_set_text(s_chord_label, "Loading...");
                    }
                    lvgl_port_unlock();
                }
            }
        }
        s_file_explorer_active = false;
    } else {
        /* Enter file explorer (or re-request if open but empty) */
        s_file_explorer_active = true;
        s_file_list_loaded = false;
        s_file_count = 0;
        s_file_cursor = 0;
        sound_comm_sd_request_list();
        ESP_LOGI(TAG, "AUX1: file explorer opened, requesting SD list…");
    }
}

/* Poll SD responses and update sampler UI */
static void sd_file_explorer_poll(void)
{
    int count = 0;
    uint8_t loaded_bank = 0xFF;
    char loaded_name[SD_FILENAME_MAX] = {0};
    bool loaded_ok = false;
    uint8_t loaded_preset_count = 0;
    char loaded_preset_names[4][21] = {{0}};
    uint8_t list_preset_count = 0;
    uint8_t list_preset_idx[4] = {0};
    char list_preset_names[4][21] = {{0}};

    bool had = sound_comm_poll_sd_response(s_file_entries, SD_RESP_QUEUE_MAX,
                                            &count,
                                            &loaded_bank, loaded_name,
                                            SD_FILENAME_MAX, &loaded_ok,
                                            &loaded_preset_count, loaded_preset_names,
                                            &list_preset_count, list_preset_idx,
                                            list_preset_names);

    /* ── Retry timeout: if stuck in LOADING for too long, resend ── */
    if (!had && s_sampler_ui == SAMPLER_UI_LOADING && s_sampler_req_time != 0) {
        int64_t elapsed_ms = (esp_timer_get_time() - s_sampler_req_time) / 1000;
        if (elapsed_ms > SAMPLER_REQ_TIMEOUT_MS) {
            if (s_sampler_req_retries < SAMPLER_REQ_MAX_RETRIES) {
                s_sampler_req_retries++;
                s_sampler_req_time = esp_timer_get_time();
                if (s_file_load_pending) {
                    /* Retry SF2 load */
                    ESP_LOGW(TAG, "Load timeout, retry %d/%d", s_sampler_req_retries,
                             SAMPLER_REQ_MAX_RETRIES);
                    sound_comm_sd_load(s_sampler_bank, s_sampler_file,
                                       s_sampler_load_idx);
                } else {
                    /* Retry preset list request */
                    ESP_LOGW(TAG, "Preset list timeout, retry %d/%d",
                             s_sampler_req_retries, SAMPLER_REQ_MAX_RETRIES);
                    sound_comm_sd_list_presets(s_sampler_file);
                }
            } else {
                /* Exhausted retries — go back to browse */
                ESP_LOGE(TAG, "Request failed after %d retries, back to browse",
                         SAMPLER_REQ_MAX_RETRIES);
                s_sampler_ui = SAMPLER_UI_BROWSE;
                s_file_load_pending = false;
                s_sampler_preset_count = 0;
                s_sampler_req_time = 0;
                if (lvgl_port_lock(pdMS_TO_TICKS(100))) {
                    if (s_chord_label) {
                        lv_label_set_text(s_chord_label,
                                          "Request failed\n[AUX1] back");
                    }
                    lvgl_port_unlock();
                }
            }
        }
    }
    if (!had) return;

    /* ── File listing arrived ── */
    if (count > 0) {
        s_file_count = count;
        s_file_list_loaded = true;
        s_file_cursor = 0;
        if (lvgl_port_lock(pdMS_TO_TICKS(20))) {
            if (s_chord_label) {
                char buf[512]; int off = 0;
                for (int i = 0; i < count; i++) {
                    const char *marker = (i == 0) ? ">" : " ";
                    const char *tag = (s_file_entries[i].flags & 0x02) ? "[SF2]" :
                                      (s_file_entries[i].flags & 0x01) ? "[WAV]" : "";
                    off += snprintf(buf + off, sizeof(buf) - off,
                                    "%s%s %s\n", marker, tag, s_file_entries[i].name);
                    if (off >= (int)sizeof(buf) - 32) break;
                }
                if (count == 0) snprintf(buf, sizeof(buf), "(no audio files on SD)");
                lv_label_set_text(s_chord_label, buf);
                lv_obj_remove_flag(s_chord_label, LV_OBJ_FLAG_HIDDEN);
            }
            lvgl_port_unlock();
        }
    }

    /* ── Preset list arrived (CMD_SD_LIST_PRESETS_RESP) ── */
    if (list_preset_count > 0) {
        s_sampler_req_time = 0;   /* reset retry timer */
        s_sampler_preset_count = list_preset_count;
        memcpy(s_sampler_preset_idx, list_preset_idx, sizeof(list_preset_idx));
        memcpy(s_sampler_preset_names, list_preset_names, sizeof(list_preset_names));
        s_sampler_preset_cursor = 0;
        s_sampler_ui = SAMPLER_UI_PICK_PRESET;
        ESP_LOGI(TAG, "Preset list: %d presets", list_preset_count);
        if (lvgl_port_lock(pdMS_TO_TICKS(20))) {
            if (s_chord_label) {
                char buf[256]; int off = 0;
                off += snprintf(buf + off, sizeof(buf) - off,
                                "Pick preset for %s:\n", s_sampler_file);
                uint8_t n = (list_preset_count < 4) ? list_preset_count : 4;
                for (uint8_t p = 0; p < n; p++) {
                    const char *m = (p == 0) ? ">" : " ";
                    off += snprintf(buf + off, sizeof(buf) - off,
                                    "%s%d: %s\n", m, p, list_preset_names[p]);
                }
                off += snprintf(buf + off, sizeof(buf) - off,
                                "[AUX1] load  [AUX2] back");
                lv_label_set_text(s_chord_label, buf);
                lv_obj_remove_flag(s_chord_label, LV_OBJ_FLAG_HIDDEN);
            }
            lvgl_port_unlock();
        }
    }

    /* ── Load confirmation ── */
    if (loaded_bank != 0xFF && loaded_name[0] != '\0') {
        s_sampler_req_time = 0;
        s_file_load_pending = false;
        strncpy(s_sampler_file, loaded_name, SD_FILENAME_MAX - 1);
        s_sampler_file[SD_FILENAME_MAX - 1] = '\0';
        if (loaded_ok) {
            s_sampler_ui = SAMPLER_UI_PLAY;
            sound_comm_set_sound_fx(31);
            if (s_sampler_preset_name[0] == '\0') {
                strncpy(s_sampler_preset_name, loaded_name, 20);
                s_sampler_preset_name[20] = '\0';
            }
            /* Set corner label AFTER sound FX switch so it takes priority */
            if (s_fp_engine_label && lvgl_port_lock(pdMS_TO_TICKS(20))) {
                lv_label_set_text(s_fp_engine_label, s_sampler_preset_name);
                lvgl_port_unlock();
            }
            ESP_LOGI(TAG, "Loaded: %s → engine=Sampler", s_sampler_preset_name);
        }
        if (lvgl_port_lock(pdMS_TO_TICKS(20))) {
            /* Brief confirmation in center, then hide */
            if (s_chord_label) {
                lv_label_set_text(s_chord_label, loaded_ok ? "Loaded OK" : "Load FAIL");
                lv_obj_remove_flag(s_chord_label, LV_OBJ_FLAG_HIDDEN);
            }
            lvgl_port_unlock();
        }
    }
}

static void sampler_update_notches(uint8_t m0_notch, uint8_t m1_notch)
{
    /* ── File explorer mode: M0 angle navigates file list ── */
    if (s_file_explorer_active && s_file_list_loaded && s_file_count > 0) {
        uint16_t m0_angle = 0;
        motor_comm_get_angle(0, &m0_angle);
        int cursor = (int)(((uint32_t)m0_angle * (uint32_t)s_file_count) / 360U);
        if (cursor >= s_file_count) cursor = s_file_count - 1;
        int8_t octave = (int8_t)(m1_notch % 5) - 2;
        if (cursor != s_file_cursor) {
            s_file_cursor = cursor;
            if (lvgl_port_lock(pdMS_TO_TICKS(20))) {
                if (s_chord_label) {
                    char buf[512]; int off = 0;
                    for (int i = 0; i < s_file_count; i++) {
                        const char *marker = (i == s_file_cursor) ? ">" : " ";
                        const char *tag = (s_file_entries[i].flags & 0x02) ? "[SF2]" :
                                          (s_file_entries[i].flags & 0x01) ? "[WAV]" : "";
                        off += snprintf(buf + off, sizeof(buf) - off,
                                        "%s%s %s\n", marker, tag, s_file_entries[i].name);
                        if (off >= (int)sizeof(buf) - 32) break;
                    }
                    lv_label_set_text(s_chord_label, buf);
                }
                lvgl_port_unlock();
            }
        }
        if (octave != s_sampler_octave) {
            s_sampler_octave = octave;
            sound_comm_send_fast(CMD_SET_OCTAVE, (const uint8_t *)&octave, 1);
        }
        return;
    }

    /* ── Preset picker mode ── */
    if (s_sampler_ui == SAMPLER_UI_PICK_PRESET && s_sampler_preset_count > 0) {
        uint8_t n = (s_sampler_preset_count < 4) ? s_sampler_preset_count : 4;
        uint8_t cursor = m0_notch % n;
        if (cursor != (uint8_t)s_sampler_preset_cursor) {
            s_sampler_preset_cursor = cursor;
            if (lvgl_port_lock(pdMS_TO_TICKS(20))) {
                if (s_chord_label) {
                    char buf[256]; int off = 0;
                    off += snprintf(buf + off, sizeof(buf) - off,
                                    "Pick preset for %s:\n", s_sampler_file);
                    for (uint8_t p = 0; p < n; p++) {
                        const char *m = (p == cursor) ? ">" : " ";
                        off += snprintf(buf + off, sizeof(buf) - off,
                                        "%s%d: %s\n", m, p, s_sampler_preset_names[p]);
                    }
                    off += snprintf(buf + off, sizeof(buf) - off,
                                    "[AUX1] load  [AUX2] back");
                    lv_label_set_text(s_chord_label, buf);
                }
                lvgl_port_unlock();
            }
        }
        int8_t octave = (int8_t)(m1_notch % 5) - 2;
        if (octave != s_sampler_octave) {
            s_sampler_octave = octave;
            sound_comm_send_fast(CMD_SET_OCTAVE, (const uint8_t *)&octave, 1);
        }
        return;
    }

    /* ── Play mode: just octave ── */
    int8_t octave = (int8_t)(m1_notch % 5) - 2;
    if (octave != s_sampler_octave) {
        s_sampler_octave = octave;
        sound_comm_send_fast(CMD_SET_OCTAVE, (const uint8_t *)&octave, 1);
        if (s_fp_octave_label && lvgl_port_lock(pdMS_TO_TICKS(20))) {
            char obuf[16];
            snprintf(obuf, sizeof(obuf), "Oct: %+d", octave);
            lv_label_set_text(s_fp_octave_label, obuf);
            lvgl_port_unlock();
        }
    }
    if (s_sampler_ui == SAMPLER_UI_PLAY && lvgl_port_lock(pdMS_TO_TICKS(20))) {
        if (s_chord_label) lv_obj_add_flag(s_chord_label, LV_OBJ_FLAG_HIDDEN);
        if (s_fp_octave_label) {
            char obuf[16];
            snprintf(obuf, sizeof(obuf), "Oct: %+d", s_sampler_octave);
            lv_label_set_text(s_fp_octave_label, obuf);
        }
        lvgl_port_unlock();
    }
}

/* ═══════════════════════════════════════════════════════
 *  Mode callback wrappers — match motor_table signatures
 * ═══════════════════════════════════════════════════════ */
static void mode_freeplay_angles(float m0, float m1, int8_t oct) {
    freeplay_update(m0, m1, oct);
}
static void mode_chord_notches(uint8_t m0n, uint8_t m1n) {
    chord_update_notches(m0n, m1n);
}
static void mode_sampler_notches(uint8_t m0n, uint8_t m1n) {
    sampler_update_notches(m0n, m1n);
}
static void mode_settings_notches(uint8_t m0n, uint8_t m1n) {
    settings_update_from_notches(m0n, m1n);
}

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

    bool led_dirty = false;

    for (;;) {
        /* ── Read current mode table ────────────── */
        const mode_motor_table_t *tbl = &s_motor_table[s_current_mode];

        /* ── Octave tracking (only if mode uses it) ── */
        if (tbl->track_octave) {
            if (synth_state_poll_octave(&s_synth_state)) led_dirty = true;
            if (led_dirty) { led_refresh(); led_dirty = false; }
        } else {
            led_refresh();  /* mode-specific LED handled inside */
        }
        fn_key_poll();

        /* ── M0 cycling timer (Free Play only, runs at poll rate) ── */
        if (s_current_mode == SYNTH_MODE_FREE_PLAY) {
            int64_t now = esp_timer_get_time();
            if (s_last_cycle_us < 0) s_last_cycle_us = now;  /* init */
            if (s_held_note_count >= 2 && !s_m0_manual_override &&
                (now - s_last_cycle_us) >= s_m0_cycle_dwell_us) {
                s_last_cycle_us = now;
                m0_update_cycling();
            }
        }

        /* ── Settings mode: periodic motor re-send ── */
        static uint32_t s_last_mode_send_ms = 0;
        uint32_t now_ms = esp_timer_get_time() / 1000;
        if (s_current_mode == SYNTH_MODE_SETTINGS &&
            !s_calibration_active &&
            (now_ms - s_last_mode_send_ms) >= 500) {
            s_last_mode_send_ms = now_ms;
            motor_comm_set_mode(0, MOTOR_MODE_DETENT);
            motor_comm_set_mode(1, MOTOR_MODE_DETENT);
            motor_comm_set_detents(0, tbl->m[0].detents);
            motor_comm_set_detents(1, tbl->m[1].detents);
        }

        /* ── Dispatch notches via table callback ── */
        if (tbl->on_notches) {
            uint8_t m0_notch, m1_notch;
            if (motor_comm_poll_notches(&m0_notch, &m1_notch)) {
                tbl->on_notches(m0_notch, m1_notch);
            }
        }

        /* ── Dispatch angles via table callback ── */
        if (tbl->on_angles) {
            float m0_deg, m1_deg;
            if (motor_comm_poll_angles(&m0_deg, &m1_deg)) {
                tbl->on_angles(m0_deg, m1_deg, s_synth_state.current_octave);
            }
        }

        /* ── AUX1 button: toggle file explorer on press edge ── */
        static bool s_prev_aux1 = false;
        if (s_btn_aux1_pressed != s_prev_aux1) {
            s_prev_aux1 = s_btn_aux1_pressed;
            if (s_btn_aux1_pressed) {
                sd_file_explorer_toggle();
            }
        }

        /* ── Poll SD card responses (file list & load confirm) ── */
        sd_file_explorer_poll();

        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

/* ================================================================ */
/*  Public API                                                      */
/* ================================================================ */
void synthesizer_app_show_page(synthesizer_page_t page) {
    ESP_LOGI(TAG, "show_page: %d (%s)", (int)page,
             page == PAGE_BOOT ? "Boot" :
             page == PAGE_MAIN ? "Main" :
             page == PAGE_EFFECTS ? "Effects" :
             page == PAGE_MOTOR_ASSIGN ? "MotorAssign" :
             page == PAGE_SETTINGS ? "Settings" : "?");

    if (page >= PAGE_COUNT) return;
    s_current_page = page;

    /* Hide all pages, show selected one */
    if (lvgl_port_lock(pdMS_TO_TICKS(200))) {
        for (int i = 0; i < PAGE_COUNT; i++) {
            if (s_page_objs[i] != NULL) {
                lv_obj_add_flag(s_page_objs[i], LV_OBJ_FLAG_HIDDEN);
            }
        }
        if (s_page_objs[page] != NULL) {
            lv_obj_remove_flag(s_page_objs[page], LV_OBJ_FLAG_HIDDEN);
        }
        lv_timer_handler();
        lvgl_port_unlock();
    }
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

    boot_bar_set(5);  /* LCD + LVGL ready */

    /* Initial mode label (default: Free Play) */
    update_mode_label();

    /* 4b. Start octave poll task IMMEDIATELY after LVGL —
     *     before any I2C/UART/NVS init that might crash.  */
    xTaskCreate(synth_octave_poll_task, "octave_poll", 8192, NULL, 4, NULL);
    ESP_LOGI(TAG, "Octave poll task created (stack 8K, priority 4)");

    boot_bar_set(8);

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
    boot_bar_set(15);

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
    boot_bar_set(25);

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

    /* Set motor modes: M0=detent knob, M1=detent (not free-spin) */
    motor_comm_set_mode(0, MOTOR_MODE_DETENT);
    motor_comm_set_mode(1, MOTOR_MODE_DETENT);
    ESP_LOGI(TAG, "Motor modes: M0=DETENT, M1=DETENT");
    boot_bar_set(40);

    /* 10. Connection monitor (UART→B, I²C→C) */
    ret = i2c_connection_monitor_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "I2C connection monitor init failed: %s", esp_err_to_name(ret));
    }

    /* 11. Start connection status UI update task */
    xTaskCreate(i2c_status_update_task, "i2c_status_ui", 4096, NULL, 3, NULL);

    /* 12. Initialise NVS flash for preset persistence (Phase 0.4) */
    esp_err_t nvs_err = nvs_flash_init();
    if (nvs_err == ESP_ERR_NVS_NO_FREE_PAGES ||
        nvs_err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS flash needs erase — erasing...");
        nvs_err = nvs_flash_erase();
        if (nvs_err == ESP_OK) nvs_err = nvs_flash_init();
    }
    if (nvs_err != ESP_OK) {
        ESP_LOGW(TAG, "NVS init: %s (presets use defaults)", esp_err_to_name(nvs_err));
    } else {
        ESP_LOGI(TAG, "NVS flash initialised");
    }

    /* 14. Initialise synth state */
    synth_state_init(&s_synth_state);
    ESP_LOGI(TAG, "Synth state initialised");

    /* Copy NVS-loaded hardware settings into runtime variables */
    s_led_brightness     = s_synth_state.led_brightness;
    s_setting_brightness = s_synth_state.led_brightness;
    s_setting_speaker_vol = s_synth_state.speaker_vol;
    s_setting_hp_vol      = s_synth_state.hp_vol;
    ESP_LOGI(TAG, "HW settings from NVS: LED=%d%%, SPK=%d%%, HP=%d%%",
             s_led_brightness, s_setting_speaker_vol, s_setting_hp_vol);

    boot_bar_set(70);

    /* Restore last mode from NVS */
    nvs_handle_t nvs_h;
    if (nvs_open("synth", NVS_READONLY, &nvs_h) == ESP_OK) {
        uint8_t mode_u8;
        if (nvs_get_u8(nvs_h, "cur_mode", &mode_u8) == ESP_OK &&
            mode_u8 < SYNTH_MODE_COUNT) {
            s_current_mode = (synth_mode_t)mode_u8;
            ESP_LOGI(TAG, "NVS: restored mode → %s",
                     synthesizer_app_mode_name(s_current_mode));
        }
        nvs_close(nvs_h);
    }
    update_mode_label();

    /* Wait for Boards B & C to be ready before showing synth UI */
    ESP_LOGI(TAG, "Waiting for Board B (motor) & Board C (sound)...");
    bool b_ready = false, c_ready = false;
    int wait_ms = 0;
    const int MAX_WAIT_MS = 5000;

    /* Send initial pings to wake up boards */
    motor_comm_ping();
    sound_comm_send(CMD_REQ_STATUS, NULL, 0);  /* request sound engine status */

    while ((!b_ready || !c_ready) && wait_ms < MAX_WAIT_MS) {
        vTaskDelay(pdMS_TO_TICKS(50));  /* smooth animation */
        wait_ms += 50;

        if (!b_ready) {
            b_ready = motor_comm_is_alive();
            if (b_ready) ESP_LOGI(TAG, "Board B ready after %d ms", wait_ms);
        }
        if (!c_ready) {
            i2c_connection_status_t status;
            i2c_connection_monitor_get_status(&status);
            c_ready = (status.audio_board == BOARD_STATUS_CONNECTED);
            if (c_ready) ESP_LOGI(TAG, "Board C ready after %d ms", wait_ms);
        }

        /* Continue from 70% → 90% while waiting for boards */
        int progress;
        if (b_ready && c_ready) {
            progress = 100;
        } else {
            progress = 70 + (wait_ms * 20) / MAX_WAIT_MS;
            if (progress > 90) progress = 90;
        }

        if (lvgl_port_lock(pdMS_TO_TICKS(100))) {
            if (s_boot_bar) {
                lv_bar_set_value(s_boot_bar, progress, LV_ANIM_OFF);
            }
            lvgl_port_unlock();
        }
    }
    if (!b_ready) ESP_LOGW(TAG, "Board B did not respond in %d ms", MAX_WAIT_MS);
    if (!c_ready) ESP_LOGW(TAG, "Board C did not respond in %d ms", MAX_WAIT_MS);

    /* Apply motor table for the restored mode — motors were configured
     * with defaults before Board B was online, so the detent counts
     * from the table were never sent. */
    if (b_ready) {
        apply_motor_table(s_current_mode);
        ESP_LOGI(TAG, "Boot: applied motor table for mode %s",
                 synthesizer_app_mode_name(s_current_mode));

        /* Snap both motors to calibrated zero so octave starts at 0 */
        motor_comm_snap_to_zero(0x03);
        vTaskDelay(pdMS_TO_TICKS(1000));  /* wait for PID transit */
        ESP_LOGI(TAG, "Boot: snap-to-zero complete");
    }

    /* Fill bar to 100% and hold briefly so user sees completion */
    if (lvgl_port_lock(pdMS_TO_TICKS(500))) {
        if (s_boot_bar) lv_bar_set_value(s_boot_bar, 100, LV_ANIM_ON);
        if (s_boot_logo) lv_obj_set_style_text_color(s_boot_logo, lv_color_hex(0x00FFCC), 0);
        lvgl_port_unlock();
    }
    vTaskDelay(pdMS_TO_TICKS(300));  /* let 100% animation play */

    /* All subsystems ready — switch from boot logo to main UI */
    synthesizer_app_show_page(PAGE_MAIN);

    /* Run mode-specific init that normally happens in
     * synthesizer_app_set_mode() — needed when the mode
     * is restored from NVS and no mode switch occurs.
     * Must run AFTER show_page(PAGE_MAIN) so sampler doesn't
     * steal the boot-bar animation. */
    if (b_ready && s_current_mode == SYNTH_MODE_SAMPLER) {
        sampler_mode_enter();
    }

    /* Enable LED strip now that init is complete */
    s_boot_done = true;
    led_refresh();

    /* Apply persisted hardware settings to Board C (ES8388 volumes) */
    if (c_ready) {
        ESP_LOGI(TAG, "Applying boot volume: SPK=%d%% HP=%d%%",
                 s_synth_state.speaker_vol, s_synth_state.hp_vol);
        sound_comm_set_speaker_vol(s_synth_state.speaker_vol);
        sound_comm_set_hp_vol(s_synth_state.hp_vol);
    }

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