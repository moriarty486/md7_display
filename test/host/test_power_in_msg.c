#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "power_in_msg.h"

static power_in_req_t feed(power_in_parser_t *p, const uint8_t *m, size_t n)
{
    power_in_req_t got = POWER_IN_NONE;
    for (size_t i = 0; i < n; i++) {
        power_in_req_t r = power_in_feed(p, m[i]);
        if (r != POWER_IN_NONE) got = r;
    }
    return got;
}
#define FEED(p, ...) feed(p, (const uint8_t[]){ __VA_ARGS__ }, \
                          sizeof((const uint8_t[]){ __VA_ARGS__ }))

static void test_requests(void)
{
    power_in_parser_t p = { 0 };
    assert(FEED(&p, 0xF0, 0x7E, 0x7F, 0x06, 0x01, 0xF7) == POWER_IN_INQUIRY);
    assert(FEED(&p, 0xF0, 0x7E, 0x00, 0x06, 0x01, 0xF7) == POWER_IN_INQUIRY);
}

static void test_relayed(void)
{
    /* Whole and unchanged, up to the longest; one byte more is refused. */
    for (size_t len = 6; len <= POWER_IN_MSG_MAX + 1; len++) {
        uint8_t m[POWER_IN_MSG_MAX + 1] = { 0xF0, 0x7D, 0x4D, 0x37 };
        for (size_t i = 4; i < len; i++) m[i] = (uint8_t)(i * 7 & 0x7F);
        m[len - 1] = 0xF7;
        power_in_parser_t p = { 0 };
        power_in_req_t r = feed(&p, m, len);
        assert(r == (len <= POWER_IN_MSG_MAX ? POWER_IN_RELAY : POWER_IN_NONE));
        if (r) assert(p.len == len && memcmp(p.buf, m, len) == 0);
    }
    power_in_parser_t p = { 0 };
    assert(FEED(&p, 0xF0, 0x7D, 0x4D, 0x37, 0xF7) == POWER_IN_NONE);
    /* clock in the middle is taken out */
    assert(FEED(&p, 0xF0, 0x7D, 0xF8, 0x4D, 0x37, 0x01, 0xF7) == POWER_IN_RELAY);
    assert(p.len == 6);
}

static void test_real_time_bytes_inside(void)
{
    power_in_parser_t p = { 0 };
    assert(FEED(&p, 0xF0, 0xF8, 0x7E, 0x7F, 0xFE, 0x06, 0x01, 0xF8, 0xF7) ==
           POWER_IN_INQUIRY);
}

static void test_ignored(void)
{
    power_in_parser_t p = { 0 };
    assert(FEED(&p, 0xF7) == POWER_IN_NONE);
    assert(FEED(&p, 60, 100, 0xF8, 0xFA, 0xFE) == POWER_IN_NONE);
    assert(FEED(&p, 0xF2, 1, 2, 3) == POWER_IN_NONE);
    assert(FEED(&p, 0xF0, 0xF7) == POWER_IN_NONE);
    assert(FEED(&p, 0xF0, 0x7D, 0x4D, 0x38, 0x02, 0xF7) == POWER_IN_NONE);   /* another product */
    /* cut off by a note, then its tail arrives */
    assert(FEED(&p, 0xF0, 0x7E, 0x7F, 0x06, 0x90, 0x01, 0xF7) == POWER_IN_NONE);
    /* a new F0 starts again */
    assert(FEED(&p, 0xF0, 0x7D, 0x4D, 0xF0, 0x7E, 0x7F, 0x06, 0x01, 0xF7) ==
           POWER_IN_INQUIRY);
}

static void expect_short(power_in_parser_t *p, const uint8_t *m, size_t n)
{
    assert(p->len == n && memcmp(p->buf, m, n) == 0);
}

static void test_channel_messages(void)
{
    for (int status = 0x80; status < 0xF0; status++) {
        power_in_parser_t p = { 0 };
        const uint8_t m[3] = { (uint8_t)status, 74, 0 };
        size_t n = (status & 0xE0) == 0xC0 ? 2 : 3;
        assert(feed(&p, m, n - 1) == POWER_IN_NONE);
        assert(power_in_feed(&p, 0xF8) == POWER_IN_NONE);   /* clock inside */
        assert(power_in_feed(&p, m[n - 1]) == POWER_IN_SHORT);
        expect_short(&p, m, n);
        assert(feed(&p, m + 1, n - 1) == POWER_IN_SHORT);   /* running status */
        expect_short(&p, m, n);
    }
    power_in_parser_t p = { 0 };
    /* cut off, then a whole one; SysEx ends running status; one cuts SysEx */
    assert(FEED(&p, 0xB0, 74, 0xC0, 5) == POWER_IN_SHORT);
    expect_short(&p, (const uint8_t[]){ 0xC0, 5 }, 2);
    assert(FEED(&p, 0xF0, 0x7E, 0x7F, 0x06, 0x01, 0xF7) == POWER_IN_INQUIRY);
    assert(FEED(&p, 5, 6) == POWER_IN_NONE);
    assert(FEED(&p, 0xF0, 0x7D, 0x4D, 0xB0, 74, 9) == POWER_IN_SHORT);
    expect_short(&p, (const uint8_t[]){ 0xB0, 74, 9 }, 3);
    assert(FEED(&p, 0xF7, 1, 2) == POWER_IN_NONE);
}

static void test_every_length(void)
{
    for (size_t n = 0; n < 600; n++) {
        power_in_parser_t p = { 0 };
        assert(power_in_feed(&p, 0xF0) == POWER_IN_NONE);
        for (size_t i = 0; i < n; i++) {
            assert(power_in_feed(&p, 0x7E) == POWER_IN_NONE);
        }
        assert(power_in_feed(&p, 0xF7) == POWER_IN_NONE);
        assert(FEED(&p, 0xF0, 0x7E, 0x7F, 0x06, 0x01, 0xF7) == POWER_IN_INQUIRY);
    }
}

int main(void)
{
    test_requests();
    test_relayed();
    test_real_time_bytes_inside();
    test_ignored();
    test_channel_messages();
    test_every_length();
    puts("power_in_msg: ok");
    return 0;
}
