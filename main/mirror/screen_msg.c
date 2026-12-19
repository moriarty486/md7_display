/*
 * screen_msg.c — see screen_msg.h.
 */
#include "mirror/screen_msg.h"

#include <string.h>

size_t screen_pack(const uint8_t *in, size_t n, uint8_t *out)
{
    size_t at = 0;
    for (size_t g = 0; g < n; g += 7) {
        size_t k = n - g < 7 ? n - g : 7;
        uint8_t high = 0;
        for (size_t i = 0; i < k; i++) high |= (uint8_t)((in[g + i] >> 7) << i);
        out[at++] = high;
        for (size_t i = 0; i < k; i++) out[at++] = in[g + i] & 0x7F;
    }
    return at;
}

uint32_t screen_crc32(const uint8_t *data, size_t n)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) crc = (crc >> 1) ^ (0xEDB88320u & -(crc & 1));
    }
    return ~crc;
}

static size_t put_u14(uint8_t *out, uint16_t v)
{
    out[0] = v & 0x7F;
    out[1] = (v >> 7) & 0x7F;
    return 2;
}

static size_t put_u35(uint8_t *out, uint32_t v)
{
    for (int i = 0; i < 5; i++) {
        out[i] = v & 0x7F;
        v >>= 7;
    }
    return 5;
}

size_t screen_msg_tile(uint16_t frame, uint16_t x, uint16_t y, uint16_t w,
                       uint16_t h, uint8_t format, const uint8_t *data,
                       size_t n, uint8_t *body)
{
    if (!data || !body || n == 0 || n > SCREEN_TILE_DATA_MAX || w == 0 ||
        h == 0 || format > 0x7F || frame > 0x3FFF) {
        return 0;
    }
    size_t at = 0;
    body[at++] = 0;
    body[at++] = MD7_HOST_SCREEN_TILE;
    at += put_u14(body + at, frame);
    at += put_u14(body + at, x);
    at += put_u14(body + at, y);
    at += put_u14(body + at, w);
    at += put_u14(body + at, h);
    body[at++] = format;
    at += put_u14(body + at, (uint16_t)n);
    at += screen_pack(data, n, body + at);
    at += put_u35(body + at, screen_crc32(data, n));
    return at;
}

size_t screen_msg_state(uint8_t mode, uint8_t page, uint8_t row,
                        const char *text, size_t n, uint8_t *body)
{
    if (!body || (n && !text) || n > SCREEN_TEXT_MAX) return 0;
    size_t at = 0;
    body[at++] = 0;
    body[at++] = MD7_HOST_SCREEN_STATE;
    body[at++] = mode & 0x7F;
    body[at++] = page & 0x7F;
    body[at++] = row & 0x7F;
    at += put_u14(body + at, (uint16_t)n);
    at += screen_pack((const uint8_t *)text, n, body + at);
    return at;
}

size_t screen_msg_part(const uint8_t *body, size_t n, size_t *offset,
                       uint8_t *counter, uint8_t *out)
{
    if (!body || !offset || !counter || !out || *offset >= n) return 0;
    size_t k = n - *offset;
    if (k > MD7_HOST_PART_MAX) k = MD7_HOST_PART_MAX;
    uint8_t flags = (uint8_t)((*counter & 0x1F) << MD7_HOST_PART_COUNT_SHIFT);
    if (*offset == 0) flags |= MD7_HOST_PART_FIRST;
    if (*offset + k == n) flags |= MD7_HOST_PART_LAST;
    out[0] = flags;
    memcpy(out + 1, body + *offset, k);
    *offset += k;
    *counter = (uint8_t)((*counter + 1) & 0x1F);
    return 1 + k;
}

size_t screen_msg_wire_bytes(size_t body_len)
{
    size_t parts = (body_len + MD7_HOST_PART_MAX - 1) / MD7_HOST_PART_MAX;
    return body_len + parts * 5;
}
