/*
 * midi_echo.c — telling a MIDI host what Free Play is set to
 */
#include "midi_echo.h"

void midi_echo_forget(midi_state_t *heard)
{
    heard->patch = -1;
    for (int i = 0; i < MIDI_CC_PARAM_COUNT; i++) heard->value[i] = -1;
}

bool midi_echo_next(midi_state_t *heard, const midi_state_t *now,
                    midi_report_t *out)
{
    if (heard->patch != now->patch) {
        heard->patch = now->patch;
        *out = (midi_report_t){ .is_patch = true, .patch = (uint16_t)now->patch };
        return true;
    }
    for (int i = 0; i < MIDI_CC_PARAM_COUNT; i++) {
        if (heard->value[i] == now->value[i]) continue;
        heard->value[i] = now->value[i];
        *out = (midi_report_t){ .cc = MIDI_CC_PARAMS[i].cc,
                                .value = (uint8_t)(now->value[i] & 0x7F) };
        return true;
    }
    return false;
}
