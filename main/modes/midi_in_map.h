/*
 * midi_in_map.h — what an incoming MIDI message means in Free Play
 *
 * Pure translation, no ESP-IDF: see test/host.  The numbers follow Phase 1
 * and the CC119 request of Phase 2 in the sound engine repo's
 * doc/midi_implementation.md.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MIDI_ACT_NONE = 0,
    MIDI_ACT_NOTE_ON,        /* note, value = velocity 1..127          */
    MIDI_ACT_NOTE_OFF,       /* note                                   */
    MIDI_ACT_BEND,           /* value = 14-bit, 8192 = centre          */
    MIDI_ACT_SUSTAIN,        /* value = 0 or 1                         */
    MIDI_ACT_PATCH,          /* value = patch 0..359                   */
    MIDI_ACT_PARAM,          /* param = PARAM_*, value = 0..127        */
    MIDI_ACT_PART,           /* part mix: param = PARAM_PART_*, value = 0..127 */
    MIDI_ACT_ALL_NOTES_OFF,
    MIDI_ACT_RESET_CONTROLLERS,
    MIDI_ACT_STATE_REQUEST,  /* the host asks what everything is set to */
} midi_act_t;

typedef struct {
    midi_act_t act;
    uint8_t    note;
    uint8_t    param;
    uint16_t   value;
} midi_action_t;

/** Patch slots reachable by Bank Select + Program Change. */
#define MIDI_IN_PATCH_COUNT 360

/** Control Change number ↔ Free Play sound parameter. */
typedef struct {
    uint8_t cc;
    uint8_t param;
} midi_cc_param_t;

#define MIDI_CC_PARAM_COUNT 11
extern const midi_cc_param_t MIDI_CC_PARAMS[MIDI_CC_PARAM_COUNT];

/** Part mix a host sets with CC7 (volume), CC11 (expression) and CC10 (pan).
 *  Neutral = the unit as it sounds without a host. */
#define MIDI_PART_COUNT 3
#define MIDI_PART_VOLUME_NEUTRAL     127
#define MIDI_PART_EXPRESSION_NEUTRAL 127
#define MIDI_PART_PAN_NEUTRAL        64

/** Index into the part mix for a PARAM_PART_* id, or -1. */
int midi_part_index(uint8_t param);
/** The neutral value of part `index` (0 volume, 1 expression, 2 pan). */
uint8_t midi_part_neutral(int index);

/** Translate one complete message.  `channel` is 1..16: messages on other
 *  channels do nothing.  `bank` holds the last CC0 value and is updated. */
midi_action_t midi_in_map(const uint8_t *msg, size_t len, uint8_t channel,
                          uint8_t *bank);

/** Beat & Sampler: the kit has 13 pads on notes 60 (C4) to 72 (C-HIGH), as
 *  the keys do.  Same translation as midi_in_map(), cut down to what the
 *  pads can do: note on/off for those notes, and All Sound Off / All Notes
 *  Off.  Everything else (other notes, bend, sound CCs, patch select) does
 *  nothing here. */
#define MIDI_PAD_FIRST_NOTE 60
#define MIDI_PAD_COUNT      13

midi_action_t midi_in_map_pads(const uint8_t *msg, size_t len, uint8_t channel);

#ifdef __cplusplus
}
#endif
