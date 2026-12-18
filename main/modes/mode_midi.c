/*
 * mode_midi.c — MIDI / USB Out mode (Board A)
 *
 * The knobs are NOT this page's controls: M0/M1 are what the page configures,
 * so using them to edit would fight the settings being edited (and would hide
 * the mapping you are looking at).  Everything is driven from the keyboard and
 * the three AUX buttons instead:
 *
 *   AUX1 / AUX2        move the selection down / up the row list
 *   AUX3               cycle the highlighted value forward
 *   C / C#             selection forward / back (same as AUX1 / AUX2)
 *   D / D#             cycle the highlighted value back / forward
 *
 * The knobs keep doing whatever this page configured for them, including while
 * the page is open, so a mapping can be tried without leaving it.
 */
#include "mode_midi.h"
#include "ui/ui_midi_page.h"

#include "comm/motor_comm.h"
#include "hw/board_led.h"
#include "comm/sound_comm.h"
#include "md7_protocol.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static const char *TAG = "MIDI_MODE";

#define NVS_NS          "md7midi"
#define KEY_BLE         "ble"
#define KEY_USB         "usb"
#define KEY_CH          "ch"
#define KEY_M0_MOTOR    "m0m"
#define KEY_M0_PC       "m0p"
#define KEY_M1_MOTOR    "m1m"
#define KEY_M1_PC       "m1p"

#define STATUS_INTERVAL_US  250000
/* No status frame for this long means Board C is rebooting or unreachable, so
 * whatever the page last saw is stale: the transport rows go grey and read
 * "--" instead of showing a state that may no longer be true.  Board C answers
 * every 250 ms when alive and reboots in ~2 s, so three missed frames is
 * unambiguous — and long enough that ordinary jitter cannot trip it. */
#define STATUS_STALE_US     800000
/* Switching the USB role cannot be done live — Board C has to restart into the
 * new OTG role — so the row reads "Loading" until C reports the state we asked
 * for.  The wait is capped so a Board C that never comes back cannot leave the
 * page claiming to be busy forever. */
#define TRANSPORT_PENDING_US 15000000
#define CC_VOL_INTERVAL_US  100000

/* Degrees of knob rotation per HID unit. A wheel notch feels right at ~6 deg
 * of a 101-detent knob; pointer motion is finer. */
#define WHEEL_DEG_PER_STEP  6.0f
#define POINTER_DEG_PER_PX  1.5f

static bool s_active;
static uint8_t s_ble_on;
static uint8_t s_usb_on;
static uint8_t s_channel = 1;
static uint8_t s_m0_motor = MIDI_MOTOR_FREE;
static uint8_t s_m0_pc = MIDI_PC_OFF;
static uint8_t s_m1_motor = MIDI_MOTOR_FREE;
static uint8_t s_m1_pc = MIDI_PC_OFF;

static int s_cursor;

static int64_t s_last_status_us;
static int64_t s_last_cc_us;
static uint32_t s_status_gen;
static int64_t  s_last_status_rx_us;   /* when a status frame last arrived */
/* When the last CMD_MIDI_CFG went out.  A status frame produced before Board C
 * applied it can still be in flight, so reconciliation waits for this to age. */
static int64_t  s_cfg_sent_us;
/* A USB toggle restarts Board C, so the row shows "Loading" from the moment the
 * switch is thrown until C reports the new state. */
static bool     s_usb_pending;
static int64_t  s_usb_pending_us;
/* Set once the status link has gone quiet while a switch was in flight: proof
 * that Board C really restarted, as opposed to a frame that was already on the
 * wire when the switch was thrown. */
static bool     s_saw_stale;
static sound_comm_midi_status_t s_status;

/* Knob → PC accumulators (degrees carried between reports). */
static float s_angle_last[2];
/* Live shaft angles for the page's two dials. */
static float s_m0_deg;
static float s_m1_deg;
static float s_accum[2];
static bool  s_angle_valid[2];

/* ── Persistence ───────────────────────────────── */
static uint8_t load_u8(const char *key, uint8_t fallback)
{
    nvs_handle_t h;
    uint8_t v = fallback;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, key, &v) != ESP_OK) v = fallback;
        nvs_close(h);
    }
    return v;
}

