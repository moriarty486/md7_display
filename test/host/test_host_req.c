/*
 * Host test for host_req.c: the editor's parameter requests, the repeat rule
 * and the change notices.  Vectors are the body part of the ones in the sound
 * engine's doc/sysex_implementation.md §9.
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "host_req.h"

#define USB 0
#define BLE 1

static int16_t s_value[4][MD7_SOUND_COUNT];
static int     s_sets;
static bool    s_busy;

static int16_t get(void *ctx, uint8_t page, uint8_t id)
{
    (void)ctx;
    return s_value[page][id];
}

static bool set(void *ctx, uint8_t page, uint8_t id, int16_t v)
{
    (void)ctx;
    if (s_busy) return false;
    s_sets++;
    s_value[page][id] = v;
    return true;
}

static const host_params_io_t IO = { .get = get, .set = set };
static host_req_t s_h;
static uint8_t s_out[HOST_RSP_MAX];
static uint32_t s_now;

static void reset(void)
{
    memset(&s_h, 0, sizeof(s_h));
    memset(s_value, 0, sizeof(s_value));
    s_sets = 0;
    s_busy = false;
    s_now = 1000;
}

static size_t run(const uint8_t *req, size_t n)
{
    return host_req_handle(&s_h, &IO, req, n, s_now, s_out);
}

#define BYTES(...) (const uint8_t[]){ __VA_ARGS__ }, sizeof((uint8_t[]){ __VA_ARGS__ })

static void expect_len(size_t len, const uint8_t *want, size_t n)
{
    assert(len == n);
    assert(memcmp(s_out, want, n) == 0);
}

static void test_hello(void)
{
    const uint8_t version[3] = { 1, 2, 3 };
    expect_len(host_req_hello(BYTES(USB, 1, 0x01), version, s_out),
               BYTES(USB, 1, 0x41, 0x00, 1, 2, 3));
    expect_len(host_req_hello(BYTES(USB, 1, 0x01, 9), version, s_out),
               BYTES(USB, 1, 0x41, 0x02));
    assert(host_req_hello(BYTES(USB, 1, 0x10, 0, 0), version, s_out) == 0);
    assert(host_req_hello(BYTES(USB, 1), version, s_out) == 0);
    expect_len(host_req_caps(USB, s_out), BYTES(USB, 0, 0x01, 0x24, 0x00));
}

static void test_get_set(void)
{
    reset();
    /* spec: PARAM_SET page 0 id 1 = 100, seq 4, and its reply */
    expect_len(run(BYTES(USB, 4, 0x11, 0x00, 0x01, 0x64, 0x40)),
               BYTES(USB, 4, 0x51, 0x00, 0x00, 0x01, 0x64, 0x40));
    assert(s_value[0][1] == 100);
    expect_len(run(BYTES(USB, 5, 0x10, 0x00, 0x01)),
               BYTES(USB, 5, 0x50, 0x00, 0x00, 0x01, 0x64, 0x40));
}

static void test_clamps(void)
{
    reset();
    /* -8192 and 8191 on octave, -2..2 */
    run(BYTES(USB, 1, 0x11, 0, MD7_SOUND_OCTAVE, 0x00, 0x00));
    assert(s_value[0][MD7_SOUND_OCTAVE] == -2);
    run(BYTES(USB, 2, 0x11, 0, MD7_SOUND_OCTAVE, 0x7F, 0x7F));
    assert(s_value[0][MD7_SOUND_OCTAVE] == 2);
    assert(s_out[6] == 0x02 && s_out[7] == 0x40);      /* the value applied */
}

static void test_errors(void)
{
    reset();
    expect_len(run(BYTES(USB, 1, 0x10, 9, 0)), BYTES(USB, 1, 0x50, 0x07));
    expect_len(run(BYTES(USB, 2, 0x10, 0, MD7_SOUND_COUNT)), BYTES(USB, 2, 0x50, 0x07));
    expect_len(run(BYTES(USB, 3, 0x10, 1, MD7_SETTING_COUNT)), BYTES(USB, 3, 0x50, 0x07));
    expect_len(run(BYTES(USB, 4, 0x10, 0)), BYTES(USB, 4, 0x50, 0x02));
    expect_len(run(BYTES(USB, 5, 0x11, 0, 0, 1)), BYTES(USB, 5, 0x51, 0x02));
    expect_len(run(BYTES(USB, 6, 0x12, 0, 0, 0)), BYTES(USB, 6, 0x52, 0x02));
    expect_len(run(BYTES(USB, 7, 0x18, 1)), BYTES(USB, 7, 0x58, 0x01));
    assert(run(BYTES(USB, 0, 0x10, 0, 0)) == 0);        /* a notice */
    assert(run(BYTES(USB, 1, 0x50, 0, 0)) == 0);        /* a reply */
    assert(run(BYTES(2, 1, 0x10, 0, 0)) == 0);          /* no such source */
    assert(run(BYTES(USB, 1, 0x10, 0x80, 0)) == 0);     /* not 7-bit */
    assert(run(BYTES(USB, 1)) == 0);
    assert(host_req_handle(&s_h, &IO, NULL, 0, 0, s_out) == 0);
    static uint8_t big[HOST_RSP_MAX + 1];
    assert(run(big, sizeof(big)) == 0);
    assert(s_sets == 0);
}

