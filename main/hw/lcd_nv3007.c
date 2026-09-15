/*
 * lcd_nv3007.c — NV3007 LCD hardware driver
 * Extracted from synthesizer_app.c — do not modify register sequence.
 */
#include "hw/lcd_nv3007.h"
#include "core/pin_config_a.h"
#include "esp_log.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "LCD_NV3007";

spi_device_handle_t lcd_spi_dev;

/* ── Power supply ──────────────────────────────── */

void pwr_supply_init(void) {
    /* Drive LED data line LOW before power-up — prevents WS2812
     * from latching floating-line noise as colour data.         */
    gpio_config_t led_cfg = {
        .pin_bit_mask = 1ULL << PIN_LED_STRIP,
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&led_cfg);
    gpio_set_level(PIN_LED_STRIP, 0);

    ESP_LOGI(TAG, "Power supply pins removed — no longer controlled by Board A");
}

/* ================================================================ */
/*  Hardware reset  (from lvgl.c)                                   */
/* ================================================================ */
void lcd_hw_reset(void) {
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
void spi_pre_transfer_cb(spi_transaction_t *t) {
    int dc = (int)(intptr_t)t->user;
    gpio_set_level(PIN_LCD_DC, dc);
}

/* ================================================================ */
/*  SPI bus + device initialisation  (from lvgl.c)                  */
/* ================================================================ */
void lcd_spi_init(void) {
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
        .max_transfer_sz = LCD_SPI_CHUNK_SIZE,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_HOST, &bus_cfg, SPI_DMA_CH_AUTO));

    /* Attach the LCD as an SPI device */
    const spi_device_interface_config_t dev_cfg = {
        .clock_speed_hz = LCD_SPI_CLK_HZ,
        .mode = 0,
        .spics_io_num = PIN_LCD_CS,
        .queue_size = 1,
        .pre_cb = spi_pre_transfer_cb,
    };
    ESP_ERROR_CHECK(spi_bus_add_device(LCD_HOST, &dev_cfg, &lcd_spi_dev));

    ESP_LOGI(TAG, "SPI initialised at %d MHz (blocking flush)",
             (int)(LCD_SPI_CLK_HZ / 1000000));
}

/* ================================================================ */
/*  Raw SPI helpers  (from lvgl.c)                                  */
/* ================================================================ */

/** Send a single command byte (no params) */
void lcd_cmd(uint8_t cmd) {
    spi_transaction_t t = {
        .length = 8,
        .tx_data = {cmd},
        .flags = SPI_TRANS_USE_TXDATA,
        .user = (void *)0, /* DC=0 command */
    };
    ESP_ERROR_CHECK(spi_device_polling_transmit(lcd_spi_dev, &t));
}

/** Send a single data byte */
void lcd_data(uint8_t data) {
    spi_transaction_t t = {
        .length = 8,
        .tx_data = {data},
        .flags = SPI_TRANS_USE_TXDATA,
        .user = (void *)1, /* DC=1 data */
    };
    ESP_ERROR_CHECK(spi_device_polling_transmit(lcd_spi_dev, &t));
}

/** Send a command followed by 4 parameter bytes — 2 SPI transactions
 *  instead of 5.  Used by the display flush window setup, where the
 *  per-transaction driver overhead (bus lock + ISR handshake) is the
 *  dominant cost for small partial-mode areas. */
void lcd_cmd4(uint8_t cmd, const uint8_t *params) {
    spi_transaction_t t = {
        .length = 8,
        .tx_data = {cmd},
        .flags = SPI_TRANS_USE_TXDATA,
        .user = (void *)0, /* DC=0 command */
    };
    ESP_ERROR_CHECK(spi_device_polling_transmit(lcd_spi_dev, &t));
    spi_transaction_t d = {
        .length = 32,
        .tx_buffer = params,
        .user = (void *)1, /* DC=1 data */
    };
    ESP_ERROR_CHECK(spi_device_polling_transmit(lcd_spi_dev, &d));
}

/* ================================================================ */
/*  Raw NV3007 init sequence  (from lvgl.c — DO NOT MODIFY)        */
/* ================================================================ */
void lcd_raw_init(void) {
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
