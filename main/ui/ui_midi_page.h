/*
 * ui_midi_page.h — MIDI / USB Out page (Board A)
 */
#pragma once

#include "lvgl.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MIDI_ROW_BLE = 0,
    MIDI_ROW_USB,
    MIDI_ROW_CHANNEL,
    MIDI_ROW_M0_MOTOR,
    MIDI_ROW_M0_PC,
    MIDI_ROW_M1_MOTOR,
    MIDI_ROW_M1_PC,
    MIDI_ROW_COUNT
} midi_row_t;

/* Physical feel of a knob (Board B motor law). */
typedef enum {
    MIDI_MOTOR_DETENT_101 = 0,  /* 101 detents — pitch-style absolute knob */
    MIDI_MOTOR_DETENT_9,        /* 9 detents  — coarse selector             */
    MIDI_MOTOR_FREE,            /* free spin, no detents                    */
    MIDI_MOTOR_SPRING,          /* spring back to centre                    */
    MIDI_MOTOR_CLICKS_24,       /* 24 haptic clicks, rests where left       */
    MIDI_MOTOR_COUNT
} midi_motor_law_t;

/* What the knob sends to a PC over USB/BLE HID or MIDI. */
typedef enum {
    MIDI_PC_OFF = 0,
    MIDI_PC_WHEEL,      /* vertical scroll   */
    MIDI_PC_SCROLL_X,   /* horizontal scroll */
    MIDI_PC_POINTER,    /* mouse pointer X   */
    MIDI_PC_CC_VOL,     /* MIDI CC 7         */
    MIDI_PC_COUNT
} midi_pc_action_t;

const char *midi_motor_law_name(uint8_t law);
const char *midi_pc_action_name(uint8_t action);

typedef struct {
    bool ble_enabled;
    bool usb_enabled;
    bool ble_advertising;
    bool ble_connected;
    bool usb_mounted;
    uint8_t channel;
    uint8_t locked_mask;    /* bit0 = Bluetooth row greyed, bit1 = USB row  */
    uint8_t busy_mask;      /* bit set while a transport is switching roles */
    bool status_unknown;    /* Board C silent: transport states are stale    */
    uint16_t notes_sent;
    uint8_t m0_motor;
    uint8_t m1_motor;
    uint8_t m0_pc;
    uint8_t m1_pc;
    int cursor;
    /* Live knob angles for the two dials (degrees, 0 = 12 o'clock). */
    float m0_deg;
    float m1_deg;
    int8_t active_knob;     /* -1 none, 0 = M0 dial highlighted, 1 = M1 */
    int8_t active_line;     /* caption the cursor edits: 0 = knob feel (the
                               "Control" row), 1 = PC action (the "Feature"
                               row), -1 = neither                            */
} midi_page_view_t;

void midi_page_create(lv_obj_t *parent);
void midi_page_update(const midi_page_view_t *view);

#ifdef __cplusplus
}
#endif