static void test_busy_is_not_remembered(void)
{
    reset();
    s_busy = true;
    expect_len(run(BYTES(USB, 1, 0x11, 0, 1, 5, 0x40)), BYTES(USB, 1, 0x51, 0x04));
    s_busy = false;
    run(BYTES(USB, 1, 0x11, 0, 1, 5, 0x40));
    assert(s_sets == 1 && s_out[3] == 0);
}

static void test_repeat(void)
{
    reset();
    run(BYTES(USB, 1, 0x11, 0, 1, 5, 0x40));
    s_value[0][1] = 70;                              /* turned on the device */
    s_now += 300;
    expect_len(run(BYTES(USB, 1, 0x11, 0, 1, 5, 0x40)),
               BYTES(USB, 1, 0x51, 0, 0, 1, 5, 0x40));
    assert(s_sets == 1 && s_value[0][1] == 70);      /* not applied twice */

    /* another host's copy of the same bytes is its own request */
    run(BYTES(BLE, 1, 0x11, 0, 1, 5, 0x40));
    assert(s_sets == 2);

    /* anything else in between ends it */
    run(BYTES(USB, 2, 0x10, 0, 1));
    run(BYTES(USB, 1, 0x11, 0, 1, 5, 0x40));
    assert(s_sets == 3);

    /* and so does time: a new editor session starts its seq again */
    s_now += HOST_REPEAT_MS;
    run(BYTES(USB, 1, 0x11, 0, 1, 5, 0x40));
    assert(s_sets == 4);
}

static void test_dump(void)
{
    reset();
    s_value[0][MD7_SOUND_OCTAVE] = -1;
    size_t n = run(BYTES(USB, 1, 0x12, 0, 0));
    assert(n == 6 + 3 * MD7_SOUND_COUNT + 1);
    assert(s_out[3] == 0 && s_out[4] == 0 && s_out[5] == MD7_SOUND_COUNT);
    const uint8_t *e = s_out + 6 + 3 * MD7_SOUND_OCTAVE;
    assert(e[0] == MD7_SOUND_OCTAVE && e[1] == 0x7F && e[2] == 0x3F);
    assert(s_out[n - 1] == MD7_HOST_DUMP_DONE);

    n = run(BYTES(USB, 2, 0x12, 1, 2));
    assert(s_out[5] == MD7_SETTING_COUNT - 2 && s_out[6] == 2);
    assert(s_out[n - 1] == MD7_HOST_DUMP_DONE);
}

static void test_notices(void)
{
    reset();
    s_value[0][1] = 3;
    assert(host_req_notice(&s_h, &IO, s_out) == 0);  /* nobody has asked */
    run(BYTES(BLE, 1, 0x10, 0, 0));
    assert(!s_h.listening);                          /* notices are USB's */
    run(BYTES(USB, 1, 0x10, 0, 0));
    assert(host_req_notice(&s_h, &IO, s_out) == 0);  /* nothing new */

    /* spec: PARAM_CHANGED page 0 id 13 = -1 */
    s_value[0][13] = -1;
    expect_len(host_req_notice(&s_h, &IO, s_out),
               BYTES(USB, 0, 0x70, 0, 13, 0x7F, 0x3F));
    assert(host_req_notice(&s_h, &IO, s_out) == 0);

    /* not echoed to the host that set it, but told of another's set */
    run(BYTES(USB, 2, 0x11, 0, 1, 9, 0x40));
    assert(host_req_notice(&s_h, &IO, s_out) == 0);
    run(BYTES(BLE, 2, 0x11, 1, 2, 9, 0x40));
    expect_len(host_req_notice(&s_h, &IO, s_out),
               BYTES(USB, 0, 0x70, 1, 2, 9, 0x40));

    /* a value that keeps moving doesn't starve the others */
    s_value[0][0] = 1;
    s_value[0][5] = 1;
    s_h.next = 0;
    host_req_notice(&s_h, &IO, s_out);
    assert(s_out[4] == 0);
    s_value[0][0] = 2;
    host_req_notice(&s_h, &IO, s_out);
    assert(s_out[4] == 5);
}

