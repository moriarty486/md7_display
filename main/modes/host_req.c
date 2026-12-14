/*
 * host_req.c — see host_req.h.  Only HELLO so far (Board A's version, which
 * Board C puts in its own HELLO reply); parameters and the screen come later.
 */
#include "modes/host_req.h"

#define CMD_HELLO        0x01
#define REPLY            0x40
#define STATUS_OK        0x00
#define ERR_UNKNOWN_CMD  0x01
#define ERR_BAD_FORMAT   0x02

size_t host_req_handle(const uint8_t *data, size_t n, const uint8_t version[3],
                       uint8_t *out)
{
    if (!data || n < 3) return 0;               /* source, seq, cmd */
    for (size_t i = 0; i < n; i++) {
        if (data[i] & 0x80) return 0;           /* Board C never sends this */
    }
    uint8_t source = data[0], seq = data[1], cmd = data[2];
    if (seq == 0 || cmd >= REPLY) return 0;     /* not a request */

    out[0] = source;
    out[1] = seq;
    out[2] = (uint8_t)(cmd + REPLY);
    if (cmd != CMD_HELLO) {
        out[3] = ERR_UNKNOWN_CMD;
        return 4;
    }
    if (n != 3) {
        out[3] = ERR_BAD_FORMAT;
        return 4;
    }
    out[3] = STATUS_OK;
    for (int i = 0; i < 3; i++) out[4 + i] = version[i] & 0x7F;
    return HOST_RSP_MAX;
}
