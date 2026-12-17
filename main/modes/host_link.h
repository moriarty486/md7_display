/*
 * host_link.h — Board A's side of the editor connection: answers
 * CMD_HOST_REQ, sends notices, and during a card sync shows "Syncing..."
 * and then reloads everything that came off the card.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** CMD_HOST_REQ data, on the Board C receive task.  HELLO and
 *  SCREEN_SUBSCRIBE are answered at once; the rest waits for the UI poll
 *  task (host_params). */
void host_link_request(const uint8_t *data, size_t n);

/** True while the editor holds the card. */
bool host_link_syncing(void);

/** CMD_HOST_SYNC state (MD7_SYNC_*), on the Board C receive task. */
void host_link_sync_rx(uint8_t state);

/** Send a notice (cmd 0x70-0x7F, 7-bit payload) to the editor. */
void host_link_notice(uint8_t cmd, const uint8_t *payload, size_t n);

/** Call on every pass of the UI poll task: shows or hides the overlay and
 *  reloads after a sync.  True while a sync runs: leave the card alone. */
bool host_link_poll(void);

/**
 * Keys cancel a sync and are otherwise dead while one runs.  Call with
 * whether any button is down; true = ignore the buttons and discs.
 */
bool host_link_swallow(bool any_pressed);

/** The same for one piano key edge; true = ignore it. */
bool host_link_swallow_key(uint8_t note, bool on);
