/*
 * led_strip.c — WS2812 LED strip driver
 * Extracted from synthesizer_app.c
 */
#include "hw/board_led.h"
#include "core/pin_config_a.h"
#include "state/synth_state.h"
#include "modes/mode_drum_looper.h"
#include "modes/mode_sequencer.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "led_strip.h"
#include "led_strip_spi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "rom/ets_sys.h"
#include <math.h>

static const char *TAG = "LED_STRIP";

/* ── Hardware handle ────────────────────────────── */
static led_strip_handle_t s_led_strip = NULL;
static SemaphoreHandle_t   s_led_mutex = NULL;
static uint8_t             s_brightness = 80;
static bool                s_boot_done  = false;

/* ── Extern app state (owned by synthesizer_app.c) ─ */
extern int8_t        s_key_octave[NUM_KEYS];
extern synth_state_t s_synth_state;

/* These are static in synthesizer_app.c — we use raw ints here to
 * avoid pulling in synthesizer_app.h.  Casts to enum are in the app. */
extern int  s_current_mode;       /* synth_mode_t: 0=FreePlay … 5=Settings */
extern int  s_settings_cursor;
extern bool s_calibration_active;
extern uint8_t s_setting_brightness;
extern bool s_btn_fn_pressed;
extern bool s_btn_c_high_pressed;
extern int8_t s_btn_c_high_octave;

/* ── Local helpers ──────────────────────────────── */

static void octave_to_rgb(int8_t octave, uint8_t *r, uint8_t *g, uint8_t *b)
{
    static const struct { uint8_t r, g, b; } oct_colors[] = {
        { 100,   0, 100 },   /* -2: purple       */
        {   0,  30, 180 },   /* -1: deep blue     */
        { 120, 120, 120 },   /*  0: white        */
        { 180, 180,   0 },   /* +1: yellow       */
        { 200,  60,   0 },   /* +2: orange       */
        { 200,   0,   0 },   /* +3: red          */
    };
    int idx = octave + 2;
    if (idx < 0) idx = 0;
    if (idx > 5) idx = 5;
    *r = oct_colors[idx].r;
    *g = oct_colors[idx].g;
    *b = oct_colors[idx].b;
}

/* Physical LED index for each piano key */
static const int s_key_led_index[NUM_KEYS] = {
    13, 0, 12, 1, 11, 10, 2, 9, 3, 8, 4, 7,
};
#define LED_BTN_FN       5
#define LED_BTN_C_HIGH   6

/* First of the 4 extra LEDs appended to the strip (physical 14-17) */
#define LED_EXTRA_FIRST  14

/* Last colours handed to the strip through led_set_scaled() — see
 * board_led_debug_dump() below. */
static uint8_t s_dbg_px[LED_STRIP_NUM_LEDS][3];

/* Factory test pattern (Settings → Diagnostics), −1 = inactive. */
static int16_t s_test_pattern = -1;

/* MIDI / USB Out page: light the control keys only (WS2812 guideline). */
static bool s_midi_hint = false;

void led_midi_hint(bool on)
{
    s_midi_hint = on;
}

static inline void led_set_scaled(uint8_t idx, uint8_t r, uint8_t g, uint8_t b) {
    led_strip_set_pixel(s_led_strip, idx,
        (uint8_t)((uint16_t)r * s_brightness / 100),
        (uint8_t)((uint16_t)g * s_brightness / 100),
        (uint8_t)((uint16_t)b * s_brightness / 100));
    if (idx < LED_STRIP_NUM_LEDS) {
        s_dbg_px[idx][0] = (uint8_t)((uint16_t)r * s_brightness / 100);
        s_dbg_px[idx][1] = (uint8_t)((uint16_t)g * s_brightness / 100);
        s_dbg_px[idx][2] = (uint8_t)((uint16_t)b * s_brightness / 100);
    }
}

/* Last colours handed to the strip through led_set_scaled().  The WS2812s are
 * write-only, so the console needs this copy to verify a pattern on the bench.
 * Branches that write pixels directly are not tracked here. */
void board_led_debug_dump(void)
{
    for (int i = 0; i < LED_STRIP_NUM_LEDS; i++)
        ESP_LOGI(TAG, "LED %2d = %3u,%3u,%3u", i,
                 (unsigned)s_dbg_px[i][0], (unsigned)s_dbg_px[i][1],
                 (unsigned)s_dbg_px[i][2]);
}

/* TEMP (2026-09-16): the four new extra LEDs are held white so their
 * wiring / colour order can be verified on hardware.  Remove this and
 * give them their real function when defined. */
