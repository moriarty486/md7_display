/*
 * host_req.h — requests from the SysEx editor that are about Board A's state
 * (CMD_HOST_REQ), answered with CMD_HOST_RSP.  The protocol is the sound
 * engine's doc/sysex_implementation.md; Board C strips and adds the SysEx
 * framing.  No ESP-IDF dependencies.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

/** Handles CMD_HOST_REQ data (source + <seq> <cmd> <payload…>), which comes
 *  from the host and is untrusted.  Writes the CMD_HOST_RSP data into out
 *  (at least HOST_RSP_MAX bytes) and returns its length, 0 = no reply. */
#define HOST_RSP_MAX 7
size_t host_req_handle(const uint8_t *data, size_t n, const uint8_t version[3],
                       uint8_t *out);
