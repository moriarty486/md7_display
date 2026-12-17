/*
 * midi_in_map.c — what an incoming MIDI message means in Free Play
 */
#include "midi_in_map.h"
#include "md7_protocol.h"

const midi_cc_param_t MIDI_CC_PARAMS[MIDI_CC_PARAM_COUNT] = {
    {   1, PARAM_FILTER_MOD    },
    {  74, PARAM_FILTER_CUTOFF },
    {  71, PARAM_FILTER_RES    },
    { 102, PARAM_FILTER_ENV    },
    { 103, PARAM_FILTER_KBD    },
    { 104, PARAM_FILTER_TYPE   },
    {  77, PARAM_VIBRATO       },
    {  73, PARAM_ADSR_ATTACK   },
    {  75, PARAM_ADSR_DECAY    },
    {  79, PARAM_ADSR_SUSTAIN  },
    {  72, PARAM_ADSR_RELEASE  },
};

int midi_part_index(uint8_t param)
{
    switch (param) {
    case PARAM_PART_VOLUME:     return 0;
    case PARAM_PART_EXPRESSION: return 1;
    case PARAM_PART_PAN:        return 2;
    default:                    return -1;
    }
}

uint8_t midi_part_neutral(int index)
{
    static const uint8_t neutral[MIDI_PART_COUNT] = {
        MIDI_PART_VOLUME_NEUTRAL, MIDI_PART_EXPRESSION_NEUTRAL,
        MIDI_PART_PAN_NEUTRAL,
    };
    return (index >= 0 && index < MIDI_PART_COUNT) ? neutral[index] : 0;
}

midi_action_t midi_in_map(const uint8_t *msg, size_t len, uint8_t channel,
                          uint8_t *bank)
{
    midi_action_t a = { MIDI_ACT_NONE, 0, 0, 0 };
    if (!msg || !bank || len < 2) return a;

    uint8_t status = msg[0];
    /* Channel messages only: system messages have no use yet. */
    if (status < 0x80 || status >= 0xF0) return a;
    if ((status & 0x0F) + 1 != channel) return a;

    uint8_t type = status & 0xF0;
    size_t  need = (type == 0xC0 || type == 0xD0) ? 2 : 3;
    if (len < need) return a;
    uint8_t d1 = msg[1];
    uint8_t d2 = (need == 3) ? msg[2] : 0;
    if ((d1 | d2) & 0x80) return a;

    switch (type) {
    case 0x80:
        a.act = MIDI_ACT_NOTE_OFF;
        a.note = d1;
        break;
    case 0x90:
        a.act = d2 ? MIDI_ACT_NOTE_ON : MIDI_ACT_NOTE_OFF;
        a.note = d1;
        a.value = d2;
        break;
    case 0xE0:
        a.act = MIDI_ACT_BEND;
        a.value = (uint16_t)(d1 | (d2 << 7));
        break;
    case 0xC0: {
        uint32_t patch = (uint32_t)*bank * 128u + d1;
        if (patch < MIDI_IN_PATCH_COUNT) {
            a.act = MIDI_ACT_PATCH;
            a.value = (uint16_t)patch;
        }
        break;
    }
    case 0xB0:
        if (d1 == 0) {
            *bank = d2;
        } else if (d1 == 64) {
            a.act = MIDI_ACT_SUSTAIN;
            a.value = d2 >= 64;
        } else if (d1 == 7 || d1 == 11 || d1 == 10) {
            a.act = MIDI_ACT_PART;
            a.param = d1 == 7 ? PARAM_PART_VOLUME
                    : d1 == 11 ? PARAM_PART_EXPRESSION : PARAM_PART_PAN;
            a.value = d2;
        } else if (d1 == 120 || d1 == 123) {
            a.act = MIDI_ACT_ALL_NOTES_OFF;
        } else if (d1 == 121) {
            a.act = MIDI_ACT_RESET_CONTROLLERS;
        } else if (d1 == 119) {
            a.act = MIDI_ACT_STATE_REQUEST;
        } else {
            for (size_t i = 0; i < MIDI_CC_PARAM_COUNT; i++) {
                if (MIDI_CC_PARAMS[i].cc == d1) {
                    a.act = MIDI_ACT_PARAM;
                    a.param = MIDI_CC_PARAMS[i].param;
                    a.value = d2;
                    break;
                }
            }
        }
        break;
    default:
        break;
    }
    return a;
}

midi_action_t midi_in_map_pads(const uint8_t *msg, size_t len, uint8_t channel)
{
    uint8_t bank = 0;      /* Bank Select does nothing on the pads */
    midi_action_t a = midi_in_map(msg, len, channel, &bank);
    switch (a.act) {
    case MIDI_ACT_NOTE_ON:
    case MIDI_ACT_NOTE_OFF:
        if (a.note >= MIDI_PAD_FIRST_NOTE &&
            a.note < MIDI_PAD_FIRST_NOTE + MIDI_PAD_COUNT) return a;
        break;
    case MIDI_ACT_ALL_NOTES_OFF:
        return a;
    default:
        break;
    }
    midi_action_t none = { MIDI_ACT_NONE, 0, 0, 0 };
    return none;
}
