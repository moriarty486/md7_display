/*
 * screen_capture.c — Capture LVGL display framebuffer → BMP over Serial
 *
 * Reads directly from the display's active draw buffer (zero extra RAM for
 * pixel data — no lv_snapshot_take needed). Builds a BMP header in a small
 * stack buffer and streams everything over UART0 hex-encoded.
 *
 * Host-side: scripts/screen_capture_decode.py
 */
#include "hw/screen_capture.h"
#include "hw/power_in_midi.h"
#include "lvgl.h"
#include "esp_lvgl_port.h"
#include "esp_log.h"
#include <stdbool.h>
#include <string.h>
#include <unistd.h>

static const char *TAG = "screen_cap";

#define MARKER_START  "<<<BMP_START>>>"
#define MARKER_END    "<<<BMP_END>>>"
#define CHUNK_BYTES  512

static const char hex_chars[] = "0123456789ABCDEF";

/* ── Output helpers ──
 * Normally stdout (ESP-IDF console: UART0 + USB-Serial-JTAG).  While USB MIDI
 * owns the Power In port, the debug console's CDC interface carries the same
 * stream.  Bytes are collected in chunks first: one USB CDC write per byte
 * would be thousands of USB transfers. */
#define CAP_BUF 256

typedef struct {
    char   buf[CAP_BUF];
    size_t n;
} cap_out_t;

static void cap_flush(cap_out_t *o) {
    if (o->n == 0) return;
    if (power_in_midi_console_connected()) {
        power_in_midi_console_write(o->buf, o->n, 2000);
    } else {
        write(1, o->buf, o->n);
    }
    o->n = 0;
}

static void cap_print(cap_out_t *o, const char *str) {
    while (*str) {
        o->buf[o->n++] = *str++;
        if (o->n == sizeof(o->buf)) cap_flush(o);
    }
}

static void cap_put_hex_byte(cap_out_t *o, uint8_t b) {
    o->buf[o->n++] = hex_chars[b >> 4];
    if (o->n == sizeof(o->buf)) cap_flush(o);
    o->buf[o->n++] = hex_chars[b & 0xF];
    if (o->n == sizeof(o->buf)) cap_flush(o);
}

static void cap_put_hex32(cap_out_t *o, uint32_t val) {
    char buf[9];
    for (int i = 7; i >= 0; i--) {
        buf[i] = hex_chars[val & 0xF];
        val >>= 4;
    }
    buf[8] = '\0';
    cap_print(o, buf);
}

/* ── Send a chunk of raw bytes as hex (no newline) ──
 * The dump runs on the LVGL task and streams the whole framebuffer as one hex
 * run, so it can hold that task for seconds while the host drains USB.  Core
 * 1's idle task then never runs and the 5 s task watchdog fires, printing a
 * BACKTRACE straight into the middle of a strip (measured: the last strip
 * corrupt at a random offset, every capture).  Yield once per 2 KB so idle
 * gets a slice and the watchdog stays fed. */
#define CAPTURE_YIELD_BYTES 2048

static void cap_put_hex_chunk(cap_out_t *o, const uint8_t *data, size_t len) {
    for (size_t i = 0; i < len; i++) {
        cap_put_hex_byte(o, data[i]);
        if ((i & (CAPTURE_YIELD_BYTES - 1)) == (CAPTURE_YIELD_BYTES - 1)) {
            cap_flush(o);
            vTaskDelay(1);
        }
    }
}