static void save_config(void);

/* Nothing may be written back before the stored settings have been read:
 * save_config() writes every key, so a change made against the static
 * initialisers would overwrite the user's knob roles with defaults. */
static bool s_loaded;

static void load_config(void)
{
    s_loaded   = true;
    s_ble_on   = load_u8(KEY_BLE, 0);
    s_usb_on   = load_u8(KEY_USB, 0);
    s_channel  = load_u8(KEY_CH, 1);
    s_m0_motor = load_u8(KEY_M0_MOTOR, MIDI_MOTOR_DETENT_101);
    s_m0_pc    = load_u8(KEY_M0_PC, MIDI_PC_OFF);
    s_m1_motor = load_u8(KEY_M1_MOTOR, MIDI_MOTOR_DETENT_101);
    s_m1_pc    = load_u8(KEY_M1_PC, MIDI_PC_OFF);
    if (s_channel < 1 || s_channel > 16) s_channel = 1;
    if (s_m0_motor >= MIDI_MOTOR_COUNT) s_m0_motor = MIDI_MOTOR_DETENT_101;
    if (s_m1_motor >= MIDI_MOTOR_COUNT) s_m1_motor = MIDI_MOTOR_DETENT_101;
    if (s_m0_pc >= MIDI_PC_COUNT) s_m0_pc = MIDI_PC_OFF;
    if (s_m1_pc >= MIDI_PC_COUNT) s_m1_pc = MIDI_PC_OFF;
    /* Older builds allowed both transports at once; USB owns the OTG, so keep
     * it and drop Bluetooth.  Keep Board C's view identical (it resolves the
     * same way). */
    if (s_ble_on && s_usb_on) {
        s_ble_on = 0;
        save_config();
    }
}

static void save_config(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, KEY_BLE, s_ble_on);
    nvs_set_u8(h, KEY_USB, s_usb_on);
    nvs_set_u8(h, KEY_CH, s_channel);
    nvs_set_u8(h, KEY_M0_MOTOR, s_m0_motor);
    nvs_set_u8(h, KEY_M0_PC, s_m0_pc);
    nvs_set_u8(h, KEY_M1_MOTOR, s_m1_motor);
    nvs_set_u8(h, KEY_M1_PC, s_m1_pc);
    nvs_commit(h);
    nvs_close(h);
}

/* ── Motor laws ────────────────────────────────── */
/* At most one transport runs at a time.  A row is "locked" when turning it on
 * would leave both enabled, i.e. when the other one is already on; it can
 * always be switched off.  Both-on can only come from an older build, which
 * load_config() resolves, and in that state neither row is locked so the user
 * can switch one off. */
static bool row_locked(int row)
{
    if (row == MIDI_ROW_BLE) return s_usb_on && !s_ble_on;
    if (row == MIDI_ROW_USB) return s_ble_on && !s_usb_on;
    return false;
}

static void apply_law(uint8_t motor, uint8_t law)
{
    switch (law) {
    case MIDI_MOTOR_DETENT_101:
        motor_comm_set_mode(motor, MOTOR_MODE_DETENT);
        motor_comm_set_detents(motor, 101);
        break;
    case MIDI_MOTOR_DETENT_9:
        motor_comm_set_mode(motor, MOTOR_MODE_DETENT);
        motor_comm_set_detents(motor, 9);
        break;
    case MIDI_MOTOR_FREE:
        motor_comm_set_mode(motor, MOTOR_MODE_FREE_SPIN);
        break;
    case MIDI_MOTOR_SPRING:
        motor_comm_set_mode(motor, MOTOR_MODE_SPRING_RETURN);
        break;
    case MIDI_MOTOR_CLICKS_24:
        motor_comm_set_mode(motor, MOTOR_MODE_HAPTIC_CLICKS);
        motor_comm_set_detents(motor, 24);
        break;
    default:
        break;
    }
}

void midi_mode_restore_motors(void)
{
    apply_law(0, s_m0_motor);
    apply_law(1, s_m1_motor);
}

