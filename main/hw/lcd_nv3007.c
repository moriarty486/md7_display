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
#include "freertos/queue.h"
#include <string.h>
#include <assert.h>
#include <stdlib.h>

static const char *TAG = "LCD_NV3007";

spi_device_handle_t lcd_spi_dev;

/* ── DMA flush task (Core 0) ────────────────────────────────────
 * LVGL renders on Core 1, signals this task via queue.
 * This task queues the DMA transfer and calls lv_display_flush_ready()
 * when complete — non-blocking from LVGL's perspective.          */

typedef struct {
    lv_display_t *disp;
    lv_area_t     area;
    uint8_t      *px_map;
    size_t        len;
} flush_req_t;

static QueueHandle_t s_flush_queue = NULL;
static volatile int   s_dma_chunks_pending = 0;
static lv_display_t  *s_flush_disp = NULL;

/* Post-DMA callback — ISR context! No logs, no locks. */
static void IRAM_ATTR dma_post_cb(spi_transaction_t *t)
{
    (void)t;
    if (s_dma_chunks_pending > 0) {
        if (__sync_sub_and_fetch(&s_dma_chunks_pending, 1) == 0) {
            lv_display_flush_ready(s_flush_disp);
            s_flush_disp = NULL;
        }
    }
}

static void flush_task(void *arg)
{
    (void)arg;
    flush_req_t req;
    while (xQueueReceive(s_flush_queue, &req, portMAX_DELAY) == pdTRUE) {
        /* my_flush_cb already sent 0x2A/0x2B/0x2C commands via polling.
         * We just need to DMA the pixel data. */
        #define CHUNK 32768
        size_t rem = req.len;
        uint8_t *ptr = req.px_map;
        uint8_t chunks = (uint8_t)((rem + CHUNK - 1) / CHUNK);
        s_flush_disp = req.disp;
        s_dma_chunks_pending = (int)chunks;

        spi_transaction_t *trans = calloc(chunks, sizeof(spi_transaction_t));
        assert(trans);
        for (uint8_t i = 0; i < chunks; i++) {
            size_t sz = (rem > CHUNK) ? CHUNK : rem;
            trans[i].length = sz * 8;
            trans[i].tx_buffer = ptr;
            trans[i].user = (void*)1;  /* DC=1 */
            spi_device_queue_trans(lcd_spi_dev, &trans[i], 0);
            ptr += sz; rem -= sz;
        }
        free(trans);
        #undef CHUNK

        /* Wait for ALL DMA chunks of THIS request to finish before
         * fetching the next one.  Without this, the next request
         * overwrites s_flush_disp / s_dma_chunks_pending while DMA
         * is still in flight → lv_display_flush_ready() called for
         * the wrong buffer → corrupted first-frame pixels.
         * The ISR (dma_post_cb) decrements the counter; this spins
         * only ~50-100 µs per chunk at 40 MHz.                     */
        while (s_dma_chunks_pending > 0) { /* spin */ }
    }
    vTaskDelete(NULL);
}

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
        .post_cb = dma_post_cb,
    };
    ESP_ERROR_CHECK(spi_bus_add_device(LCD_HOST, &dev_cfg, &lcd_spi_dev));

    /* Spawn flush task on Core 0 */
    s_flush_queue = xQueueCreate(16, sizeof(flush_req_t));
    xTaskCreatePinnedToCore(flush_task, "lcd_flush", 4096, NULL, 6,
                            NULL, 0);

    ESP_LOGI(TAG, "SPI initialised at %d MHz + DMA flush on core 0", (int)(LCD_SPI_CLK_HZ / 1000000));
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
    spi_device_polling_transmit(lcd_spi_dev, &t);
}

/** Send a single data byte */
void lcd_data(uint8_t data) {
    spi_transaction_t t = {
        .length = 8,
        .tx_data = {data},
        .flags = SPI_TRANS_USE_TXDATA,
        .user = (void *)1, /* DC=1 data */
    };
    spi_device_polling_transmit(lcd_spi_dev, &t);
}

/* ================================================================ */
/*  Platform callbacks for LVGL NV3007 driver  (from lvgl.c)        */
/* ================================================================ */

/**
 * Send a command + optional parameters to the NV3007 (blocking / polling).
 */
void nv3007_send_cmd(lv_display_t *disp, const uint8_t *cmd,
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
    ret = spi_device_polling_transmit(lcd_spi_dev, &t);
    assert(ret == ESP_OK);

    /* --- send parameter byte(s) with DC=1 (if any) --- */
    if (param && param_size > 0) {
        memset(&t, 0, sizeof(t));
        t.length = param_size * 8;
        t.tx_buffer = param;
        t.user = (void *)1; /* DC=1 → data */
        ret = spi_device_polling_transmit(lcd_spi_dev, &t);
        assert(ret == ESP_OK);
    }
}

/**
 * Send pixel data via flush task (non-blocking, ~µs).
 * LVGL calls this from Core 1; the command byte + column/page setup
 * have already been sent by nv3007_send_cmd in my_flush_cb.
 * Pixel data is deferred to Core 0's flush task + DMA.
 * DMA completion → dma_post_cb → lv_display_flush_ready().
 */
void nv3007_send_color(lv_display_t *disp, const uint8_t *cmd,
                              size_t cmd_size, uint8_t *param,
                              size_t param_size)
{
    /* Send command byte (RAMWR 0x2C) via polling — 1 byte, ~1µs */
    spi_transaction_t t = {0};
    t.length = (int)cmd_size * 8;
    t.tx_buffer = cmd;
    t.user = (void *)0;
    spi_device_polling_transmit(lcd_spi_dev, &t);

    if (param_size == 0) {
        lv_display_flush_ready(disp);
        return;
    }

    /* Push pixel data to flush task on Core 0 — returns immediately.
     * The area info was already sent to the LCD via nv3007_send_cmd. */
    flush_req_t req = { .disp = disp, .px_map = param, .len = param_size, .area = {0} };
    if (!xQueueSend(s_flush_queue, &req, 0)) {
        ESP_LOGW(TAG, "Flush queue full — flushing inline");
        /* Fallback: do a blocking flush if the queue is backed up */
        #define CHUNK 32768
        size_t rem = param_size;
        uint8_t *ptr = param;
        while (rem > 0) {
            size_t sz = (rem > CHUNK) ? CHUNK : rem;
            spi_transaction_t dt = { .length = sz * 8, .tx_buffer = ptr, .user = (void*)1 };
            spi_device_polling_transmit(lcd_spi_dev, &dt);
            ptr += sz; rem -= sz;
        }
        #undef CHUNK
        lv_display_flush_ready(disp);
    }
}

/* ================================================================ */
/*  Custom flush callback  (from lvgl.c)                            */
/* ================================================================ */
void my_flush_cb(lv_display_t *disp, const lv_area_t *area,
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
