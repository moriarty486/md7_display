/*
 * piano_keyboard.c — 13-key piano keyboard scanner
 * Multi-ESP32 Synthesizer - Board A
 *
 * Scans GPIO pins with debounce, detects press/release,
 * and calls registered callback with (note, velocity, on/off).
 */
#include "input/piano_keyboard.h"
#include "core/pin_config_a.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "driver/gpio.h"

static const char *TAG = "KB";

/* Scanned inputs: the 12 piano keys + the C_HIGH virtual key (the button
 * now lives on Board A). C_HIGH rides the same 10 ms scan as the piano
 * keys so it triggers just as promptly. Note: bit 12 of the keypress
 * bitmask carries C_HIGH; Board C's 12-entry diff map ignores it. */
#define NUM_SCAN_KEYS (NUM_PIANO_KEYS + 1)

/* MIDI note numbers for C4 through B4, plus C_HIGH (C5 = 72) */
static const uint8_t s_note_map[NUM_SCAN_KEYS] = {
    60, 61, 62, 63, 64, 65, 66, 67, 68, 69, 70, 71, 72
};

/* GPIO pins in order */
static const int s_key_pins[NUM_SCAN_KEYS] = {
    PIN_KEY_1,  PIN_KEY_2,  PIN_KEY_3,  PIN_KEY_4,  PIN_KEY_5,
    PIN_KEY_6,  PIN_KEY_7,  PIN_KEY_8,  PIN_KEY_9,  PIN_KEY_10,
    PIN_KEY_11, PIN_KEY_12, PIN_BTN_C_HIGH
};

static TaskHandle_t s_scan_task = NULL;
static piano_key_callback_t s_callback = NULL;
static void *s_cb_user_data = NULL;
static int s_previous_state[NUM_SCAN_KEYS];
static piano_bitmask_sender_t s_bitmask_sender = NULL;
/* Modes that play notes one at a time (Free Play, Looper, Sequencer,
 * Turntable) detach the bitmask sender, so Board C's key baseline goes stale
 * while they run. Re-attaching it would then make every currently-held key
 * look like a fresh press — the engine plays a note just because a mode was
 * switched. So the first frames after an attach are sent as "no keys down",
 * which resets Board C's baseline before real key data resumes. */
static int64_t s_sender_settle_until_us = 0;
#define SENDER_SETTLE_US 300000

/* 1 FreeRTOS tick at 100 Hz = 10 ms.
 * Sub‑tick delays (e.g. 5 ms) produce vTaskDelay(0) and never yield —
 * starving the IDLE task and triggering the task watchdog. */
#define SCAN_PERIOD_MS 10

static void scan_task(void *arg) {
    int current_state[NUM_SCAN_KEYS];

    for (;;) {
        for (int i = 0; i < NUM_SCAN_KEYS; i++) {
            current_state[i] = gpio_get_level(s_key_pins[i]);
        }

        /* Build bitmask of currently pressed keys (active low: 0 = pressed) */
        uint16_t mask = 0;
        for (int i = 0; i < NUM_SCAN_KEYS; i++) {
            if (current_state[i] == 0) {
                mask |= (1U << i);
            }
        }

        /* Fire‑and‑forget bitmask sender every scan cycle.
         * Board C diffs locally — sending unconditionally ensures
         * no rapid press/release edges are ever missed. */
        if (s_bitmask_sender != NULL) {
            s_bitmask_sender(esp_timer_get_time() < s_sender_settle_until_us
                                 ? 0 : mask);
        }

        for (int i = 0; i < NUM_SCAN_KEYS; i++) {
            if (current_state[i] != s_previous_state[i]) {
                s_previous_state[i] = current_state[i];

                if (s_callback != NULL) {
                    bool on = (current_state[i] == 0); /* active low */
                    s_callback(s_note_map[i], on ? 100 : 0, on,
                               s_cb_user_data);
                }
            }
        }

        vTaskDelay(pdMS_TO_TICKS(SCAN_PERIOD_MS));
    }
}

esp_err_t piano_keyboard_init(piano_key_callback_t callback,
                              void *user_data) {
    gpio_config_t cfg = {
        .pin_bit_mask = 0,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };

    for (int i = 0; i < NUM_SCAN_KEYS; i++) {
        cfg.pin_bit_mask |= (1ULL << s_key_pins[i]);
    }

    esp_err_t ret = gpio_config(&cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "gpio_config failed: %s", esp_err_to_name(ret));
        return ret;
    }

    s_callback = callback;
    s_cb_user_data = user_data;

    /* Initialise previous state */
    for (int i = 0; i < NUM_SCAN_KEYS; i++) {
        s_previous_state[i] = gpio_get_level(s_key_pins[i]);
    }

    BaseType_t task_ret = xTaskCreate(scan_task, "kb_scan", 4096, NULL, 3,
                                      &s_scan_task);
    if (task_ret != pdPASS) {
        ESP_LOGE(TAG, "Failed to create scan task");
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "Piano keyboard initialised (%d keys + C_HIGH)", NUM_PIANO_KEYS);
    return ESP_OK;
}

bool piano_keyboard_is_pressed(int index) {
    if (index < 0 || index >= NUM_PIANO_KEYS) return false;
    return (s_previous_state[index] == 0);
}

uint8_t piano_keyboard_note_for_index(int index) {
    if (index < 0 || index >= NUM_PIANO_KEYS) return 0;
    return s_note_map[index];
}

void piano_keyboard_set_bitmask_sender(piano_bitmask_sender_t sender)
{
    if (s_bitmask_sender == NULL && sender != NULL) {
        s_sender_settle_until_us = esp_timer_get_time() + SENDER_SETTLE_US;
    }
    s_bitmask_sender = sender;
}

esp_err_t piano_keyboard_deinit(void) {
    if (s_scan_task != NULL) {
        vTaskDelete(s_scan_task);
        s_scan_task = NULL;
    }
    s_callback = NULL;
    s_cb_user_data = NULL;
    return ESP_OK;
}