/* ── Row option counts ─────────────────────────── */
static int row_options(int row)
{
    switch (row) {
    case MIDI_ROW_BLE:
    case MIDI_ROW_USB:      return 2;
    case MIDI_ROW_CHANNEL:  return 16;
    case MIDI_ROW_M0_MOTOR:
    case MIDI_ROW_M1_MOTOR: return MIDI_MOTOR_COUNT;
    case MIDI_ROW_M0_PC:
    case MIDI_ROW_M1_PC:    return MIDI_PC_COUNT;
    default:                return 1;
    }
}

static uint8_t row_value(int row)
{
    switch (row) {
    case MIDI_ROW_BLE:      return s_ble_on;
    case MIDI_ROW_USB:      return s_usb_on;
    case MIDI_ROW_CHANNEL:  return (uint8_t)(s_channel - 1);
    case MIDI_ROW_M0_MOTOR: return s_m0_motor;
    case MIDI_ROW_M0_PC:    return s_m0_pc;
    case MIDI_ROW_M1_MOTOR: return s_m1_motor;
    case MIDI_ROW_M1_PC:    return s_m1_pc;
    default:                return 0;
    }
}

static void push_cfg_to_c(void)
{
    s_cfg_sent_us = esp_timer_get_time();
    uint8_t flags = (uint8_t)((s_ble_on ? 0x01 : 0) | (s_usb_on ? 0x02 : 0));
    sound_comm_midi_cfg(flags, s_channel);
}

static void set_row_value(int row, uint8_t value)
{
    if (!s_loaded) load_config();
    if (value && ((row == MIDI_ROW_BLE && s_usb_on) ||
                  (row == MIDI_ROW_USB && s_ble_on))) {
        ESP_LOGW(TAG, "row %d locked: the other transport is on", row);
        return;
    }
    switch (row) {
    case MIDI_ROW_BLE:
        s_ble_on = value ? 1 : 0;
        break;
    case MIDI_ROW_USB:
        if (s_usb_on != (value ? 1 : 0)) {
            s_usb_pending = true;
            s_usb_pending_us = esp_timer_get_time();
            s_saw_stale = false;
        }
        s_usb_on = value ? 1 : 0;
        break;
    case MIDI_ROW_CHANNEL:
        s_channel = (uint8_t)(value + 1);
        break;
    case MIDI_ROW_M0_MOTOR:
        s_m0_motor = value;
        if (s_active) apply_law(0, s_m0_motor);
        break;
    case MIDI_ROW_M0_PC:
        s_m0_pc = value;
        break;
    case MIDI_ROW_M1_MOTOR:
        s_m1_motor = value;
        if (s_active) apply_law(1, s_m1_motor);
        break;
    case MIDI_ROW_M1_PC:
        s_m1_pc = value;
        break;
    default:
        return;
    }
    save_config();
    push_cfg_to_c();
    ESP_LOGI(TAG, "row %d -> %u", row, (unsigned)value);
}

/* ── UI ────────────────────────────────────────── */
static bool status_stale(void)
{
    return (esp_timer_get_time() - s_last_status_rx_us) > STATUS_STALE_US;
}

/* A transport row is greyed while the other transport owns the radio, or while
 * Board C is silent so neither state can be trusted.  Greyed rows are also
 * skipped by the cursor, so C / C# never land on one. */
static bool row_greyed(int row)
{
    if (row != MIDI_ROW_BLE && row != MIDI_ROW_USB) return false;
    return row_locked(row) || status_stale();
}

/* True while Board C is restarting into a new USB role.  Expires on its own so
 * a Board C that never comes back cannot pin the page on "Loading". */
static bool usb_pending(void)
{
    if (!s_usb_pending) return false;
    if (esp_timer_get_time() - s_usb_pending_us > TRANSPORT_PENDING_US) {
        s_usb_pending = false;
        return false;
    }
    return true;
}

