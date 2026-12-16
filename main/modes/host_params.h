/*
 * host_params.h — Board A's parameters for the SysEx editor.  Requests are
 * queued by the Board C receive task and applied on the UI poll task, through
 * the same functions the keys, discs and menus use.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

void host_params_init(void);

/** CMD_HOST_REQ data other than HELLO, on the Board C receive task. */
void host_params_push(const uint8_t *data, size_t n);

/** Call on every pass of the UI poll task. */
void host_params_poll(void);
