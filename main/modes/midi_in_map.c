/*
 * midi_in_map.c — what an incoming MIDI message means in Free Play
 */
#include "midi_in_map.h"
#include "md7_protocol.h"

/* Control Change number → Free Play sound parameter. */
static const struct {
    uint8_t cc;
    uint8_t param;
} s_cc_params[] = {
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
        } else if (d1 == 120 || d1 == 123) {
            a.act = MIDI_ACT_ALL_NOTES_OFF;
        } else if (d1 == 121) {
            a.act = MIDI_ACT_RESET_CONTROLLERS;
        } else {
            for (size_t i = 0; i < sizeof(s_cc_params) / sizeof(s_cc_params[0]); i++) {
                if (s_cc_params[i].cc == d1) {
                    a.act = MIDI_ACT_PARAM;
                    a.param = s_cc_params[i].param;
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