static void refresh_ui(void)
{
    midi_page_view_t v = {
        .ble_enabled = s_status.ble_enabled,
        .usb_enabled = s_status.usb_enabled,
        .ble_advertising = s_status.ble_advertising,
        .ble_connected = s_status.ble_connected,
        .usb_mounted = s_status.usb_mounted,
        .channel = s_channel,
        .notes_sent = s_status.notes_sent,
        .m0_motor = s_m0_motor,
        .m1_motor = s_m1_motor,
        .m0_pc = s_m0_pc,
        .m1_pc = s_m1_pc,
        .cursor = s_cursor,
        .status_unknown = status_stale(),
        .busy_mask = (uint8_t)(usb_pending() ? 0x02 : 0),
        .locked_mask = (uint8_t)((row_greyed(MIDI_ROW_BLE) ? 0x01 : 0) |
                                 (row_greyed(MIDI_ROW_USB) ? 0x02 : 0)),
        .m0_deg = s_m0_deg,
        .m1_deg = s_m1_deg,
        /* Highlight the dial that the highlighted row configures, and inside
         * it only the caption that row edits: the "Control" row accents the
         * knob-feel line, the "Feature" row accents the PC line. */
        .active_knob = (s_cursor == MIDI_ROW_M0_MOTOR ||
                        s_cursor == MIDI_ROW_M0_PC) ? 0
                     : (s_cursor == MIDI_ROW_M1_MOTOR ||
                        s_cursor == MIDI_ROW_M1_PC) ? 1 : -1,
        .active_line = (s_cursor == MIDI_ROW_M0_MOTOR ||
                        s_cursor == MIDI_ROW_M1_MOTOR) ? 0
                     : (s_cursor == MIDI_ROW_M0_PC ||
                        s_cursor == MIDI_ROW_M1_PC) ? 1 : -1,
    };
    midi_page_update(&v);
}

/* ── Lifecycle ─────────────────────────────────── */
void midi_mode_enter(void)
{
    load_config();
    s_active = true;
    /* Open on a row that can actually be used: a transport held by the other
     * one is greyed and would be a dead highlight. */
    s_cursor = 0;
    while (row_locked(s_cursor) && s_cursor < MIDI_ROW_COUNT - 1) s_cursor++;
    s_status_gen = 0;
    s_last_status_us = 0;
    s_last_status_rx_us = 0;
    memset(&s_status, 0, sizeof(s_status));

    /* Give the knobs the behaviour configured here (not a page-local one). */
    midi_mode_restore_motors();

    push_cfg_to_c();
    led_midi_hint(true);    /* WS2812 guidance for this page's keys */
    refresh_ui();
    ESP_LOGI(TAG, "enter: ble=%u usb=%u ch=%u", s_ble_on, s_usb_on, s_channel);
}

void midi_mode_exit(void)
{
    if (!s_active) return;
    s_active = false;
    led_midi_hint(false);
    s_angle_valid[0] = s_angle_valid[1] = false;
}

void midi_mode_poll(void)
{
    if (!s_active) return;
    int64_t now = esp_timer_get_time();

    if (now - s_last_status_us >= STATUS_INTERVAL_US) {
        s_last_status_us = now;
        sound_comm_midi_request_status();
    }

    sound_comm_midi_status_t st;
    uint32_t gen = 0;
    sound_comm_get_midi_status(&st, &gen);
    if (s_usb_pending && status_stale()) s_saw_stale = true;
    if (gen != s_status_gen) {
        s_status_gen = gen;
        s_last_status_rx_us = now;
        bool changed = st.ble_enabled != s_status.ble_enabled ||
                       st.usb_enabled != s_status.usb_enabled ||
                       st.ble_advertising != s_status.ble_advertising ||
                       st.ble_connected != s_status.ble_connected ||
                       st.usb_mounted != s_status.usb_mounted ||
                       st.notes_sent != s_status.notes_sent;
        /* A USB switch makes Board C restart, so its reports are meaningless
         * until C answers with the state we asked for or the link has plainly
         * gone quiet and come back.  Clearing this first lets the frame that
         * proves the restart reconcile in the same pass. */
        if (s_usb_pending &&
            ((st.usb_enabled ? 1 : 0) == s_usb_on || s_saw_stale)) {
            s_usb_pending = false;
            s_saw_stale = false;
            changed = true;
        }
        /* Reconcile: Board C owns the real state (it survives a reboot from
         * its own NVS), so adopt what it reports instead of letting A's copy
         * drift — this is what makes the page agree with the hardware after a
         * Board C reset or a lost command.  Never while a switch is in flight:
         * a frame already on the wire when it was thrown still describes the
         * old role, and adopting it would undo the user's choice. */
        if (now - s_cfg_sent_us > 1000000 && !s_usb_pending) {
            uint8_t c_ble = st.ble_enabled ? 1 : 0;
            uint8_t c_usb = st.usb_enabled ? 1 : 0;
            if (c_ble != s_ble_on || c_usb != s_usb_on) {
                ESP_LOGW(TAG, "sync from Board C: ble %u→%u usb %u→%u",
                         s_ble_on, c_ble, s_usb_on, c_usb);
                s_ble_on = c_ble;
                s_usb_on = c_usb;
                save_config();
                changed = true;
            }
        }
        s_status = st;
        if (changed) refresh_ui();
    }
    /* Needles follow the knobs continuously; midi_page_update() drops the
     * frame itself unless the values or the angles actually moved. */
    refresh_ui();
}

