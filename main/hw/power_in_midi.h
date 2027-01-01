/*
 * power_in_midi.h — USB MIDI on the Power In port.
 *
 * The chip has one internal USB PHY. MIDI takes it from the serial console,
 * and with it the way to update this board without its buttons.
 *
 * Settings → Developer → Debug Mode selects which one owns the port:
 *   OFF (default) — USB MIDI starts 10 s after every boot; the console has
 *                   the port during that window, and any input (a tool, the
 *                   web updater) keeps it for that boot.
 *   ON            — USB MIDI is held off, so the USB-Serial-JTAG console
 *                   (Board A's COM port) stays visible for VS Code and the
 *                   web updater.  Stored in NVS; survives resets and flashes.
 * power_in_midi_hold() gives the console back at any time: Settings →
 * Firmware does.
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

/* ── Developer → Debug Mode ─────────────────────
 * OFF (default): Power In runs the USB MIDI composite, so MIDI hosts and the
 * MD-7 editor see the device.  ON: USB MIDI stays off and the USB-Serial-JTAG
 * console (Board A's COM port) stays visible for VS Code and the web updater.
 * Stored in NVS; set_debug_mode() also applies it immediately. */
bool power_in_midi_debug_mode_enabled(void);
void power_in_midi_set_debug_mode(bool on);

/* ── Control console (CDC) ───────────────────────
 * The Power In MIDI composite also carries a CDC-ACM interface by default
 * (NVS key `md7_debug/usb_console`, absent = ON): serial tooling (logs,
 * screen capture, all console commands) and the editor's USB MIDI port
 * coexist on one cable.  This is also the channel the VS Code ESP Board
 * Toolbar uses to send `umd0` and release the Power In port for flashing
 * without Settings → Developer → Debug Mode.  "dbg0" turns the console off,
 * "dbg1" on; the flag is read each time USB MIDI starts. */
void power_in_midi_set_debug_console(bool on);
bool power_in_midi_debug_console_enabled(void);

/* True while the debug console is up and its host has the port open. */
bool power_in_midi_console_connected(void);

/* Send bytes to the debug console, waiting up to timeout_ms for the host to
 * take them.  A no-op unless the console is up and connected. */
void power_in_midi_console_write(const char *data, size_t len,
                                 uint32_t timeout_ms);

/* Read one byte typed on the debug console; false when nothing is waiting. */
bool power_in_midi_console_read(char *out);

/* Route ESP_LOG output to the debug console while USB MIDI runs.  The normal
 * console keeps its output unchanged.  Call once at boot, after the console
 * driver is set up. */
void power_in_midi_log_hook_init(void);
