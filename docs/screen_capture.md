# LVGL Screen Capture — BMP over Serial

Capture the exact LVGL display framebuffer as a BMP file without any filesystem,
SD card, or extra RAM. Reads directly from the display's draw buffer and streams
hex-encoded BMP data over UART0 (stdout).

## Files

| File | Purpose |
|------|---------|
| `main/screen_capture.h` | Public API — single `screen_capture()` function |
| `main/screen_capture.c` | Implementation: get framebuffer → build BMP header → hex stream |
| `scripts/screen_capture_decode.py` | Host-side decoder: hex stream → .bmp file |

## Quick Start

### 1. Add to CMakeLists.txt
```cmake
idf_component_register(SRCS "screen_capture.c" ...
```

### 2. Include and trigger
```c
#include "screen_capture.h"

// One-shot capture 3 seconds after boot
lv_timer_t *t = lv_timer_create(screen_capture_timer_cb, 3000, NULL);

static void screen_capture_timer_cb(lv_timer_t *t) {
    screen_capture();
    lv_timer_delete(t);  // one-shot
}
```

### 3. Flash and capture
```bash
# Build & flash
idf.py build flash

# Monitor and save output
idf.py monitor 2>&1 | tee /tmp/serial_capture.txt
# Wait for "<<<BMP_END>>>" then Ctrl+]

# Decode
python3 scripts/screen_capture_decode.py /tmp/serial_capture.txt screenshot.bmp
open screenshot.bmp
```

### 4. Automatic decode from ESP-IDF extension log
If using the VS Code ESP-IDF extension, find the log at:
```
build/log/idf_py_stdout_output_XXXXX
```
Then:
```bash
python3 scripts/screen_capture_decode.py build/log/idf_py_stdout_output_XXXXX screenshot.bmp
```

## How It Works

```
┌─────────────────────────────────────────────────────┐
│ ESP32                                                │
│                                                      │
│  lv_display_get_buf_active()  ← zero-copy read       │
│         ↓                                            │
│  framebuffer (RGB565 SWAPPED)                        │
│         ↓                                            │
│  byte-swap each 16-bit pair → standard RGB565        │
│         ↓                                            │
│  build BMP header on stack (70 bytes)                │
│         ↓                                            │
│  hex-encode everything → write(1, ...)               │
│         ↓                                            │
│  "<<<BMP_START>>>\n<size_hex>\n<hex_data><<<BMP_END>>>│
│                                                      │
└──────────────────────┬──────────────────────────────┘
                       │ UART0 / stdout
                       ↓
┌─────────────────────────────────────────────────────┐
│ Host (macOS)                                         │
│                                                      │
│  serial_capture.txt                                  │
│         ↓                                            │
│  screen_capture_decode.py                            │
│    - finds markers                                   │
│    - extracts hex between them                       │
│    - bytes.fromhex() → raw BMP                       │
│         ↓                                            │
│  screenshot.bmp (pixel-perfect)                      │
│                                                      │
└─────────────────────────────────────────────────────┘
```

## Technical Details

- **Zero extra RAM**: reads directly from display's active draw buffer
- **No filesystem needed**: no LittleFS, SPIFFS, or SD card
- **No LV_USE_SNAPSHOT required**: bypasses `lv_snapshot_take`
- **Handles RGB565_SWAPPED**: automatically byte-swaps for standard BMP
- **BMP format**: 16-bit RGB565 with BITFIELDS (BI_BITFIELDS compression)
- **428×142 frame** → ~122 KB BMP → ~244 KB hex stream → ~2 seconds at 1 Mbps

## Troubleshooting

| Problem | Fix |
|---------|-----|
| `lv_snapshot_take failed` | Old code path — update to framebuffer-direct version |
| `uart driver error` | Using raw UART API — switch to `write(1,...)` (stdout) |
| Port busy | Kill extension monitor: `lsof /dev/cu.usbmodem* | awk '{print $2}' | xargs kill -9` |
| No markers in file | Check `build/log/idf_py_stdout_output_*` instead |
| Colors wrong | Check byte-swap logic when `cf == LV_COLOR_FORMAT_RGB565_SWAPPED` |