static void led_set_extras_white(void) {
    for (int i = LED_EXTRA_FIRST; i < LED_STRIP_NUM_LEDS; i++)
        led_set_scaled(i, 255, 255, 255);
}

/* ── Public API ─────────────────────────────────── */

void led_strip_init(void)
{
    led_strip_config_t strip_config = {
        .strip_gpio_num = PIN_LED_STRIP,
        .max_leds = LED_STRIP_NUM_LEDS,
        .led_pixel_format = LED_PIXEL_FORMAT_GRB,
        .led_model = LED_MODEL_WS2812,
        .flags.invert_out = false,
    };
    led_strip_spi_config_t spi_config = {
        .clk_src = SPI_CLK_SRC_DEFAULT,
        .spi_bus = SPI3_HOST,
        .flags.with_dma = true,
    };
    ESP_ERROR_CHECK(
        led_strip_new_spi_device(&strip_config, &spi_config, &s_led_strip));

    s_led_mutex = xSemaphoreCreateMutex();

    for (int i = 0; i < LED_STRIP_NUM_LEDS; i++) {
        led_strip_set_pixel(s_led_strip, i, 0, 0, 0);
    }
    led_strip_refresh(s_led_strip);
    ets_delay_us(300);

    ESP_LOGI(TAG, "WS2812 LED strip: %d LEDs (GPIO %d)",
             LED_STRIP_NUM_LEDS, PIN_LED_STRIP);
}

void led_strip_set_brightness(uint8_t pct) { s_brightness = pct; }
uint8_t led_strip_get_brightness(void)      { return s_brightness; }
void led_strip_set_boot_done(void)           { s_boot_done = true; }

void led_strip_all_off(void)
{
    if (s_led_strip == NULL) return;
    if (s_led_mutex && xSemaphoreTake(s_led_mutex, pdMS_TO_TICKS(10)) != pdTRUE) return;
    for (int i = 0; i < LED_STRIP_NUM_LEDS; i++)
        led_strip_set_pixel(s_led_strip, i, 0, 0, 0);
    led_strip_refresh(s_led_strip);
    ets_delay_us(300);
    if (s_led_mutex) xSemaphoreGive(s_led_mutex);
}

/* ── Factory test patterns (mutex held by caller) ── */
static void led_test_render_locked(void)
{
    switch (s_test_pattern) {
    case LED_TEST_RED:
    case LED_TEST_GREEN:
    case LED_TEST_BLUE:
    case LED_TEST_WHITE: {
        uint8_t r = (s_test_pattern == LED_TEST_RED ||
                     s_test_pattern == LED_TEST_WHITE) ? 255 : 0;
        uint8_t g = (s_test_pattern == LED_TEST_GREEN ||
                     s_test_pattern == LED_TEST_WHITE) ? 255 : 0;
        uint8_t b = (s_test_pattern == LED_TEST_BLUE ||
                     s_test_pattern == LED_TEST_WHITE) ? 255 : 0;
        for (int i = 0; i < LED_STRIP_NUM_LEDS; i++)
            led_strip_set_pixel(s_led_strip, i, r, g, b);
        break;
    }
    case LED_TEST_CHASE: {
        uint8_t pos = (uint8_t)((esp_timer_get_time() / 150000) %
                                LED_STRIP_NUM_LEDS);
        for (int i = 0; i < LED_STRIP_NUM_LEDS; i++)
            led_strip_set_pixel(s_led_strip, i, 0, 0, 0);
        led_strip_set_pixel(s_led_strip, pos, 255, 255, 255);
        break;
    }
    case LED_TEST_OFF:
    default:
        for (int i = 0; i < LED_STRIP_NUM_LEDS; i++)
            led_strip_set_pixel(s_led_strip, i, 0, 0, 0);
        break;
    }
    led_strip_refresh(s_led_strip);
    ets_delay_us(300);
}

void led_strip_test_pattern(uint8_t pattern)
{
    if (pattern >= LED_TEST_PATTERN_COUNT) return;
    s_test_pattern = (int16_t)pattern;
    led_refresh();
}

void led_strip_test_pattern_off(void)
{
    s_test_pattern = -1;
}

