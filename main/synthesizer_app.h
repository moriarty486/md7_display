/*
 * synthesizer_app.h — Multi-ESP32 Synthesizer Application (Board A)
 *
 * Serves as the main application entry point, initializing
 * all hardware subsystems and launching the UI.
 */
#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ── Page Enum ─────────────────────────────────── */
typedef enum {
    PAGE_MAIN = 0,
    PAGE_EFFECTS,
    PAGE_MOTOR_ASSIGN,
    PAGE_SETTINGS,
    PAGE_COUNT
} synthesizer_page_t;

esp_err_t synthesizer_app_init(void);
void synthesizer_app_run(void);
void synthesizer_app_show_page(synthesizer_page_t page);

#ifdef __cplusplus
}
#endif
