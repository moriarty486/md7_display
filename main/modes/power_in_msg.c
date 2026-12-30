/* power_in_msg.c — see power_in_msg.h. */
#include "power_in_msg.h"

const uint8_t POWER_IN_IDENTITY[15] = {
    0xF0, 0x7E, 0x7F, 0x06, 0x02, 0x7D,
    0x4D, 0x37,                             /* family, as on Board C    */
    0x02, 0x00,                             /* model: 01 is Board C     */
    0x00, 0x00, 0x00, 0x00, 0xF7,
};

static power_in_req_t classify(const uint8_t *m, size_t len)
{
    if (len == 6 && m[1] == 0x7E && m[3] == 0x06 && m[4] == 0x01) {
        return POWER_IN_INQUIRY;
    }
    if (len > 5 && m[1] == 0x7D && m[2] == 0x4D && m[3] == 0x37) {
        return POWER_IN_RELAY;
    }
    return POWER_IN_NONE;
}

power_in_req_t power_in_feed(power_in_parser_t *p, uint8_t byte)
{
    if (byte >= 0xF8) return POWER_IN_NONE;     /* real time: may interleave */

    if (byte == 0xF0) {
        p->in_sysex = true;
        p->too_long = false;
        p->status = 0;
        p->buf[0] = byte;
        p->len = 1;
        return POWER_IN_NONE;
    }
    if ((byte & 0x80) && !(p->in_sysex && byte == 0xF7)) {
        p->in_sysex = false;                    /* cut off by another message */
        p->status = byte < 0xF0 ? byte : 0;
        p->got = 0;
        return POWER_IN_NONE;
    }
    if (!p->in_sysex) {
        if (!p->status) return POWER_IN_NONE;
        p->buf[0] = p->status;                  /* running status, too */
        p->buf[1 + p->got++] = byte;
        if (p->got < ((p->status & 0xE0) == 0xC0 ? 1 : 2)) return POWER_IN_NONE;
        p->len = 1 + p->got;
        p->got = 0;
        return POWER_IN_SHORT;
    }
    if (p->len == sizeof(p->buf)) {
        p->too_long = true;
    } else {
        p->buf[p->len++] = byte;
    }
    if (byte != 0xF7) return POWER_IN_NONE;
    p->in_sysex = false;
    return p->too_long ? POWER_IN_NONE : classify(p->buf, p->len);
}
