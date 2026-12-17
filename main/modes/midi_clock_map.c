#include "midi_clock_map.h"

#include "md7_protocol.h"

mclk_act_t mclk_transport_act(uint8_t byte, bool playing)
{
    switch (byte) {
    case 0xFA: return MCLK_START;
    case 0xFB: return playing ? MCLK_NONE : MCLK_CONTINUE;
    case 0xFC: return playing ? MCLK_STOP : MCLK_NONE;
    default:   return MCLK_NONE;
    }
}

uint16_t mclk_display_bpm(uint16_t own, uint8_t state, uint16_t reported)
{
    bool following = state == MD7_CLOCK_STATE_LOCKED || state == MD7_CLOCK_STATE_LOST;
    return (following && reported > 0) ? reported : own;
}

uint8_t mclk_clean_mode(uint8_t mode)
{
    return (mode == MD7_CLOCK_SEND || mode == MD7_CLOCK_EXTERNAL) ? mode
                                                                   : MD7_CLOCK_INTERNAL;
}