void led_refresh(void)
{
    if (s_led_strip == NULL) return;

    /* A factory test pattern owns the strip until switched off. */
    if (s_test_pattern >= 0) {
        if (s_led_mutex && xSemaphoreTake(s_led_mutex, pdMS_TO_TICKS(10)) != pdTRUE) return;
        led_test_render_locked();
        if (s_led_mutex) xSemaphoreGive(s_led_mutex);
        return;
    }

    /* MIDI / USB Out: the page is driven by four keys, so light just those.
     * Blue = row -/+, teal = value -/+; everything else stays dark so the
     * guidance reads at a glance. */
    if (s_midi_hint) {
        if (s_led_mutex && xSemaphoreTake(s_led_mutex, pdMS_TO_TICKS(10)) != pdTRUE) return;
        for (int i = 0; i < LED_STRIP_NUM_LEDS; i++)
            led_set_scaled((uint8_t)i, 0, 0, 0);
        led_set_scaled((uint8_t)s_key_led_index[0], 0,  95, 210);  /* C  row -   */
        led_set_scaled((uint8_t)s_key_led_index[1], 0,  95, 210);  /* C# row +   */
        led_set_scaled((uint8_t)s_key_led_index[2], 0, 190, 160);  /* D  value - */
        led_set_scaled((uint8_t)s_key_led_index[3], 0, 190, 160);  /* D# value + */
        led_strip_refresh(s_led_strip);
        ets_delay_us(300);
        if (s_led_mutex) xSemaphoreGive(s_led_mutex);
        return;
    }

    if (!s_boot_done) {
        if (s_led_mutex && xSemaphoreTake(s_led_mutex, pdMS_TO_TICKS(10)) != pdTRUE) return;
        for (int i = 0; i < LED_STRIP_NUM_LEDS; i++)
            led_strip_set_pixel(s_led_strip, i, 0, 0, 0);
        led_strip_refresh(s_led_strip);
        ets_delay_us(300);
        if (s_led_mutex) xSemaphoreGive(s_led_mutex);
        return;
    }

    /* Settings mode: special LED states */
    if (s_current_mode == 5 /* SYNTH_MODE_SETTINGS */) {
        if (s_led_mutex && xSemaphoreTake(s_led_mutex, pdMS_TO_TICKS(10)) != pdTRUE) return;
        if (s_settings_cursor == 1 && !s_calibration_active) {
            for (int i = 0; i < LED_STRIP_NUM_LEDS; i++)
                led_strip_set_pixel(s_led_strip, i, 0, 0, 0);
            led_strip_set_pixel(s_led_strip, s_key_led_index[1], 0, 255, 204);
        } else if (s_settings_cursor == 2 && !s_calibration_active) {
            uint8_t b = s_setting_brightness * 255 / 100;
            for (int i = 0; i < LED_STRIP_NUM_LEDS; i++)
                led_strip_set_pixel(s_led_strip, i, b, b, b);
        } else if (s_settings_cursor == 3 && !s_calibration_active) {
            for (int i = 0; i < LED_STRIP_NUM_LEDS; i++)
                led_strip_set_pixel(s_led_strip, i, 0, 0, 0);
            led_strip_set_pixel(s_led_strip, LED_BTN_C_HIGH, 255, 255, 0);
        } else {
            for (int i = 0; i < LED_STRIP_NUM_LEDS; i++)
                led_strip_set_pixel(s_led_strip, i, 0, 0, 0);
        }
        led_set_extras_white();   /* TEMP test */
        led_strip_refresh(s_led_strip);
        ets_delay_us(300);
        if (s_led_mutex) xSemaphoreGive(s_led_mutex);
        return;
    }

    /* Normal mode: per-key colours */
    if (s_led_mutex && xSemaphoreTake(s_led_mutex, pdMS_TO_TICKS(10)) != pdTRUE) return;

    /* ── Looper mode: white keys light up only when voice is active ── */
    if (s_current_mode == 2) {  /* SYNTH_MODE_LOOPER */
        uint8_t cur_step = looper_get_cur_step();
        uint8_t pattern  = looper_get_step(cur_step);
        /* White key LED indices: voice 0→13, 1→12, 2→11, 3→10, 4→9, 5→8, 6→7 */
        static const uint8_t s_voice_led[LOOPER_VOICES] = {13, 12, 11, 10, 9, 8, 7};
        for (int v = 0; v < LOOPER_VOICES; v++) {
            bool on = (pattern & (1U << v)) != 0;
            if (on) {
                uint32_t hex = looper_get_drum_color((uint8_t)v);
                uint8_t r = (uint8_t)((hex >> 16) & 0xFF);
                uint8_t g = (uint8_t)((hex >> 8) & 0xFF);
                uint8_t b = (uint8_t)(hex & 0xFF);
                led_set_scaled(s_voice_led[v], r, g, b);
            } else {
                led_set_scaled(s_voice_led[v], 0, 0, 0);
            }
        }
        /* FN button LED */
        led_set_scaled(LED_BTN_FN,
            s_btn_fn_pressed ? 200 : 30,
            s_btn_fn_pressed ? 200 : 5,
            0);
        /* C_HIGH button LED */
        if (s_btn_c_high_pressed) {
            uint8_t lr, lg, lb;
            octave_to_rgb(s_btn_c_high_octave, &lr, &lg, &lb);
            led_set_scaled(LED_BTN_C_HIGH, lr, lg, lb);
        } else {
            led_set_scaled(LED_BTN_C_HIGH, 30, 5, 0);
        }
        /* Sound menu open: C# / D# are the selected voice's volume keys, so
         * light them (C# down, D# up) while the bar shows VOL. */
        bool menu = looper_assign_is_open();
        if (menu) {
            led_set_scaled(0, 150, 90, 0);    /* C#  = volume − */
            led_set_scaled(1, 150, 90, 0);    /* D#  = volume + */
        }
        /* Other LEDs off */
        for (int i = 0; i < LED_STRIP_NUM_LEDS; i++) {
            if (i == 13 || i == 12 || i == 11 || i == 10 ||
                i == 9  || i == 8  || i == 7  ||
                (menu && (i == 0 || i == 1)) ||
                i == LED_BTN_FN || i == LED_BTN_C_HIGH) continue;
            /* led_set_scaled keeps the debug dump honest (lx) */
            led_set_scaled((uint8_t)i, 0, 0, 0);
        }
        led_set_extras_white();   /* TEMP test */
        led_strip_refresh(s_led_strip);
        ets_delay_us(300);
        if (s_led_mutex) xSemaphoreGive(s_led_mutex);
        return;
    }

    /* ── Sequencer: key LEDs follow the step under the head.  PLAY shows what
     *    all four tracks are sounding; STOP and REC show only the selected
     *    track, so a red key is always one the edit/erase gesture can reach
     *    (a key lit for another track's note would just be re-recorded).
     *    A muted track's keys are greyed: the note is there, the track is
     *    silent, and red would claim otherwise. ── */
    if (s_current_mode == 4 /* SYNTH_MODE_SEQUENCER */) {
        uint16_t lit = 0, grey = 0;
        seq_head_key_masks(seq_get_transport() == SEQ_TRANSPORT_PLAY,
                           &lit, &grey);
        for (int k = 0; k < NUM_KEYS; k++) {
            uint8_t led = (uint8_t)s_key_led_index[k];
            uint16_t bit = (uint16_t)(1u << k);
            if (lit & bit)        led_set_scaled(led, 255, 40, 70);
            else if (grey & bit)  led_set_scaled(led, 72, 78, 92);
            else                  led_set_scaled(led, 0, 0, 0);
        }
        /* C_HIGH is the sequencer's 13th key (C5), not an octave button */
        uint16_t cbit = (uint16_t)(1u << NUM_KEYS);
        if (lit & cbit)       led_set_scaled(LED_BTN_C_HIGH, 255, 40, 70);
        else if (grey & cbit) led_set_scaled(LED_BTN_C_HIGH, 72, 78, 92);
        else                  led_set_scaled(LED_BTN_C_HIGH, 0, 0, 0);
        led_set_scaled(LED_BTN_FN, 30, 5, 0);
        led_set_extras_white();   /* TEMP test */
        led_strip_refresh(s_led_strip);
        ets_delay_us(300);
        if (s_led_mutex) xSemaphoreGive(s_led_mutex);
        return;
    }

    uint8_t cur_r, cur_g, cur_b;
    octave_to_rgb(s_synth_state.current_octave, &cur_r, &cur_g, &cur_b);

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

    led_set_scaled(LED_BTN_FN,
        s_btn_fn_pressed ? 200 : cur_r,
        s_btn_fn_pressed ? 200 : cur_g,
        s_btn_fn_pressed ? 200 : cur_b);

    if (s_btn_c_high_pressed) {
        uint8_t lr, lg, lb;
        octave_to_rgb(s_btn_c_high_octave, &lr, &lg, &lb);
        led_set_scaled(LED_BTN_C_HIGH, lr, lg, lb);
    } else {
        led_set_scaled(LED_BTN_C_HIGH, cur_r, cur_g, cur_b);
    }

    led_set_extras_white();   /* TEMP test */
    led_strip_refresh(s_led_strip);
    ets_delay_us(300);
    if (s_led_mutex) xSemaphoreGive(s_led_mutex);
}
