/*
 * host_req.c — see host_req.h.
 */
#include "modes/host_req.h"

#include <string.h>

#define CMD_HELLO        0x01
#define REPLY            0x40
#define STATUS_OK        0x00
#define ERR_UNKNOWN_CMD  0x01
#define ERR_BAD_FORMAT   0x02
#define ERR_BUSY         0x04
#define ERR_NOT_FOUND    0x07
#define ERR_NOT_SUPPORTED 0x0B
/* On a cable, Data or Power In: gets notices and may have the screen. */
#define WIRED(source)    ((source) != MIDI_IN_SRC_BLE)

/* Entries one PARAM_DUMP reply holds: the body is seq, cmd, status, page,
 * count, count × (id, s14), next. */
#define DUMP_MAX         ((MD7_HOST_BODY_MAX - 6) / 3)

typedef struct { int16_t min, max; } range_t;

static const range_t SOUND[MD7_SOUND_COUNT] = {
    [MD7_SOUND_BEND]        = { -127, 127 },
    [MD7_SOUND_MOD]         = { 0, 127 },
    [MD7_SOUND_CUTOFF]      = { 0, 127 },
    [MD7_SOUND_RESONANCE]   = { 0, 127 },
    [MD7_SOUND_FILTER_ENV]  = { 0, 127 },
    [MD7_SOUND_KEY_TRACK]   = { 0, 127 },
    [MD7_SOUND_FILTER_TYPE] = { 0, 3 },
    [MD7_SOUND_VIBRATO]     = { 0, 127 },
    [MD7_SOUND_ATTACK]      = { 0, 127 },
    [MD7_SOUND_DECAY]       = { 0, 127 },
    [MD7_SOUND_SUSTAIN]     = { 0, 127 },
    [MD7_SOUND_RELEASE]     = { 0, 127 },
    [MD7_SOUND_PATCH]       = { 0, 359 },
    [MD7_SOUND_OCTAVE]      = { -2, 2 },
    [MD7_SOUND_ARP_BPM]     = { 40, 240 },
};

static const range_t SETTINGS[MD7_SETTING_COUNT] = {
    [MD7_SETTING_USB_AUDIO]      = { 0, 1 },
    [MD7_SETTING_DUAL_OUT]       = { 0, 1 },
    [MD7_SETTING_LED_BRIGHTNESS] = { 0, 100 },
    [MD7_SETTING_MIC_GAIN]       = { 0, 100 },
};

static const range_t MIDI[MD7_MIDI_COUNT] = {
    [MD7_MIDI_BLUETOOTH]  = { 0, 1 },
    [MD7_MIDI_USB]        = { 0, 1 },
    [MD7_MIDI_CHANNEL]    = { 1, 16 },
    [MD7_MIDI_M0_FEEL]    = { 0, 4 },
    [MD7_MIDI_M0_FEATURE] = { 0, 4 },
    [MD7_MIDI_M1_FEEL]    = { 0, 4 },
    [MD7_MIDI_M1_FEATURE] = { 0, 4 },
};

static const range_t VOLUMES[MD7_VOLUME_COUNT] = {
    [MD7_VOLUME_SPEAKER]   = { 0, 100 },
    [MD7_VOLUME_HEADPHONE] = { 0, 100 },
    [MD7_VOLUME_USB]       = { 0, 100 },
};

/* n ids from first, one per step or voice, with one range. */
#define RUN(first, n) [(first) ... (first) + (n) - 1]
static const range_t LOOPER[MD7_LOOPER_COUNT] = {
    RUN(MD7_LOOPER_STEP, MD7_LOOPER_STEPS)    = { 0, 127 },
    [MD7_LOOPER_PLAYING]                      = { 0, 1 },
    [MD7_LOOPER_BPM]                          = { 60, 400 },
    RUN(MD7_LOOPER_SOUND, MD7_LOOPER_VOICES)  = { 0, 359 },
    RUN(MD7_LOOPER_VOLUME, MD7_LOOPER_VOICES) = { 0, 127 },
    RUN(MD7_LOOPER_PAN, MD7_LOOPER_VOICES)    = { 0, 127 },
    RUN(MD7_LOOPER_PITCH, MD7_LOOPER_VOICES)  = { -12, 12 },
    [MD7_LOOPER_SWING]                        = { 50, 75 },
};