/* ── Build BMP header in a small stack buffer ───── */
static void bmp_header(uint8_t hdr[70], uint32_t w, uint32_t h,
                       uint32_t *pixel_offset, uint32_t *row_total) {
    uint32_t row_raw = w * 2;
    uint32_t row_pad = (4 - (row_raw & 3)) & 3;
    *row_total = row_raw + row_pad;
    *pixel_offset = 54 + 12;
    uint32_t file_size = *pixel_offset + (*row_total) * h;

    memset(hdr, 0, 70);
    /* BMP file header */
    hdr[0] = 'B'; hdr[1] = 'M';
    hdr[2] = file_size & 0xFF;       hdr[3] = (file_size >> 8) & 0xFF;
    hdr[4] = (file_size >> 16) & 0xFF; hdr[5] = (file_size >> 24) & 0xFF;
    hdr[10] = (*pixel_offset) & 0xFF; hdr[11] = ((*pixel_offset) >> 8) & 0xFF;
    hdr[12] = ((*pixel_offset) >> 16) & 0xFF; hdr[13] = ((*pixel_offset) >> 24) & 0xFF;
    /* DIB header (40 + 12 bitfields) */
    hdr[14] = 52;
    hdr[18] = w & 0xFF;  hdr[19] = (w >> 8) & 0xFF;
    hdr[20] = (w >> 16) & 0xFF; hdr[21] = (w >> 24) & 0xFF;
    hdr[22] = h & 0xFF;  hdr[23] = (h >> 8) & 0xFF;
    hdr[24] = (h >> 16) & 0xFF; hdr[25] = (h >> 24) & 0xFF;
    hdr[26] = 1;                      /* planes */
    hdr[28] = 16;                     /* bpp */
    hdr[30] = 3;                      /* BI_BITFIELDS */
    /* RGB565 masks: R=0xF800, G=0x07E0, B=0x001F */
    hdr[54] = 0x00; hdr[55] = 0xF8;  hdr[56] = 0x00; hdr[57] = 0x00;
    hdr[58] = 0xE0; hdr[59] = 0x07;  hdr[60] = 0x00; hdr[61] = 0x00;
    hdr[62] = 0x1F; hdr[63] = 0x00;  hdr[64] = 0x00; hdr[65] = 0x00;
}

/* ── Public API ─────────────────────────────────── */
void screen_capture(void) {
    /* Step 1: Get display's active framebuffer (zero extra RAM) */
    if (!lvgl_port_lock(0)) {
        ESP_LOGE(TAG, "Cannot acquire LVGL lock");
        return;
    }

    lv_display_t *disp = lv_display_get_default();
    if (!disp) {
        ESP_LOGE(TAG, "No display");
        lvgl_port_unlock();
        return;
    }

    lv_draw_buf_t *draw_buf = lv_display_get_buf_active(disp);
    if (!draw_buf || !draw_buf->data) {
        ESP_LOGE(TAG, "No active framebuffer");
        lvgl_port_unlock();
        return;
    }

    uint32_t w = draw_buf->header.w;
    uint32_t h = draw_buf->header.h;
    const uint8_t *fb = draw_buf->data;
    bool need_swap = (draw_buf->header.cf == LV_COLOR_FORMAT_RGB565_SWAPPED);

    ESP_LOGI(TAG, "FB: %" PRIu32 "x%" PRIu32 " cf=%d swap=%d", w, h,
             draw_buf->header.cf, need_swap);
    lvgl_port_unlock();

    /* Step 2: Build BMP header on stack (70 bytes) */
    uint8_t hdr[70];
    uint32_t pixel_offset, row_total;
    bmp_header(hdr, w, h, &pixel_offset, &row_total);

    uint32_t file_size = pixel_offset + row_total * h;
    uint32_t row_raw = w * 2;
    uint32_t row_pad = row_total - row_raw;

    ESP_LOGI(TAG, "BMP %" PRIu32 " bytes, streaming...", file_size);

    /* Step 3: Stream as one continuous hex string between markers */
    static cap_out_t out;      /* static: keep the buffer off tight stacks */
    out.n = 0;
    cap_print(&out, "\n" MARKER_START "\n");
    cap_put_hex32(&out, file_size);
    cap_print(&out, "\n");

    /* BMP header + pixel data — all hex, no newlines */
    cap_put_hex_chunk(&out, hdr, pixel_offset);

    /* Pixel rows (BMP is bottom-up, framebuffer is top-down) */
    static const uint8_t pad[4] = {0, 0, 0, 0};
    for (int y = h - 1; y >= 0; y--) {
        const uint8_t *row = fb + y * row_raw;
        if (need_swap) {
            for (size_t i = 0; i < row_raw; i += 2) {
                uint8_t pair[2] = {row[i + 1], row[i]};
                cap_put_hex_chunk(&out, pair, 2);
            }
        } else {
            cap_put_hex_chunk(&out, row, row_raw);
        }
        if (row_pad > 0) {
            cap_put_hex_chunk(&out, pad, row_pad);
        }
        if ((y & 7) == 0) {
            cap_flush(&out);
            vTaskDelay(1);   /* keep the watchdog fed */
        }
    }

    cap_print(&out, "\n" MARKER_END "\n");
    cap_flush(&out);
    ESP_LOGI(TAG, "Done. Run screen_capture_decode.py");
}