/* ── Inputs ────────────────────────────────────── */
static void move_cursor(int delta)
{
    int row = s_cursor;
    for (int i = 0; i < MIDI_ROW_COUNT - 1; i++) {
        row += delta;
        if (row < 0) row = MIDI_ROW_COUNT - 1;
        if (row >= MIDI_ROW_COUNT) row = 0;
        if (!row_greyed(row)) break;
    }
    if (row == s_cursor) return;   /* nothing left to move to */
    s_cursor = row;
    refresh_ui();
}

static void cycle_value(int delta)
{
    int n = row_options(s_cursor);
    if (n < 2) return;
    int v = row_value(s_cursor) + delta;
    if (v < 0) v = n - 1;
    if (v >= n) v = 0;
    set_row_value(s_cursor, (uint8_t)v);
    refresh_ui();
}

void midi_mode_handle_aux1(void)
{
    if (!s_active) return;
    move_cursor(+1);
}

void midi_mode_handle_aux2(void)
{
    if (!s_active) return;
    move_cursor(-1);
}

void midi_mode_handle_aux3(void)
{
    if (!s_active) return;
    cycle_value(+1);
}

void midi_mode_handle_key(uint8_t note, bool on)
{
    if (!s_active || !on) return;
    switch (note) {
    case 60:    /* C  — row forward       */
        move_cursor(+1);
        break;
    case 61:    /* C# — row back          */
        move_cursor(-1);
        break;
    case 62:    /* D  — value back        */
        cycle_value(-1);
        break;
    case 63:    /* D# — value forward     */
        cycle_value(+1);
        break;
    default:
        break;
    }
}

void midi_mode_set_usb(bool on)
{
    set_row_value(MIDI_ROW_USB, on ? 1 : 0);
    if (s_active) refresh_ui();
}

/* ── SysEx editor ─────────────────────────────────
 * The ids follow md7_midi_param_t; the same rows the page edits, so the
 * transports stay exclusive and the laws, NVS and Board C follow.  A host
 * can't see the page's greyed rows, so a locked set is just left unchanged. */
int16_t midi_mode_host_get(uint8_t id)
{
    if (!s_loaded) load_config();
    switch (id) {
    case MD7_MIDI_BLUETOOTH:  return s_ble_on;
    case MD7_MIDI_USB:        return s_usb_on;
    case MD7_MIDI_CHANNEL:    return s_channel;
    case MD7_MIDI_M0_FEEL:    return s_m0_motor;
    case MD7_MIDI_M0_FEATURE: return s_m0_pc;
    case MD7_MIDI_M1_FEEL:    return s_m1_motor;
    case MD7_MIDI_M1_FEATURE: return s_m1_pc;
    default:                  return 0;
    }
}

