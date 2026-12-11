/*
 * midi_echo.h — telling a MIDI host what Free Play is set to
 *
 * Remembers what the host last heard and hands out, one at a time, whatever
 * differs now.  CC119 forgets it all, so everything is sent again.  Pure, no
 * ESP-IDF: see test/host.  Phase 2 of doc/midi_implementation.md in the
 * sound engine repo.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "midi_in_map.h"

#ifdef __cplusplus
extern "C" {
#endif

/** The patch and the sound parameters, in MIDI_CC_PARAMS order. */
typedef struct {
    int16_t patch;                          /* 0..359                  */
    int16_t value[MIDI_CC_PARAM_COUNT];     /* 0..127                  */
} midi_state_t;

/** One thing to tell the host. */
typedef struct {
    bool     is_patch;
    uint16_t patch;        /* when is_patch                            */
    uint8_t  cc;           /* otherwise: Control Change number ...     */
    uint8_t  value;        /* ... and its value                        */
} midi_report_t;

/** Forget what the host has heard: everything gets reported again. */
void midi_echo_forget(midi_state_t *heard);

/** The next difference between `heard` and `now`, patch first.  Marks it
 *  heard.  False when there is nothing left to say. */
bool midi_echo_next(midi_state_t *heard, const midi_state_t *now,
                    midi_report_t *out);

#ifdef __cplusplus
}
#endif
