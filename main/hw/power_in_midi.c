/* power_in_midi.c — see power_in_midi.h. */
#include "hw/power_in_midi.h"

#include <stdatomic.h>
#include <stdio.h>

#include "class/midi/midi_device.h"
#include "comm/sound_comm.h"
#include "driver/usb_serial_jtag.h"
#include "device/usbd_pvt.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_attr.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/message_buffer.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "md7_protocol.h"
#include "md7_relay.h"
#include "modes/power_in_msg.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"

static const char *TAG = "POWER_IN_MIDI";

_Static_assert(POWER_IN_MSG_MAX == MD7_RELAY_MSG_MAX, "longest message");

#define AUTO_START_US   10000000   /* time to reach the console instead */

enum { ITF_AUDIO_CONTROL, ITF_MIDI_STREAMING, ITF_COUNT };
#define EP_OUT 0x01
#define EP_IN  0x81

static const tusb_desc_device_t s_device_desc = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = 0x303A,
    .idProduct = 0x4D42,          /* Board C is 0x4D37 */
    .bcdDevice = 0x0100,
    .iManufacturer = 1,
    .iProduct = 2,
    .iSerialNumber = 3,
    .bNumConfigurations = 1,
};

static const uint8_t s_config_desc[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_COUNT, 0,
                          TUD_CONFIG_DESC_LEN + TUD_MIDI_DESC_LEN, 0, 500),
    TUD_MIDI_DESCRIPTOR(ITF_AUDIO_CONTROL, 0, EP_OUT, EP_IN, 64),
};

static char s_serial[sizeof("MD7A-") + 12];
static const char *s_strings[] = {
    (const char[]){ 0x09, 0x04 },
    "MD-7",
    /* The editor takes a port for USB by the first part, Board C's name. */
    "MD-7 MIDI + HID (Power In)",
    s_serial,
};

/* ── Relay ─────────────────────────────────────────
 * One task does all the reading and writing of messages, so nothing lands
 * inside another message. TinyUSB's task and the UART receive task only copy
 * into its two buffers and wake it. Both buffers are in PSRAM. */
#define BUFFER_SIZE   4096       /* 90 ms of the UART, 7 of the longest messages */
#define TASK_STACK    4096
#define TASK_PRIO     3          /* below the pads' and discs' poll task */
#define USB_WAIT_MS   500        /* a computer that stops reading */

static EXT_RAM_BSS_ATTR uint8_t s_usb_store[BUFFER_SIZE + 1];
static EXT_RAM_BSS_ATTR uint8_t s_sound_store[BUFFER_SIZE + 1];
static StaticStreamBuffer_t s_usb_struct;
static StaticMessageBuffer_t s_sound_struct;
static StreamBufferHandle_t s_from_usb;
static MessageBufferHandle_t s_from_sound;
static TaskHandle_t s_task;
static atomic_bool s_usb_held;   /* bytes left in TinyUSB's FIFO */
/* Set and cleared under s_usb_lock, which the relay task holds for each
 * message: TinyUSB must not go while that task is inside it. */
static atomic_bool s_running;
static StaticSemaphore_t s_usb_lock_struct;
static SemaphoreHandle_t s_usb_lock;
/* The relay task's. */
static EXT_RAM_BSS_ATTR md7_relay_join_t s_join;
static EXT_RAM_BSS_ATTR power_in_parser_t s_parser;

/* Runs in TinyUSB's task only: reading its FIFO from another task lost
 * packets on Board C. What does not fit stays there, and the computer waits. */
static void take_from_usb(void *arg)
{
    (void)arg;
    uint8_t buf[64];
    while (tud_midi_available()) {
        if (xStreamBufferSpacesAvailable(s_from_usb) < sizeof(buf)) {
            atomic_store(&s_usb_held, true);
            break;
        }
        uint32_t n = tud_midi_stream_read(buf, sizeof(buf));
        if (n) xStreamBufferSend(s_from_usb, buf, n, 0);
    }
    if (s_task) xTaskNotifyGive(s_task);
}