static void test_midi_and_volume_pages(void)
{
    reset();
    /* channel 1..16 is clamped, and the reply carries the value applied */
    run(BYTES(USB, 1, 0x11, MD7_PAGE_MIDI, MD7_MIDI_CHANNEL, 0x00, 0x00));
    assert(s_value[MD7_PAGE_MIDI][MD7_MIDI_CHANNEL] == 1);
    run(BYTES(USB, 2, 0x11, MD7_PAGE_MIDI, MD7_MIDI_CHANNEL, 0x7F, 0x7F));
    assert(s_value[MD7_PAGE_MIDI][MD7_MIDI_CHANNEL] == 16);
    assert(s_out[3] == 0 && s_out[4] == MD7_PAGE_MIDI && s_out[5] == MD7_MIDI_CHANNEL);
    assert(s_out[6] == 16 + 8192 % 128 && s_out[7] == 8192 / 128 + 0);

    /* feel and feature stop at 4, USB MIDI at 1; volumes at 100 */
    run(BYTES(USB, 3, 0x11, MD7_PAGE_MIDI, MD7_MIDI_M1_FEEL, 0x7F, 0x7F));
    assert(s_value[MD7_PAGE_MIDI][MD7_MIDI_M1_FEEL] == 4);
    run(BYTES(USB, 4, 0x11, MD7_PAGE_MIDI, MD7_MIDI_USB, 0x7F, 0x7F));
    assert(s_value[MD7_PAGE_MIDI][MD7_MIDI_USB] == 1);
    run(BYTES(USB, 5, 0x11, MD7_PAGE_VOLUMES, MD7_VOLUME_HEADPHONE, 0x7F, 0x7F));
    assert(s_value[MD7_PAGE_VOLUMES][MD7_VOLUME_HEADPHONE] == 100);
    run(BYTES(USB, 6, 0x11, MD7_PAGE_VOLUMES, MD7_VOLUME_SPEAKER, 0x00, 0x00));
    assert(s_value[MD7_PAGE_VOLUMES][MD7_VOLUME_SPEAKER] == 0);

    /* nothing past the last id of either page, nor a fifth page */
    expect_len(run(BYTES(USB, 7, 0x10, MD7_PAGE_MIDI, MD7_MIDI_COUNT)),
               BYTES(USB, 7, 0x50, 0x07));
    expect_len(run(BYTES(USB, 8, 0x10, MD7_PAGE_VOLUMES, MD7_VOLUME_COUNT)),
               BYTES(USB, 8, 0x50, 0x07));
    expect_len(run(BYTES(USB, 9, 0x10, 4, 0)), BYTES(USB, 9, 0x50, 0x07));

    /* each page dumps whole */
    size_t n = run(BYTES(USB, 10, 0x12, MD7_PAGE_MIDI, 0));
    assert(s_out[5] == MD7_MIDI_COUNT && s_out[n - 1] == MD7_HOST_DUMP_DONE);
    n = run(BYTES(USB, 11, 0x12, MD7_PAGE_VOLUMES, 1));
    assert(s_out[5] == MD7_VOLUME_COUNT - 1 && s_out[n - 1] == MD7_HOST_DUMP_DONE);

    /* a change on the unit reaches the host with the right page and id */
    reset();
    run(BYTES(USB, 1, 0x10, 0, 0));
    s_value[MD7_PAGE_VOLUMES][MD7_VOLUME_USB] = 40;
    expect_len(host_req_notice(&s_h, &IO, s_out),
               BYTES(USB, 0, 0x70, MD7_PAGE_VOLUMES, MD7_VOLUME_USB, 40 + 8192 % 128, 8192 / 128));
    s_value[MD7_PAGE_MIDI][MD7_MIDI_M0_FEATURE] = 2;
    host_req_notice(&s_h, &IO, s_out);
    assert(s_out[3] == MD7_PAGE_MIDI && s_out[4] == MD7_MIDI_M0_FEATURE);
    assert(host_req_notice(&s_h, &IO, s_out) == 0);
}

int main(void)
{
    test_hello();
    test_get_set();
    test_clamps();
    test_errors();
    test_busy_is_not_remembered();
    test_repeat();
    test_dump();
    test_notices();
    test_midi_and_volume_pages();
    printf("host_req: OK\n");
    return 0;
}