/* first is the page's place in `heard`: the counts before it. */
static const struct { const range_t *params; uint8_t count, first; } PAGES[] = {
    [MD7_PAGE_SOUND]    = { SOUND, MD7_SOUND_COUNT, 0 },
    [MD7_PAGE_SETTINGS] = { SETTINGS, MD7_SETTING_COUNT, MD7_SOUND_COUNT },
    [MD7_PAGE_MIDI]     = { MIDI, MD7_MIDI_COUNT,
                            MD7_SOUND_COUNT + MD7_SETTING_COUNT },
    [MD7_PAGE_VOLUMES]  = { VOLUMES, MD7_VOLUME_COUNT,
                            MD7_SOUND_COUNT + MD7_SETTING_COUNT + MD7_MIDI_COUNT },
    [MD7_PAGE_LOOPER]   = { LOOPER, MD7_LOOPER_COUNT,
                            HOST_PARAM_COUNT - MD7_LOOPER_COUNT },
};
#define PAGE_COUNT (sizeof(PAGES) / sizeof(PAGES[0]))

static void put_s14(uint8_t *out, int16_t v)
{
    uint16_t u = (uint16_t)(v + 8192);
    out[0] = u & 0x7F;
    out[1] = (u >> 7) & 0x7F;
}

/* The page and id of a flat index into `heard`. */
static void address(uint8_t i, uint8_t *page, uint8_t *id)
{
    uint8_t p = 0;
    while (p + 1 < PAGE_COUNT && i >= PAGES[p + 1].first) p++;
    *page = p;
    *id = (uint8_t)(i - PAGES[p].first);
}

static void listen(host_req_t *h, const host_params_io_t *io)
{
    if (h->listening) return;
    h->listening = true;
    for (uint8_t i = 0; i < HOST_PARAM_COUNT; i++) {
        uint8_t page, id;
        address(i, &page, &id);
        h->heard[i] = io->get(io->ctx, page, id);
    }
}

size_t host_req_hello(const uint8_t *data, size_t n, const uint8_t version[3],
                      uint8_t *out)
{
    if (!data || n < 3 || data[2] != CMD_HELLO || data[1] == 0) return 0;
    out[0] = data[0];
    out[1] = data[1];
    out[2] = CMD_HELLO + REPLY;
    if (n != 3) {
        out[3] = ERR_BAD_FORMAT;
        return 4;
    }
    out[3] = STATUS_OK;
    for (int i = 0; i < 3; i++) out[4 + i] = version[i] & 0x7F;
    return 7;
}

size_t host_req_caps(uint8_t source, uint8_t *out)
{
    out[0] = source;
    out[1] = 0;                       /* not a reply */
    out[2] = MD7_HOST_CAPS;
    out[3] = MD7_HOST_CAP_PARAMS | MD7_HOST_CAP_SCREEN_STATE |
             MD7_HOST_CAP_SCREEN_TILES | MD7_HOST_CAP_PAGES_2_3;
    out[4] = 0;
    return 5;
}

int host_req_screen(const uint8_t *data, size_t n, uint8_t *out,
                    size_t *out_len)
{
    *out_len = 0;
    if (!data || n < 3 || data[2] != MD7_HOST_SCREEN_SUBSCRIBE) {
        return HOST_SCREEN_NOT_OURS;
    }
    for (size_t i = 0; i < n; i++) {
        if (data[i] & 0x80) return HOST_SCREEN_REFUSED;   /* not from Board C */
    }
    uint8_t source = data[0], seq = data[1];
    if (source >= MIDI_IN_SRC_COUNT) return HOST_SCREEN_REFUSED;
    if (seq == 0) {                    /* Board C: the USB host went quiet */
        return (n == 4 && data[3] == 0) ? 0 : HOST_SCREEN_REFUSED;
    }
    out[0] = source;
    out[1] = seq;
    out[2] = (uint8_t)(MD7_HOST_SCREEN_SUBSCRIBE + REPLY);
    *out_len = 4;
    const uint8_t all = MD7_SCREEN_STATE | MD7_SCREEN_TILES | MD7_SCREEN_DRAW;
    if (n != 4 || (data[3] & ~all)) {
        out[3] = ERR_BAD_FORMAT;
        return HOST_SCREEN_REFUSED;
    }
    if (!WIRED(source)) {
        out[3] = ERR_NOT_SUPPORTED;
        return HOST_SCREEN_REFUSED;
    }
    out[3] = STATUS_OK;
    return data[3];
}

