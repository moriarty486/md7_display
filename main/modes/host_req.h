/*
 * host_req.h — requests from the SysEx editor that are about Board A's state
 * (CMD_HOST_REQ), answered with CMD_HOST_RSP.  The protocol is the sound
 * engine's doc/sysex_implementation.md; Board C strips and adds the SysEx
 * framing.  The values themselves live behind host_params_io_t.  No ESP-IDF
 * dependencies: see test/host.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "md7_protocol.h"

/* Longest CMD_HOST_RSP data: source + one frame's body. */
#define HOST_RSP_MAX        (1 + MD7_HOST_BODY_MAX)
/* Longest request worth remembering: source + seq + cmd + PARAM_SET. */
#define HOST_REQ_SET_LEN    7
#define HOST_PARAM_COUNT    (MD7_SOUND_COUNT + MD7_SETTING_COUNT + MD7_MIDI_COUNT + \
                             MD7_VOLUME_COUNT + MD7_LOOPER_COUNT)
/* A host resends within 1 s; after this the same bytes are a new request. */
#define HOST_REPEAT_MS      5000

typedef enum { HOST_MODE_OK, HOST_MODE_BUSY, HOST_MODE_UNKNOWN } host_mode_t;

typedef struct {
    void *ctx;
    /* The value of a parameter that exists. */
    int16_t (*get)(void *ctx, uint8_t page, uint8_t id);
    /* Apply an in-range value.  False = can't just now (NAK busy). */
    bool (*set)(void *ctx, uint8_t page, uint8_t id, int16_t value);
    /* Switch to a mode once the reply has gone. */
    host_mode_t (*set_mode)(void *ctx, uint8_t mode);
} host_params_io_t;

typedef struct {
    struct {
        uint8_t  req[HOST_REQ_SET_LEN];
        uint8_t  rsp[9];
        uint8_t  rsp_len;              /* 0 = nothing remembered */
        uint32_t at_ms;
    } last[MIDI_IN_SRC_COUNT];         /* per source */
    int16_t heard[HOST_PARAM_COUNT];   /* what the wired host knows */
    bool    listening;                 /* a USB host has asked about values */
    uint8_t next;                      /* where the next notice search starts */
} host_req_t;

/** Board C's own HELLO (source + seq + cmd).  Writes the reply into out and
 *  returns its length; 0 = not a HELLO. */
size_t host_req_hello(const uint8_t *data, size_t n, const uint8_t version[3],
                      uint8_t *out);

/** The capability bits to send Board C ahead of the HELLO reply. */
size_t host_req_caps(uint8_t source, uint8_t *out);

/* host_req_screen's verdicts besides the flags to apply (0-3). */
#define HOST_SCREEN_NOT_OURS  (-1)     /* not a SCREEN_SUBSCRIBE */
#define HOST_SCREEN_REFUSED   (-2)     /* answered with an error; change nothing */

/**
 * SCREEN_SUBSCRIBE in CMD_HOST_REQ data (source + seq + cmd + flags), which
 * comes from the host and is untrusted.  Returns the MD7_SCREEN_* flags to
 * apply, or a HOST_SCREEN_* verdict, and writes any reply into out (*out_len,
 * 0 = none).  Board C's own "the host has gone" (seq 0, flags 0) returns 0
 * and wants no reply.  Only a USB host can subscribe: notices go there.
 */
int host_req_screen(const uint8_t *data, size_t n, uint8_t *out,
                    size_t *out_len);

/** Handles any other CMD_HOST_REQ data (source + <seq> <cmd> <payload…>),
 *  which comes from the host and is untrusted.  Writes the CMD_HOST_RSP data
 *  into out (at least HOST_RSP_MAX bytes) and returns its length, 0 = no
 *  reply.  A repeat of the last PARAM_SET is answered without acting again. */
size_t host_req_handle(host_req_t *h, const host_params_io_t *io,
                       const uint8_t *data, size_t n, uint32_t now_ms,
                       uint8_t *out);

/** CMD_HOST_RSP data for the next value the USB host doesn't know about, and
 *  marks it known.  0 = nothing to say. */
size_t host_req_notice(host_req_t *h, const host_params_io_t *io, uint8_t *out);
