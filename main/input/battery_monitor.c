/*
 * battery_monitor.c — Battery voltage monitor via ADC
 * Multi-ESP32 Synthesizer - Board A
 *
 * Reads ADC1_CH3, converts to millivolts, computes percentage,
 * and calls a callback on change exceeding hysteresis.
 */
#include "input/battery_monitor.h"
#include "core/pin_config_a.h"
#include "esp_log.h"
#include "esp_adc/adc_oneshot.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "BAT";

static adc_oneshot_unit_handle_t s_adc_handle = NULL;
static TaskHandle_t s_monitor_task = NULL;
static battery_callback_t s_callback = NULL;
static void *s_cb_user_data = NULL;
static int s_last_reported_pct = -1;

#define HYSTERESIS_PCT 2
#define ADC_SAMPLES 2

static int read_battery_mv(void) {
    int raw_sum = 0;
    for (int i = 0; i < ADC_SAMPLES; i++) {
        int raw;
        esp_err_t ret = adc_oneshot_read(s_adc_handle, ADC_BAT_CHANNEL, &raw);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "ADC read failed: %s", esp_err_to_name(ret));
            return -1;
        }
        raw_sum += raw;
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    int raw_avg = raw_sum / ADC_SAMPLES;

    /* Linear approximation: 0-3100mV for 0-4095 at 12dB attenuation.
       ADC calibration is skipped because the curve-fitting scheme
       caused LoadProhibited crashes on this ESP32-S3 module. */
    int voltage_mv = (raw_avg * 3100) / 4095;

    /* Voltage divider: R1=3.3k (to B+), R2=1k (to GND) → 1/(1+3.3) = 1/4.3 */
    voltage_mv = voltage_mv * 43 / 10;

    return voltage_mv;
}

static int voltage_to_percent(int mv) {
    if (mv >= BAT_FULL_MV) return 100;
    if (mv <= BAT_EMPTY_MV) return 0;
    return (mv - BAT_EMPTY_MV) * 100 / (BAT_FULL_MV - BAT_EMPTY_MV);
}

static void monitor_task(void *arg) {
    for (;;) {
        int mv = read_battery_mv();
        if (mv > 0) {
            int pct = voltage_to_percent(mv);
            /* Always update the display for realtime feedback */
            if (s_callback != NULL) {
                s_callback(mv, pct, s_cb_user_data);
            }
            /* Only log when the percentage changes significantly */
            if (abs(pct - s_last_reported_pct) >= HYSTERESIS_PCT) {
                s_last_reported_pct = pct;
                ESP_LOGI(TAG, "Battery: %dmV (%d%%)", mv, pct);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(BAT_UPDATE_MS));
    }
}

esp_err_t battery_monitor_init(battery_callback_t callback, void *user_data) {
    /* ── ADC init ─────────────────────────────── */
    adc_oneshot_unit_init_cfg_t adc_cfg = {
        .unit_id = BAT_ADC_UNIT,
        .clk_src = ADC_DIGI_CLK_SRC_DEFAULT,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    esp_err_t ret = adc_oneshot_new_unit(&adc_cfg, &s_adc_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "adc_oneshot_new_unit failed: %s", esp_err_to_name(ret));
        return ret;
    }

    adc_oneshot_chan_cfg_t chan_cfg = {
        .atten = BAT_ADC_ATTEN,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    ret = adc_oneshot_config_channel(s_adc_handle, ADC_BAT_CHANNEL, &chan_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "adc_oneshot_config_channel failed: %s",
                 esp_err_to_name(ret));
        return ret;
    }

    /* ── Monitor task ──────────────────────────── */
    s_callback = callback;
    s_cb_user_data = user_data;

    BaseType_t task_ret = xTaskCreate(monitor_task, "bat_mon", 6144, NULL, 2,
                                      &s_monitor_task);
    if (task_ret != pdPASS) {
        ESP_LOGE(TAG, "Failed to create monitor task");
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "Battery monitor initialised");
    return ESP_OK;
}

esp_err_t battery_monitor_deinit(void) {
    if (s_monitor_task != NULL) {
        vTaskDelete(s_monitor_task);
        s_monitor_task = NULL;
    }
    if (s_adc_handle != NULL) {
        adc_oneshot_del_unit(s_adc_handle);
        s_adc_handle = NULL;
    }
    s_callback = NULL;
    return ESP_OK;
}