void tud_midi_rx_cb(uint8_t itf)
{
    (void)itf;
    take_from_usb(NULL);
}

void power_in_midi_from_sound(const uint8_t *data, size_t len)
{
    if (!atomic_load(&s_running)) return;
    /* Full: that piece is lost, the join drops its message, and the editor
     * asks again. */
    xMessageBufferSend(s_from_sound, data, len, 0);
    xTaskNotifyGive(s_task);
}

static void to_usb(const uint8_t *msg, size_t len)
{
    TickType_t start = xTaskGetTickCount();
    size_t off = 0;
    while (tud_midi_mounted()) {
        off += tud_midi_stream_write(0, msg + off, (uint32_t)(len - off));
        if (off == len) return;
        if (xTaskGetTickCount() - start > pdMS_TO_TICKS(USB_WAIT_MS)) return;
        vTaskDelay(1);
    }
}

static void to_sound(const uint8_t *msg, size_t len)
{
    static uint8_t counter;
    static md7_relay_pace_t pace;
    uint8_t data[MD7_RELAY_DATA_MAX];
    size_t off = 0, n;
    while ((n = md7_relay_split(msg, len, &off, &counter, data)) > 0) {
        uint32_t us;
        while ((us = md7_relay_wait_us(&pace, esp_timer_get_time())) > 0) {
            vTaskDelay(pdMS_TO_TICKS((us + 999) / 1000));
        }
        sound_comm_send_fast(CMD_RELAY_TO_C, data, n);
        md7_relay_sent(&pace, esp_timer_get_time(), n);
    }
}

/* One step of the relay task: false when there was nothing to do. Board C's
 * side first: it cannot be made to wait, and the computer can. */
static bool relay_step(void)
{
    uint8_t buf[MD7_RELAY_DATA_MAX];
    size_t n = xMessageBufferReceive(s_from_sound, buf, sizeof(buf), 0);
    if (md7_relay_is_short(buf, n)) {
        to_usb(buf, n);
        return true;
    }
    if (n) {
        size_t len = md7_relay_join(&s_join, buf, n);
        if (len) to_usb(s_join.msg, len);
        return true;
    }
    n = xStreamBufferReceive(s_from_usb, buf, 64, 0);
    /* Also when empty: the flag may be set just after we emptied it. */
    if (atomic_load(&s_usb_held) &&
        xStreamBufferSpacesAvailable(s_from_usb) >= BUFFER_SIZE / 2) {
        atomic_store(&s_usb_held, false);
        usbd_defer_func(take_from_usb, NULL, false);
    }
    for (size_t i = 0; i < n; i++) {
        switch (power_in_feed(&s_parser, buf[i])) {
        case POWER_IN_INQUIRY:
            to_usb(POWER_IN_IDENTITY, sizeof(POWER_IN_IDENTITY));
            break;
        case POWER_IN_RELAY:
            to_sound(s_parser.buf, s_parser.len);
            break;
        case POWER_IN_SHORT:
            sound_comm_send_fast(CMD_RELAY_TO_C, s_parser.buf, s_parser.len);
            break;
        case POWER_IN_NONE:
            break;
        }
    }
    return n > 0;
}

static void relay_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        bool more = true;
        while (more) {
            xSemaphoreTake(s_usb_lock, portMAX_DELAY);
            more = atomic_load(&s_running) && relay_step();
            xSemaphoreGive(s_usb_lock);
        }
    }
}