/* Writes the reply after source, seq and cmd; returns its whole length. */
static size_t answer(host_req_t *h, const host_params_io_t *io,
                     const uint8_t *data, size_t n, uint8_t *out)
{
    uint8_t source = data[0], cmd = data[2];
    const uint8_t *p = data + 3;
    size_t len = n - 3;

    if (cmd == MD7_HOST_MODE_SET) {
        if (len != 1) {
            out[3] = ERR_BAD_FORMAT;
            return 4;
        }
        host_mode_t did = io->set_mode(io->ctx, p[0]);
        out[3] = did == HOST_MODE_OK     ? STATUS_OK
                 : did == HOST_MODE_BUSY ? ERR_BUSY : ERR_NOT_FOUND;
        out[4] = p[0];
        return did == HOST_MODE_OK ? 5 : 4;
    }
    size_t want = cmd == MD7_HOST_PARAM_SET ? 4 : 2;

    if (cmd != MD7_HOST_PARAM_GET && cmd != MD7_HOST_PARAM_SET &&
        cmd != MD7_HOST_PARAM_DUMP) {
        out[3] = ERR_UNKNOWN_CMD;
        return 4;
    }
    if (len != want) {
        out[3] = ERR_BAD_FORMAT;
        return 4;
    }
    uint8_t page = p[0], id = p[1];
    if (page >= PAGE_COUNT || id >= PAGES[page].count) {
        out[3] = ERR_NOT_FOUND;
        return 4;
    }
    if (WIRED(source)) listen(h, io);
    out[3] = STATUS_OK;
    out[4] = page;

    if (cmd == MD7_HOST_PARAM_DUMP) {
        uint8_t count = 0;
        size_t at = 6;
        while (id < PAGES[page].count && count < DUMP_MAX) {
            out[at] = id;
            put_s14(out + at + 1, io->get(io->ctx, page, id));
            at += 3;
            count++;
            id++;
        }
        out[5] = count;
        out[at++] = id < PAGES[page].count ? id : MD7_HOST_DUMP_DONE;
        return at;
    }

    int16_t value;
    if (cmd == MD7_HOST_PARAM_SET) {
        int32_t v = (int32_t)(p[2] | (p[3] << 7)) - 8192;
        range_t r = PAGES[page].params[id];
        if (v < r.min) v = r.min;
        if (v > r.max) v = r.max;
        if (!io->set(io->ctx, page, id, (int16_t)v)) {
            out[3] = ERR_BUSY;
            return 4;
        }
        value = io->get(io->ctx, page, id);
        if (WIRED(source)) {      /* not echoed to the host that set it */
            h->heard[PAGES[page].first + id] = value;
        }
    } else {
        value = io->get(io->ctx, page, id);
    }
    out[5] = id;
    put_s14(out + 6, value);
    return 8;
}

size_t host_req_handle(host_req_t *h, const host_params_io_t *io,
                       const uint8_t *data, size_t n, uint32_t now_ms,
                       uint8_t *out)
{
    if (!data || n < 3 || n > HOST_RSP_MAX) return 0;   /* source, seq, cmd */
    for (size_t i = 0; i < n; i++) {
        if (data[i] & 0x80) return 0;           /* Board C never sends this */
    }
    uint8_t source = data[0], seq = data[1], cmd = data[2];
    if (source >= MIDI_IN_SRC_COUNT || seq == 0 || cmd >= REPLY) return 0;

    /* The repeat rule (spec §2).  Only PARAM_SET acts, so only it is
     * remembered; anything else from this host ends the chance of a resend. */
    if (n == HOST_REQ_SET_LEN && h->last[source].rsp_len &&
        memcmp(h->last[source].req, data, n) == 0 &&
        now_ms - h->last[source].at_ms < HOST_REPEAT_MS) {
        memcpy(out, h->last[source].rsp, h->last[source].rsp_len);
        return h->last[source].rsp_len;
    }
    h->last[source].rsp_len = 0;

    out[0] = source;
    out[1] = seq;
    out[2] = (uint8_t)(cmd + REPLY);
    size_t len = answer(h, io, data, n, out);

    /* NAK busy is not remembered: a resend is handled afresh. */
    if (cmd == MD7_HOST_PARAM_SET && n == HOST_REQ_SET_LEN &&
        out[3] == STATUS_OK) {
        memcpy(h->last[source].req, data, n);
        memcpy(h->last[source].rsp, out, len);
        h->last[source].rsp_len = (uint8_t)len;
        h->last[source].at_ms = now_ms;
    }
    return len;
}

size_t host_req_notice(host_req_t *h, const host_params_io_t *io, uint8_t *out)
{
    if (!h->listening) return 0;
    for (uint8_t k = 0; k < HOST_PARAM_COUNT; k++) {
        uint8_t i = (uint8_t)((h->next + k) % HOST_PARAM_COUNT);
        uint8_t page, id;
        address(i, &page, &id);
        int16_t v = io->get(io->ctx, page, id);
        if (v == h->heard[i]) continue;
        h->heard[i] = v;
        h->next = (uint8_t)((i + 1) % HOST_PARAM_COUNT);  /* take turns */
        out[0] = MIDI_IN_SRC_USB;   /* Board C picks the host */
        out[1] = 0;
        out[2] = MD7_HOST_PARAM_CHANGED;
        out[3] = page;
        out[4] = id;
        put_s14(out + 5, v);
        return 7;
    }
    return 0;
}
