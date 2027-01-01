/*
 * looper_swing.h — how late the Drum Looper's off-beat 16ths play
 *
 * Pure rules, no ESP-IDF: see test/host.
 *
 * Swing is the share of each pair of 16ths that the first one takes, in
 * percent: 50 is straight, 67 is triplets.
 */
#pragma once

#include <stdint.h>

#define LOOPER_SWING_MIN 50
#define LOOPER_SWING_MAX 75

/** The disc plays a step by reaching it, so a late push leaves less time for
 *  the next one. Swing gives way at fast tempos to leave at least this. */
#define LOOPER_SWING_MIN_GAP_US 50000u

/** The next even percentage up or down, within the range: the app reads the
 *  disc every 10 ms, and one percent is less than half of that. */
static inline uint8_t looper_swing_nudge(uint8_t pct, int dir)
{
    int v = dir > 0 ? (pct / 2 + 1) * 2 : (pct - 1) / 2 * 2;
    if (v < LOOPER_SWING_MIN) v = LOOPER_SWING_MIN;
    if (v > LOOPER_SWING_MAX) v = LOOPER_SWING_MAX;
    return (uint8_t)v;
}

/** The step the disc moves to on this pulse. `waiting` is how many earlier
 *  pulses it has not answered: one means it is still travelling, so its step
 *  is one behind; more means a hand is holding it where it is. */
static inline uint8_t looper_swing_next_step(uint8_t cur, uint8_t waiting,
                                             uint8_t steps)
{
    return (uint8_t)((cur + (waiting == 1 ? 2 : 1)) % steps);
}

/** How long to hold back the push to `step`, in microseconds. Only the second
 *  16th of each pair waits. A step is a 16th, 15 s / BPM. */
static inline uint32_t looper_swing_delay_us(uint8_t step, uint16_t bpm,
                                             uint8_t pct)
{
    if ((step & 1) == 0 || bpm == 0 || pct <= LOOPER_SWING_MIN) return 0;
    if (pct > LOOPER_SWING_MAX) pct = LOOPER_SWING_MAX;
    uint32_t step_us = 15000000u / bpm;
    if (step_us <= LOOPER_SWING_MIN_GAP_US) return 0;
    uint32_t late = step_us * (2u * pct - 100u) / 100u;
    uint32_t room = step_us - LOOPER_SWING_MIN_GAP_US;
    return late < room ? late : room;
}
