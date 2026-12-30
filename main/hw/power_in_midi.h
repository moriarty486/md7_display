/*
 * power_in_midi.h — USB MIDI on the Power In port.
 *
 * The chip has one internal USB PHY. MIDI takes it from the serial console,
 * and with it the way to update this board without its buttons.
 *
 * So MIDI starts by itself only after a power-on, once the console has been
 * open for 10 s and nothing was typed. After a crash, a restart by software or
 * a flash the console stays until the next power-on. power_in_midi_hold()
 * gives the console back at any time: Settings -> Firmware does.
 *
 * The editor's SysEx and all channel messages go to Board C, which sends its
 * own back (CMD_RELAY_TO_C, CMD_RELAY_TO_A). MIDI Clock does not cross.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* true: MIDI off, the serial console is back within about 1 s, and stays.
 * false: MIDI may run again, and starts now. From any task; never waits. */
void power_in_midi_hold(bool hold);

/* Starts and stops MIDI as needed. Only the console's task calls it, every
 * 50 ms or so. True while MIDI has the port: the console cannot be read then.
 * `console_used` keeps MIDI from starting by itself. */
bool power_in_midi_poll(bool console_used);

/* MIDI is running and a computer has set it up. */
bool power_in_midi_connected(void);

/* CMD_RELAY_TO_A from Board C. Copied, never waits; call from the UART
 * receive task only. Ignored while MIDI is off. */
void power_in_midi_from_sound(const uint8_t *data, size_t len);