static esp_err_t relay_start(void)
{
    if (s_task) {                          /* MIDI ran before: start clean */
        xStreamBufferReset(s_from_usb);
        xMessageBufferReset(s_from_sound);
        atomic_store(&s_usb_held, false);
        s_parser = (power_in_parser_t){ 0 };
        s_join = (md7_relay_join_t){ 0 };
        return ESP_OK;
    }
    s_usb_lock = xSemaphoreCreateMutexStatic(&s_usb_lock_struct);
    s_from_usb = xStreamBufferCreateStatic(BUFFER_SIZE, 1, s_usb_store, &s_usb_struct);
    s_from_sound = xMessageBufferCreateStatic(BUFFER_SIZE, s_sound_store,
                                              &s_sound_struct);
    if (!s_from_usb || !s_from_sound) return ESP_ERR_NO_MEM;
    /* Its stack is in PSRAM too: internal memory is short, and the task never
     * touches flash. */
    return xTaskCreateWithCaps(relay_task, "pi_relay", TASK_STACK, NULL,
                               TASK_PRIO, &s_task,
                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS
           ? ESP_OK : ESP_ERR_NO_MEM;
}

static void console_open(void)
{
    usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    if (usb_serial_jtag_driver_install(&cfg) == ESP_OK) {
        usb_serial_jtag_vfs_use_driver();
    }
}

bool power_in_midi_connected(void)
{
    return atomic_load(&s_running) && tud_midi_mounted();
}

static esp_err_t start(void)
{
    uint8_t mac[6] = { 0 };
    esp_efuse_mac_get_default(mac);
    snprintf(s_serial, sizeof(s_serial), "MD7A-%02X%02X%02X%02X%02X%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    esp_err_t err = relay_start();
    if (err != ESP_OK) return err;

    ESP_LOGW(TAG, "console closes now; open Settings > Firmware to get it back");
    usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(200));

    /* Takes the VFS write lock, so no task is still inside the driver when it
     * goes. Later log output finds no host on the console and is dropped. */
    usb_serial_jtag_vfs_use_nonblocking();
    usb_serial_jtag_driver_uninstall();

    tinyusb_config_t cfg = TINYUSB_DEFAULT_CONFIG();
    /* Not the default core 1: the screen draws there at a higher priority, and
     * a Drum Looper redraw held replies back for about 65 ms. */
    cfg.task.xCoreID = 0;
    cfg.descriptor.device = &s_device_desc;
    cfg.descriptor.string = s_strings;
    cfg.descriptor.string_count = sizeof(s_strings) / sizeof(s_strings[0]);
    cfg.descriptor.full_speed_config = s_config_desc;
    err = tinyusb_driver_install(&cfg);
    if (err != ESP_OK) {
        console_open();
        ESP_LOGE(TAG, "USB MIDI did not start: %s", esp_err_to_name(err));
        return err;
    }
    atomic_store(&s_running, true);
    xTaskNotifyGive(s_task);       /* for what came in before that */
    return ESP_OK;
}

static void stop(void)
{
    /* At most USB_WAIT_MS, when the computer has stopped reading. */
    xSemaphoreTake(s_usb_lock, portMAX_DELAY);
    atomic_store(&s_running, false);
    xSemaphoreGive(s_usb_lock);

    esp_err_t err = tinyusb_driver_uninstall();
    console_open();
    ESP_LOGW(TAG, "console is back: %s", esp_err_to_name(err));
}

static atomic_bool s_hold;
static atomic_bool s_asked;      /* start without waiting for a power-on */

void power_in_midi_hold(bool hold)
{
    atomic_store(&s_asked, !hold);
    atomic_store(&s_hold, hold);
}

bool power_in_midi_poll(bool console_used)
{
    static bool failed;          /* not again until asked */
    if (atomic_load(&s_running)) {
        if (atomic_load(&s_hold)) stop();
        return atomic_load(&s_running);
    }
    if (atomic_load(&s_hold)) return false;
    bool due = !failed && !console_used &&
               esp_reset_reason() == ESP_RST_POWERON &&
               esp_timer_get_time() >= AUTO_START_US;
    if (!atomic_exchange(&s_asked, false) && !due) return false;
    failed = start() != ESP_OK;
    return !failed;
}
