/* Host tests for md7_protocol's md7_relay.h. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "md7_relay.h"

static size_t make(uint8_t *m, size_t len, unsigned seed)
{
    srand(seed);
    for (size_t i = 0; i < len; i++) m[i] = (uint8_t)(rand() & 0x7F);
    m[0] = 0xF0;
    m[len - 1] = 0xF7;
    return len;
}

typedef struct { uint8_t d[8][MD7_RELAY_DATA_MAX]; size_t n[8]; int count; } pieces_t;

static pieces_t split(const uint8_t *m, size_t len, uint8_t *counter)
{
    pieces_t p = { .count = 0 };
    size_t off = 0, n;
    while ((n = md7_relay_split(m, len, &off, counter, p.d[p.count])) > 0) {
        assert(n <= MD7_RELAY_DATA_MAX && n <= UART_FRAME_MAX_DATA);
        p.n[p.count++] = n;
    }
    assert(off == len);
    return p;
}

static size_t join(md7_relay_join_t *j, const pieces_t *p, int i)
{
    return md7_relay_join(j, p->d[i], p->n[i]);
}

static void test_every_length(void)
{
    md7_relay_join_t j = { 0 };
    uint8_t counter = 0, m[MD7_RELAY_MSG_MAX];
    for (size_t len = 2; len <= sizeof(m); len++) {
        make(m, len, (unsigned)len);
        pieces_t p = split(m, len, &counter);
        for (int i = 0; i < p.count; i++) {
            size_t got = join(&j, &p, i);
            assert(got == (i == p.count - 1 ? len : 0));
        }
        assert(memcmp(j.msg, m, len) == 0);
    }
    assert(j.bad == 0);
}

/* Lose, repeat or swap any one piece of the middle message of three: it must
 * not arrive changed, and the third must arrive whole unless its own start
 * was hit. */
static void test_damage(void)
{
    uint8_t m[3][MD7_RELAY_MSG_MAX];
    for (int kind = 0; kind < 3; kind++) {
        for (int hit = 0; hit < 5; hit++) {
            md7_relay_join_t j = { 0 };
            uint8_t counter = 29;           /* wraps on the way */
            pieces_t p[3];
            for (int k = 0; k < 3; k++) {
                make(m[k], MD7_RELAY_MSG_MAX, (unsigned)(k + 1));
                p[k] = split(m[k], MD7_RELAY_MSG_MAX, &counter);
                assert(p[k].count == 5);
            }
            bool got[3] = { false };
            for (int k = 0; k < 3; k++) {
                int order[7], n = 0;
                for (int i = 0; i < 5; i++) order[n++] = i;
                if (k == 1 && kind == 0) {          /* lost */
                    memmove(order + hit, order + hit + 1, (size_t)(4 - hit) * sizeof(int));
                    n--;
                } else if (k == 1 && kind == 1) {   /* twice */
                    memmove(order + hit + 1, order + hit, (size_t)(5 - hit) * sizeof(int));
                    n++;
                } else if (k == 1 && hit < 4) {     /* swapped */
                    order[hit] = hit + 1;
                    order[hit + 1] = hit;
                }
                for (int i = 0; i < n; i++) {
                    size_t len = join(&j, &p[k], order[i]);
                    if (!len) continue;
                    bool same = false;
                    for (int q = 0; q < 3; q++) {
                        if (len == MD7_RELAY_MSG_MAX && !memcmp(j.msg, m[q], len)) {
                            same = got[q] = true;
                        }
                    }
                    assert(same);
                }
            }
            assert(got[0] && got[2]);
            if (kind == 0) assert(!got[1]);
            if (kind != 2 || hit < 4) assert(j.bad > 0);
        }
    }
}