void midi_mode_host_set(uint8_t id, int16_t value)
{
    static const int8_t ROW[MD7_MIDI_COUNT] = {
        [MD7_MIDI_BLUETOOTH]  = MIDI_ROW_BLE,
        [MD7_MIDI_USB]        = MIDI_ROW_USB,
        [MD7_MIDI_CHANNEL]    = MIDI_ROW_CHANNEL,
        [MD7_MIDI_M0_FEEL]    = MIDI_ROW_M0_MOTOR,
        [MD7_MIDI_M0_FEATURE] = MIDI_ROW_M0_PC,
        [MD7_MIDI_M1_FEEL]    = MIDI_ROW_M1_MOTOR,
        [MD7_MIDI_M1_FEATURE] = MIDI_ROW_M1_PC,
    };
    if (id >= MD7_MIDI_COUNT) return;
    if (id == MD7_MIDI_CHANNEL) value--;           /* the row counts from 0 */
    if (value < 0 || value >= row_options(ROW[id])) return;
    if (!s_loaded) load_config();
    uint8_t before = (uint8_t)midi_mode_host_get(id);
    set_row_value(ROW[id], (uint8_t)value);
    if (before == midi_mode_host_get(id)) return;
    /* The laws are only on the discs while this page is open: elsewhere the
     * mode showing owns them, and entering the page applies these. */
    if (s_active) refresh_ui();
}

uint8_t midi_mode_channel(void)
{
    if (!s_loaded) load_config();
    return s_channel;
}

int midi_mode_cursor(void)
{
    return s_cursor;
}

uint8_t midi_mode_pc_action(uint8_t motor)
{
    return motor == 0 ? s_m0_pc : s_m1_pc;
}

/* ── Knob → PC (HID / CC) ──────────────────────── */
static void pump_one(uint8_t motor, uint8_t action, float deg, int64_t now)
{
    if (action == MIDI_PC_OFF) { s_angle_valid[motor] = false; return; }

    if (!s_angle_valid[motor]) {
        s_angle_last[motor] = deg;
        s_angle_valid[motor] = true;
        s_accum[motor] = 0.0f;
    }
    float delta = deg - s_angle_last[motor];
    if (delta > 180.0f) delta -= 360.0f;
    if (delta < -180.0f) delta += 360.0f;
    s_angle_last[motor] = deg;
    s_accum[motor] += delta;

    if (action == MIDI_PC_CC_VOL) {
        if (now - s_last_cc_us < CC_VOL_INTERVAL_US) return;
        s_last_cc_us = now;
        /* Absolute angle → 0..127 volume. */
        float pct = deg / 360.0f;
        if (pct < 0.0f) pct = 0.0f;
        if (pct > 1.0f) pct = 1.0f;
        sound_comm_midi_cc(7, (uint8_t)lroundf(pct * 127.0f));
        return;
    }

    if (action == MIDI_PC_POINTER) {
        if (fabsf(s_accum[motor]) < POINTER_DEG_PER_PX) return;
        int px = (int)(s_accum[motor] / POINTER_DEG_PER_PX);
        if (px > 127) px = 127;
        if (px < -127) px = -127;
        s_accum[motor] -= (float)px * POINTER_DEG_PER_PX;
        sound_comm_midi_hid(1, (int8_t)px, 0);
        return;
    }

    /* Scroll: positive wheel = up, so invert the disc direction. */
    if (fabsf(s_accum[motor]) < WHEEL_DEG_PER_STEP) return;
    int steps = (int)(s_accum[motor] / WHEEL_DEG_PER_STEP);
    if (steps > 127) steps = 127;
    if (steps < -127) steps = -127;
    s_accum[motor] -= (float)steps * WHEEL_DEG_PER_STEP;
    if (action == MIDI_PC_WHEEL) {
        sound_comm_midi_hid(0, 0, (int8_t)(-steps));
    } else {
        sound_comm_midi_hid(0, (int8_t)steps, 0);
    }
}

void midi_mode_hid_pump(float m0_deg, float m1_deg)
{
    /* Board B reports both shafts in the same user frame — the one the
     * Turntable's platter needle draws straight from, where 0 deg is the
     * moulded marker pointing up.  So the dials take the angles as they
     * arrive.  This used to add 180 deg to M0, from when its calibration
     * zero sat opposite the marker; with that zero moved (Board B now
     * reports the user frame directly) the correction made the M0 needle
     * point 180 deg away from the disc. */
    s_m0_deg = m0_deg;
    s_m1_deg = m1_deg;
    if (s_m0_pc == MIDI_PC_OFF && s_m1_pc == MIDI_PC_OFF) return;
    int64_t now = esp_timer_get_time();
    pump_one(0, s_m0_pc, s_m0_deg, now);
    pump_one(1, s_m1_pc, s_m1_deg, now);
}
