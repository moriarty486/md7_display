/*
 * LVGL v9 + ESP-IDF 5.x + NV3007 Display Example
 *
 * Uses:
 *   - lvgl/lvgl built-in NV3007 driver (lv_nv3007_create)
 *   - espressif/esp_lvgl_port for LVGL tick & task management
 *   - ESP-IDF SPI driver for the transport layer
 *
 * ── Pin mapping ───────────────────────────────────────────────────
 *   SDA (MOSI) → GPIO 38      SCL (SCK)  → GPIO 41
 *   CS         → GPIO 42      RS  (DC)   → GPIO 39
 *   RESET      → GPIO 40
 * ── Resolution: 142 × 428 ────────────────────────────────────────
 */

#include <stdio.h>
#include <string.h>

/* ESP-IDF */
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* LVGL */
/*  */
#include "lvgl.h"
#include "src/drivers/display/lcd/lv_lcd_generic_mipi.h"

/* Espressif LVGL port (handles lv_tick + lv_timer_handler task) */
#include "esp_lvgl_port.h"

/* WS2812 LED strip */
#include "led_strip.h"

static const char *TAG = "nv3007_demo";

/* ── Hardware configuration ─────────────────────────────────────── */
#define LCD_HOST SPI2_HOST
#define LCD_H_RES 428
#define LCD_V_RES 142

#define PIN_NUM_SDA 38 /* MOSI */
#define PIN_NUM_SCL 48 /* SCK  */
#define PIN_NUM_CS 47
#define PIN_NUM_RS 39 /* DC   */
#define PIN_NUM_RESET 40

#define LCD_SPI_CLK_HZ (10 * 1000 * 1000) /* 10 MHz */
#define DRAW_BUF_LINES 50				  /* lines per draw buffer */

/* ── Power supply pin configuration ────────────────────────────── */
#define PIN_NUM_5V_EN_AMP 4	 /* 5V_EN_AMP */
#define PIN_NUM_TFT_3V0_EN 5 /* TFT_3V0_EN */
#define PIN_NUM_5V_EN 6		 /* 5V_EN */
#define PIN_NUM_AVDD_EN 7	 /* AVDD_EN */

/* ── WS2812 LED strip configuration ────────────────────────────── */
#define LED_STRIP_GPIO 8
#define LED_STRIP_NUM_LEDS 14

static led_strip_handle_t led_strip;

/* ── Button configuration (12 buttons) ──────────────────────────── */
#define NUM_BUTTONS 12
static const int button_pins[NUM_BUTTONS] = {
	15, 16, 17, 18,  /* Buttons 0-3 */
	9,  10, 11, 12,  /* Buttons 4-7 */
	13, 14, 21, 2    /* Buttons 8-11 */
};
static uint32_t button_state = 0;
static uint32_t button_state_prev = 0;

/* ================================================================ */
/*  Power supply pin initialization                                  */
/* ================================================================ */
/**
 * Initialise power supply enable pins (IO4, IO5, IO6, IO7) as outputs
 * and set them HIGH to enable all power supplies.
 */
static void pwr_supply_init(void) {
	gpio_config_t pwr_cfg = {
		.pin_bit_mask = (1ULL << PIN_NUM_5V_EN_AMP) |
						(1ULL << PIN_NUM_TFT_3V0_EN) | (1ULL << PIN_NUM_5V_EN) |
						(1ULL << PIN_NUM_AVDD_EN),
		.mode = GPIO_MODE_OUTPUT,
	};
	gpio_config(&pwr_cfg);

	/* Set all power supply pins HIGH */
	gpio_set_level(PIN_NUM_5V_EN_AMP, 1);
	gpio_set_level(PIN_NUM_TFT_3V0_EN, 1);
	gpio_set_level(PIN_NUM_5V_EN, 1);
	gpio_set_level(PIN_NUM_AVDD_EN, 1);

	ESP_LOGI(TAG,
			 "Power supply pins initialized (IO4, IO5, IO6, IO7 all HIGH)");
}

/**
 * Initialise the WS2812 LED strip on GPIO 8 using the RMT backend
 * and set all LEDs to white.
 */
