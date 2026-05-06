/*
 * note_mapper.h — MIDI Note → Motor Torque/Angle Mapping
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Parameters that govern how a single layer maps a note to motor output. */
typedef struct {
    uint8_t  midi_channel;      /* 0–15 */
    int8_t   transpose;         /* semitones, -127..127 */
    uint8_t  velocity_curve;    /* 0=linear, 1=soft, 2=hard */
    uint8_t  torque_scale;      /* 0–127 percent scaling */
    uint8_t  angle_offset_deg;  /* 0–360 */
    uint8_t  vibrato_depth;     /* 0–127 */
    bool     enabled;
} layer_params_t;

/** The global mapping state (4 layers × 2 motors). */
typedef struct {
    layer_params_t layer[4];
    uint8_t        motor_assign[4];   /* motor index 0 or 1 */
    bool           mono_mode;         /* true → single note, last-wins */
    uint8_t        active_notes[16];  /* currently held notes (mono=1) */
    uint8_t        note_count;
} note_mapper_t;

/** Initialise the note mapper to defaults. */
void note_mapper_init(note_mapper_t *nm);

/** Process a Note-On event. Returns the motor torque (-127..127) and
 *  angle (0–360) that should be sent for each layer/motor combo.
 *  out_torque: [4][2]  layer × motor
 *  out_angle:  [4][2]
 */
void note_mapper_note_on(note_mapper_t *nm, uint8_t note, uint8_t velocity,
                         int8_t out_torque[4][2], uint16_t out_angle[4][2]);

/** Process a Note-Off event. Clears the note from the engine. */
void note_mapper_note_off(note_mapper_t *nm, uint8_t note);

/** Update a single layer's parameters at runtime. */
void note_mapper_set_layer(note_mapper_t *nm, uint8_t layer_idx,
                           const layer_params_t *params);

/** Assign a layer to a motor (0 or 1). */
void note_mapper_assign_motor(note_mapper_t *nm, uint8_t layer_idx,
                              uint8_t motor_idx);

#ifdef __cplusplus
}
#endif