static void test_hostile(void)
{
    md7_relay_join_t j = { 0 };
    uint8_t d[MD7_RELAY_DATA_MAX + 8];
    memset(d, 0x11, sizeof(d));
    assert(md7_relay_join(&j, NULL, 5) == 0);
    assert(md7_relay_join(&j, d, 0) == 0);
    assert(md7_relay_join(&j, d, 1) == 0);
    assert(md7_relay_join(&j, d, MD7_RELAY_DATA_MAX + 1) == 0);
    /* never ends: must not run past the buffer */
    uint8_t c = 0;
    for (int i = 0; i < 100; i++, c = (c + 1) & 0x1F) {
        d[0] = (uint8_t)(c << 2 | (i == 0 ? MD7_HOST_PART_FIRST : 0));
        assert(md7_relay_join(&j, d, MD7_RELAY_DATA_MAX) == 0);
    }
    /* whole, but not SysEx */
    const uint8_t bad[][5] = {
        { 3, 0x90, 60, 100, 0xF7 }, { 3, 0xF0, 1, 2, 3 },
        { 3, 0xF0, 0x80, 2, 0xF7 }, { 3, 0xF0, 0xF7, 2, 0xF7 },
    };
    for (size_t i = 0; i < 4; i++) {
        md7_relay_join_t k = { 0 };
        assert(md7_relay_join(&k, bad[i], 5) == 0 && k.bad == 1);
    }
    srand(7);
    for (int i = 0; i < 300000; i++) {
        for (size_t b = 0; b < sizeof(d); b++) d[b] = (uint8_t)rand();
        size_t n = (size_t)rand() % sizeof(d);
        if (rand() & 1) d[0] &= 0x7F;
        size_t len = md7_relay_join(&j, d, n);
        assert(len == 0 || md7_relay_valid(j.msg, len));
    }
}

/* Channel messages between the pieces: told apart, and nothing is lost. */
static void test_short(void)
{
    for (int first = 0; first < 256; first++) {
        const uint8_t d[4] = { (uint8_t)first, 1, 2, 3 };
        bool channel = first >= 0x80 && first < 0xF0;
        bool two = (first & 0xE0) == 0xC0;
        assert(!md7_relay_is_short(d, 0) && !md7_relay_is_short(d, 1));
        assert(md7_relay_is_short(d, 2) == (channel && two));
        assert(md7_relay_is_short(d, 3) == (channel && !two));
        assert(!md7_relay_is_short(d, 4));
        assert(!md7_relay_is_short((const uint8_t[]){ (uint8_t)first, 1, 0x80 }, 3));
    }
    assert(!md7_relay_is_short(NULL, 3));

    uint8_t m[MD7_RELAY_MSG_MAX] = { 0xF0 }, counter = 0, out[MD7_RELAY_DATA_MAX];
    m[sizeof(m) - 1] = 0xF7;
    for (int i = 0; i < 100; i++) {
        md7_relay_join_t j = { 0 };
        size_t off = 0, n, whole = 0;
        while ((n = md7_relay_split(m, sizeof(m), &off, &counter, out)) > 0) {
            assert(!md7_relay_is_short(out, n));    /* no piece looks like one */
            whole = md7_relay_join(&j, out, n);
        }
        assert(whole == sizeof(m) && j.bad == 0);
    }
}

static void test_pace(void)
{
    /* A 1 ms tick, nothing but relay: how fast, and how much is queued? */
    const uint32_t piece = md7_relay_wire_us(MD7_RELAY_DATA_MAX);
    assert(piece > 2600 && piece < 2800);
    md7_relay_pace_t p = { 0 };
    int64_t now = 1000000, start = now, most = 0;
    int sent = 0;
    while (now - start < 1000000) {
        uint32_t wait = md7_relay_wait_us(&p, now);
        if (wait) {
            now += 1000 * ((wait + 999) / 1000);
            continue;
        }
        md7_relay_sent(&p, now, MD7_RELAY_DATA_MAX);
        if (p.clear_us - now > most) most = p.clear_us - now;
        sent++;
    }
    assert(most <= 2 * (int64_t)piece);
    int full = 1000000 / (int)piece;
    assert(sent >= full - 2 && sent <= full + 2);
    printf("relay: %d bytes/s, others wait %.1f ms at most\n",
           sent * MD7_RELAY_PART_MAX, (double)most / 1000);
}

int main(void)
{
    test_every_length();
    test_short();
    test_damage();
    test_hostile();
    test_pace();
    puts("relay: ok");
    return 0;
}