static void led_strip_init_white(void) {
	led_strip_config_t strip_config = {
		.strip_gpio_num = LED_STRIP_GPIO,
		.max_leds = LED_STRIP_NUM_LEDS,
		.led_pixel_format = LED_PIXEL_FORMAT_GRB,
		.led_model = LED_MODEL_WS2812,
		.flags.invert_out = false,
	};
	led_strip_rmt_config_t rmt_config = {
		.clk_src = RMT_CLK_SRC_DEFAULT,
		.resolution_hz = 10 * 1000 * 1000, /* 10 MHz */
		.flags.with_dma = false,
	};
	ESP_ERROR_CHECK(
		led_strip_new_rmt_device(&strip_config, &rmt_config, &led_strip));

	/* Set all 8 LEDs to white (R=255, G=255, B=255) */
	for (int i = 0; i < LED_STRIP_NUM_LEDS; i++) {
		led_strip_set_pixel(led_strip, i, 255, 255, 255);
	}
	led_strip_refresh(led_strip);

	ESP_LOGI(TAG, "WS2812 LED strip: all %d LEDs set to WHITE (GPIO %d)",
			 LED_STRIP_NUM_LEDS, LED_STRIP_GPIO);
}

/* ================================================================ */
/*  Button GPIO initialization                                       */
/* ================================================================ */
/**
 * Initialize all 12 buttons as GPIO inputs with pull-up resistors
 */
static void button_init(void) {
	gpio_config_t btn_cfg = {
		.pin_bit_mask = 0,
		.mode = GPIO_MODE_INPUT,
		.pull_up_en = GPIO_PULLUP_DISABLE,
		.pull_down_en = GPIO_PULLDOWN_DISABLE,
		.intr_type = GPIO_INTR_DISABLE,
	};

	/* Build the pin mask for all 12 buttons */
	for (int i = 0; i < NUM_BUTTONS; i++) {
		btn_cfg.pin_bit_mask |= (1ULL << button_pins[i]);
	}

	gpio_config(&btn_cfg);
	ESP_LOGI(TAG, "Button GPIO initialized - 12 buttons configured as inputs");
}

/* ================================================================ */
/*  Button monitoring task                                           */
/* ================================================================ */
/**
 * FreeRTOS task to continuously read button states and print changes
 */
static void button_monitor_task(void ) {//*pvParameters
	ESP_LOGI(TAG, "Button monitor task started");
	
	const TickType_t poll_interval = pdMS_TO_TICKS(50); /* 50ms debounce */
	
	while (1) {
		/* Read current state of all buttons */
		uint32_t current_state = 0;
		for (int i = 0; i < NUM_BUTTONS; i++) {
			uint32_t pin_state = gpio_get_level(button_pins[i]);
			if (pin_state == 0) { /* Button pressed (active low) */
				current_state |= (1 << i);
			}
		}

		/* Check if any button state changed */
		uint32_t changed = current_state ^ button_state_prev;
		
		if (changed != 0) {
			/* Print detailed button status */
			ESP_LOGI(TAG, "=== Button Status ===");
			for (int i = 0; i < NUM_BUTTONS; i++) {
				const char *state = (current_state & (1 << i)) ? "PRESSED" : "RELEASED";
				ESP_LOGI(TAG, "Button %2d: IO%-2d [%s]", i, button_pins[i], state);
			}
			ESP_LOGI(TAG, "====================");
			
			button_state_prev = current_state;
		}

		vTaskDelay(poll_interval);
	}
}

/* ── SPI handle (used by the send callbacks) ────────────────────── */
static spi_device_handle_t spi_dev;

/* ================================================================ */
/*  Platform callbacks for LVGL NV3007 driver  test github first commit             */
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
/*  SPI pre-transfer callback – sets DC (RS) line                   */
/* ================================================================ */
static void spi_pre_transfer_cb(spi_transaction_t *t) {
	int dc = (int)(intptr_t)t->user;
	gpio_set_level(PIN_NUM_RS, dc);
}

/* ================================================================ */
/*  Hardware reset                                                   */
/* ================================================================ */
static void lcd_hw_reset(void) {
	gpio_config_t rst_cfg = {
		.pin_bit_mask = 1ULL << PIN_NUM_RESET,
		.mode = GPIO_MODE_OUTPUT,
	};
	gpio_config(&rst_cfg);

	gpio_set_level(PIN_NUM_RESET, 1);
	vTaskDelay(pdMS_TO_TICKS(100));
	gpio_set_level(PIN_NUM_RESET, 0);
	vTaskDelay(pdMS_TO_TICKS(120));
	gpio_set_level(PIN_NUM_RESET, 1);
	vTaskDelay(pdMS_TO_TICKS(120));
}

