/*
 * midi_in.h — MIDI received from a USB or Bluetooth host (CMD_MIDI_IN)
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Create the queue.  Call before the Board C receive task starts. */
void midi_in_init(void);

/** Queue one message (1..3 bytes).  Safe from the receive task. */
void midi_in_push(const uint8_t *msg, size_t len);

/** Act on queued messages.  Call from the app's poll task, which owns the
 *  Free Play state. */
void midi_in_poll(void);

#ifdef __cplusplus
}
#endif
