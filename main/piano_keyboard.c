/*
 * piano_keyboard.c — 13-key piano keyboard scanner
 * Multi-ESP32 Synthesizer - Board A
 *
 * Scans GPIO pins with debounce, detects press/release,
 * and calls registered callback with (note, velocity, on/off).
 */
#include "piano_keyboard.h"
#include "pin_config_a.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "driver/gpio.h"

static const char *TAG = "KB";

/* MIDI note numbers for C4 through B4 (12 keys) */
static const uint8_t s_note_map[NUM_PIANO_KEYS] = {
    60, 61, 62, 63, 64, 65, 66, 67, 68, 69, 70, 71
};

/* GPIO pins in order */
static const int s_key_pins[NUM_PIANO_KEYS] = {
    PIN_KEY_1,  PIN_KEY_2,  PIN_KEY_3,  PIN_KEY_4,  PIN_KEY_5,
    PIN_KEY_6,  PIN_KEY_7,  PIN_KEY_8,  PIN_KEY_9,  PIN_KEY_10,
    PIN_KEY_11, PIN_KEY_12
};

static TaskHandle_t s_scan_task = NULL;
static piano_key_callback_t s_callback = NULL;
static void *s_cb_user_data = NULL;
static uint32_t s_last_debounce_time[NUM_PIANO_KEYS];
static int s_previous_state[NUM_PIANO_KEYS];
static bool s_debouncing[NUM_PIANO_KEYS];      /* prevent timer reset */

#define DEBOUNCE_MS 20
#define SCAN_PERIOD_MS 10

static void scan_task(void *arg) {
    int current_state[NUM_PIANO_KEYS];
    uint32_t now;

    for (;;) {
        now = xTaskGetTickCount() * portTICK_PERIOD_MS;

        for (int i = 0; i < NUM_PIANO_KEYS; i++) {
            current_state[i] = gpio_get_level(s_key_pins[i]);
        }

        for (int i = 0; i < NUM_PIANO_KEYS; i++) {
            if (current_state[i] != s_previous_state[i]) {
                if (!s_debouncing[i]) {
                    /* First detection — start debounce timer */
                    s_last_debounce_time[i] = now;
                    s_debouncing[i] = true;
                }
            } else {
                /* Pin returned to settled state — cancel pending debounce */
                s_debouncing[i] = false;
            }

            if (s_debouncing[i] &&
                ((now - s_last_debounce_time[i]) >= DEBOUNCE_MS)) {
                /* Debounce settled — re‑read to confirm stability */
                int stable = gpio_get_level(s_key_pins[i]);
                if (stable == current_state[i]) {
                    s_previous_state[i] = stable;
                    s_debouncing[i] = false;

                    if (s_callback != NULL) {
                        bool on = (stable == 0); /* active low */
                        s_callback(s_note_map[i], on ? 100 : 0, on,
                                   s_cb_user_data);
                    }
                } else {
                    /* State changed during debounce window — restart */
                    s_last_debounce_time[i] = now;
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

    for (int i = 0; i < NUM_PIANO_KEYS; i++) {
        cfg.pin_bit_mask |= (1ULL << s_key_pins[i]);
    }

    esp_err_t ret = gpio_config(&cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "gpio_config failed: %s", esp_err_to_name(ret));
        return ret;
    }

    s_callback = callback;
    s_cb_user_data = user_data;

    /* Initialise debounce state */
    uint32_t now = xTaskGetTickCount() * portTICK_PERIOD_MS;
    for (int i = 0; i < NUM_PIANO_KEYS; i++) {
        s_previous_state[i] = gpio_get_level(s_key_pins[i]);
        s_last_debounce_time[i] = now;
    }

    BaseType_t task_ret = xTaskCreate(scan_task, "kb_scan", 4096, NULL, 3,
                                      &s_scan_task);
    if (task_ret != pdPASS) {
        ESP_LOGE(TAG, "Failed to create scan task");
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "Piano keyboard initialised (%d keys)", NUM_PIANO_KEYS);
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

esp_err_t piano_keyboard_deinit(void) {
    if (s_scan_task != NULL) {
        vTaskDelete(s_scan_task);
        s_scan_task = NULL;
    }
    s_callback = NULL;
    s_cb_user_data = NULL;
    return ESP_OK;
}