/* ================================================================ */
/*  SPI bus + device initialisation                                  */
/* ================================================================ */
static void spi_init(void) {
	/* Configure DC (RS) pin as output */
	gpio_config_t dc_cfg = {
		.pin_bit_mask = 1ULL << PIN_NUM_RS,
		.mode = GPIO_MODE_OUTPUT,
	};
	gpio_config(&dc_cfg);

	/* Initialise SPI bus */
	const spi_bus_config_t bus_cfg = {
		.mosi_io_num = PIN_NUM_SDA,
		.miso_io_num = -1,
		.sclk_io_num = PIN_NUM_SCL,
		.quadwp_io_num = -1,
		.quadhd_io_num = -1,
		.max_transfer_sz = LCD_H_RES * LCD_V_RES * 2 + 8,
	};
	ESP_ERROR_CHECK(spi_bus_initialize(LCD_HOST, &bus_cfg, SPI_DMA_CH_AUTO));

	/* Attach the LCD as an SPI device */
	const spi_device_interface_config_t dev_cfg = {
		.clock_speed_hz = LCD_SPI_CLK_HZ,
		.mode = 0,
		.spics_io_num = PIN_NUM_CS,
		.queue_size = 7,
		.pre_cb = spi_pre_transfer_cb,
	};
	ESP_ERROR_CHECK(spi_bus_add_device(LCD_HOST, &dev_cfg, &spi_dev));
}

/* ================================================================ */
/*  Raw SPI helpers – bypass LVGL to test display directly          */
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

/** Send multiple data bytes */
static void lcd_data_buf(const uint8_t *buf, size_t len) {
	spi_transaction_t t = {
		.length = len * 8,
		.tx_buffer = buf,
		.user = (void *)1,
	};
	spi_device_polling_transmit(spi_dev, &t);
}

/**
 * Raw NV3007 init sequence from the vendor datasheet.
 * This bypasses LVGL's built-in init to verify the hardware works.
 */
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

	ESP_LOGI(TAG, "Raw LCD init complete");
}

/**
 * Set the drawing window then fill with a solid RGB565 color.
 * Column range 0x0C..0x99 (12..153 → 142 pixels)
 * Row    range 0x00..0x1AB (0..427 → 428 pixels)
 */
static void lcd_fill_color(uint16_t color) {
	/* Column address set */
	lcd_cmd(0x2A);
	lcd_data(0x00);
	lcd_data(0x0C); /* start col = 12 */
	lcd_data(0x00);
	lcd_data(0x99); /* end   col = 153 */

	/* Row address set */
	lcd_cmd(0x2B);
	lcd_data(0x00);
	lcd_data(0x00); /* start row = 0 */
	lcd_data(0x01);
	lcd_data(0xAB); /* end   row = 427 */

	/* Memory write */
	lcd_cmd(0x2C);

	/* Fill: 142 × 428 = 60,776 pixels × 2 bytes = 121,552 bytes */
	uint8_t hi = (color >> 8) & 0xFF;
	uint8_t lo = color & 0xFF;

	/* Send in row-sized chunks to avoid huge single transaction */
	uint8_t row_buf[142 * 2];
	for (int i = 0; i < 142; i++) {
		row_buf[i * 2] = hi;
		row_buf[i * 2 + 1] = lo;
	}
	for (int row = 0; row < 428; row++) {
		lcd_data_buf(row_buf, sizeof(row_buf));
	}
}

