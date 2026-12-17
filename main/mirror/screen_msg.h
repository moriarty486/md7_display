/*
 * screen_msg.h — SCREEN_STATE and SCREEN_TILE notice bodies (MD-7 SysEx
 * §7), and splitting a long body into CMD_HOST_RSP_PART pieces.  A body is
 * what CMD_HOST_RSP carries after the source: seq 0, cmd, payload, all 7-bit.
 * No ESP-IDF dependencies: see test/host.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "md7_protocol.h"

/* Body bytes around the pixels: seq, cmd, five u14, format, blob length, crc. */
#define SCREEN_TILE_OVERHEAD   20
/* Most encoded bytes one tile can carry and still fit a long body. */
#define SCREEN_TILE_DATA_MAX   423
/* Body bytes around the text: seq, cmd, mode, page, row, blob length. */
#define SCREEN_STATE_OVERHEAD  7
/* Longest text a SCREEN_STATE carries. */
#define SCREEN_TEXT_MAX        424

_Static_assert(SCREEN_TILE_OVERHEAD + SCREEN_TILE_DATA_MAX +
               (SCREEN_TILE_DATA_MAX + 6) / 7 <= MD7_HOST_LONG_BODY_MAX,
               "a tile fits a long body");
_Static_assert(SCREEN_STATE_OVERHEAD + SCREEN_TEXT_MAX +
               (SCREEN_TEXT_MAX + 6) / 7 <= MD7_HOST_LONG_BODY_MAX,
               "the text fits a long body");

/** pack(n) of the spec: groups of 7 bytes, each after a byte of high bits. */
size_t screen_pack(const uint8_t *in, size_t n, uint8_t *out);

/** CRC-32 (zlib). */
uint32_t screen_crc32(const uint8_t *data, size_t n);

/** A SCREEN_TILE body; data is at most SCREEN_TILE_DATA_MAX bytes.  Returns
 *  its length (at most MD7_HOST_LONG_BODY_MAX), 0 if the arguments are bad. */
size_t screen_msg_tile(uint16_t frame, uint16_t x, uint16_t y, uint16_t w,
                       uint16_t h, uint8_t format, const uint8_t *data,
                       size_t n, uint8_t *body);

/** A SCREEN_STATE body; text is at most SCREEN_TEXT_MAX bytes. */
size_t screen_msg_state(uint8_t mode, uint8_t page, uint8_t row,
                        const char *text, size_t n, uint8_t *body);

/**
 * The next CMD_HOST_RSP_PART data of body (flags + up to
 * MD7_HOST_PART_MAX bytes) into out, from *offset, which it moves on.
 * *counter is the running piece counter (0-31).  Returns the data length, 0
 * once the whole body has gone.
 */
size_t screen_msg_part(const uint8_t *body, size_t n, size_t *offset,
                       uint8_t *counter, uint8_t *out);

/** UART bytes a body costs in pieces: each frame is sync, length, cmd,
 *  flags, data, checksum. */
size_t screen_msg_wire_bytes(size_t body_len);
