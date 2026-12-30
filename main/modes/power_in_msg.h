/*
 * power_in_msg.h — finds the messages in what the Power In port receives and
 * says who answers them.
 *
 * No ESP-IDF here, so test/host can run it.
 *
 *   F0 7E <id> 06 01 F7      Device Inquiry -> Identity Reply, model 02 00
 *   F0 7D 4D 37 ... F7       the editor's protocol -> Board C
 *   80-EF                    notes, controllers and so on -> Board C
 *
 * Everything else, MIDI Clock included, is ignored.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define POWER_IN_MSG_MAX    512  /* MD7_RELAY_MSG_MAX; longer is ignored */

typedef struct {
    uint8_t buf[POWER_IN_MSG_MAX];
    size_t  len;
    bool    in_sysex;
    bool    too_long;
    uint8_t status;          /* of the channel messages; 0 = none */
    uint8_t got;             /* data bytes since the last whole one */
} power_in_parser_t;

typedef enum {
    POWER_IN_NONE = 0,
    POWER_IN_INQUIRY,
    POWER_IN_RELAY,          /* p->buf holds p->len bytes, F0 to F7 */
    POWER_IN_SHORT,          /* the same, for a channel message */
} power_in_req_t;

/* Feed one received byte. Returns a request when it completes one; p->buf
 * and p->len stay as they are until the next byte. */
power_in_req_t power_in_feed(power_in_parser_t *p, uint8_t byte);

/* The Identity Reply. */
extern const uint8_t POWER_IN_IDENTITY[15];