/* ================================================================ */
/*  Custom flush callback for bare lv_display (no MIPI driver)      */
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
/*  app_main                                                         */
/* ================================================================ */
void app_main(void) {
	
	
	button_init();
	
	
	ESP_LOGI(TAG, "Hardware reset");
	lcd_hw_reset();

	ESP_LOGI(TAG, "Initialising power supply pins");
	pwr_supply_init();

	ESP_LOGI(TAG, "Initialising SPI bus @ %d Hz", LCD_SPI_CLK_HZ);
	spi_init();

	/* ── Initialise esp_lvgl_port (starts LVGL tick + handler task) ── */
	ESP_LOGI(TAG, "Initialising LVGL port");
	const lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
	ESP_ERROR_CHECK(lvgl_port_init(&port_cfg));

	ESP_LOGI(TAG, "Creating LVGL display (428x142 landscape, 180° rotated)");

	if (lvgl_port_lock(0)) {
		/* Run vendor init first */
		ESP_LOGI(TAG, "Running vendor init sequence");
		lcd_raw_init();

		/* MADCTL 0xA0 (MV+MY) for landscape rotated 180° from 0x60.
		 * 0x60 = MV+MX (original), 0xA0 = MV+MY (flipped both axes). */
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

		/* Software-only 180° rotation — MADCTL stays at 0xE0 */
		lv_display_set_rotation(disp, LV_DISPLAY_ROTATION_0);

		/* ---- Landscape Demo UI (428 wide × 142 tall) ---- */
		lv_obj_t *scr = lv_display_get_screen_active(disp);
		lv_obj_set_style_bg_color(scr, lv_color_hex(0x003a57), LV_PART_MAIN);
		lv_obj_set_style_pad_all(scr, 6, LV_PART_MAIN);

		/* ── Left panel: icon + title ── */
		lv_obj_t *icon = lv_label_create(scr);
		lv_obj_set_style_text_color(icon, lv_color_hex(0x2196F3), LV_PART_MAIN);
		lv_label_set_text(icon, LV_SYMBOL_HOME);
		lv_obj_align(icon, LV_ALIGN_LEFT_MID, 8, -20);

		lv_obj_t *title = lv_label_create(scr);
		lv_obj_set_style_text_color(title, lv_color_hex(0xFFFFFF),
									LV_PART_MAIN);
		lv_label_set_text(title, "MD 2026!");
		lv_obj_align(title, LV_ALIGN_LEFT_MID, 8, 0);

		lv_obj_t *sub = lv_label_create(scr);
		lv_obj_set_style_text_color(sub, lv_color_hex(0xAACCFF), LV_PART_MAIN);
		lv_label_set_text(sub, "428x142");
		lv_obj_align(sub, LV_ALIGN_LEFT_MID, 8, 18);

		/* Green status */
		lv_obj_t *dot = lv_obj_create(scr);
		lv_obj_set_size(dot, 8, 8);
		lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, LV_PART_MAIN);
		lv_obj_set_style_bg_color(dot, lv_color_hex(0x4CAF50), LV_PART_MAIN);
		lv_obj_set_style_border_width(dot, 0, LV_PART_MAIN);
		lv_obj_align(dot, LV_ALIGN_LEFT_MID, 8, 38);

		lv_obj_t *status = lv_label_create(scr);
		lv_obj_set_style_text_color(status, lv_color_hex(0x4CAF50),
									LV_PART_MAIN);
		lv_label_set_text(status, "Claude");
		lv_obj_align(status, LV_ALIGN_LEFT_MID, 22, 38);

		/* ── Vertical separator ── */
		lv_obj_t *vsep = lv_obj_create(scr);
		lv_obj_set_size(vsep, 2, 110);
		lv_obj_set_style_bg_color(vsep, lv_color_hex(0x2196F3), LV_PART_MAIN);
		lv_obj_set_style_border_width(vsep, 0, LV_PART_MAIN);
		lv_obj_set_style_radius(vsep, 0, LV_PART_MAIN);
		lv_obj_align(vsep, LV_ALIGN_LEFT_MID, 75, 0);

		/* ── Middle: 3 info cards in a row ── */
		/* Card 1: CPU */
		lv_obj_t *card1 = lv_obj_create(scr);
		lv_obj_set_size(card1, 90, 55);
		lv_obj_set_style_bg_color(card1, lv_color_hex(0x004a6b), LV_PART_MAIN);
		lv_obj_set_style_border_width(card1, 1, LV_PART_MAIN);
		lv_obj_set_style_border_color(card1, lv_color_hex(0x2196F3),
									  LV_PART_MAIN);
		lv_obj_set_style_radius(card1, 6, LV_PART_MAIN);
		lv_obj_set_style_pad_all(card1, 4, LV_PART_MAIN);
		lv_obj_align(card1, LV_ALIGN_LEFT_MID, 88, -30);

		lv_obj_t *c1_icon = lv_label_create(card1);
		lv_obj_set_style_text_color(c1_icon, lv_color_hex(0x2196F3),
									LV_PART_MAIN);
		lv_label_set_text(c1_icon, LV_SYMBOL_CHARGE " CPU");
		lv_obj_align(c1_icon, LV_ALIGN_TOP_MID, 0, 0);

		lv_obj_t *c1_val = lv_label_create(card1);
		lv_obj_set_style_text_color(c1_val, lv_color_hex(0xFFFFFF),
									LV_PART_MAIN);
		lv_label_set_text(c1_val, "160MHz");
		lv_obj_align(c1_val, LV_ALIGN_BOTTOM_MID, 0, 0);

		/* Card 2: RAM */
		lv_obj_t *card2 = lv_obj_create(scr);
		lv_obj_set_size(card2, 90, 55);
		lv_obj_set_style_bg_color(card2, lv_color_hex(0x004a6b), LV_PART_MAIN);
		lv_obj_set_style_border_width(card2, 1, LV_PART_MAIN);
		lv_obj_set_style_border_color(card2, lv_color_hex(0x2196F3),
									  LV_PART_MAIN);
		lv_obj_set_style_radius(card2, 6, LV_PART_MAIN);
		lv_obj_set_style_pad_all(card2, 4, LV_PART_MAIN);
		lv_obj_align(card2, LV_ALIGN_LEFT_MID, 185, -30);

		lv_obj_t *c2_icon = lv_label_create(card2);
		lv_obj_set_style_text_color(c2_icon, lv_color_hex(0x2196F3),
									LV_PART_MAIN);
		lv_label_set_text(c2_icon, LV_SYMBOL_DRIVE " RAM");
		lv_obj_align(c2_icon, LV_ALIGN_TOP_MID, 0, 0);

		lv_obj_t *c2_val = lv_label_create(card2);
		lv_obj_set_style_text_color(c2_val, lv_color_hex(0xFFFFFF),
									LV_PART_MAIN);
		lv_label_set_text(c2_val, "253 KB");
		lv_obj_align(c2_val, LV_ALIGN_BOTTOM_MID, 0, 0);

		/* Card 3: SPI */
		lv_obj_t *card3 = lv_obj_create(scr);
		lv_obj_set_size(card3, 90, 55);
		lv_obj_set_style_bg_color(card3, lv_color_hex(0x004a6b), LV_PART_MAIN);
		lv_obj_set_style_border_width(card3, 1, LV_PART_MAIN);
		lv_obj_set_style_border_color(card3, lv_color_hex(0x2196F3),
									  LV_PART_MAIN);
		lv_obj_set_style_radius(card3, 6, LV_PART_MAIN);
		lv_obj_set_style_pad_all(card3, 4, LV_PART_MAIN);
		lv_obj_align(card3, LV_ALIGN_LEFT_MID, 282, -30);

		lv_obj_t *c3_icon = lv_label_create(card3);
		lv_obj_set_style_text_color(c3_icon, lv_color_hex(0x2196F3),
									LV_PART_MAIN);
		lv_label_set_text(c3_icon, LV_SYMBOL_WIFI " SPI");
		lv_obj_align(c3_icon, LV_ALIGN_TOP_MID, 0, 0);

		lv_obj_t *c3_val = lv_label_create(card3);
		lv_obj_set_style_text_color(c3_val, lv_color_hex(0xFFFFFF),
									LV_PART_MAIN);
		lv_label_set_text(c3_val, "10 MHz");
		lv_obj_align(c3_val, LV_ALIGN_BOTTOM_MID, 0, 0);

		/* ── Bottom row: LVGL + ESP32-S3 info + button ── */
		lv_obj_t *info = lv_label_create(scr);
		lv_obj_set_style_text_color(info, lv_color_hex(0xAACCFF), LV_PART_MAIN);
		lv_label_set_text(info, "LVGL v9  |  ESP32-S3");
		lv_obj_align(info, LV_ALIGN_BOTTOM_LEFT, 88, -8);

		lv_obj_t *btn = lv_button_create(scr);
		lv_obj_set_size(btn, 90, 30);
		lv_obj_align(btn, LV_ALIGN_BOTTOM_RIGHT, -8, -5);
		lv_obj_set_style_bg_color(btn, lv_color_hex(0x2196F3), LV_PART_MAIN);

		lv_obj_t *btn_label = lv_label_create(btn);
		lv_label_set_text(btn_label, LV_SYMBOL_OK " Hello!");
		lv_obj_center(btn_label);

		lvgl_port_unlock();
	}

	ESP_LOGI(TAG, "LVGL is running with NV3007 display (428x142 landscape)");

	/* ── Initialise WS2812 LED strip (all white) ── */
	led_strip_init_white();
	button_monitor_task();
}
