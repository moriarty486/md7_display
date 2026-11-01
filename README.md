| Supported Targets | ESP32 | ESP32-C2 | ESP32-C3 | ESP32-C5 | ESP32-C6 | ESP32-C61 | ESP32-H2 | ESP32-H21 | ESP32-H4 | ESP32-P4 | ESP32-S2 | ESP32-S3 | Linux |
| ----------------- | ----- | -------- | -------- | -------- | -------- | --------- | -------- | --------- | -------- | -------- | -------- | -------- | ----- |

# Hello World Example

## MD-7 Turntable

Turntable mode is a single-deck digital scratch instrument: one root-directory
WAV from Board C's SD card, one motorised platter. `AUX2` opens a single-column
file browser; M1 scrolls it, `AUX3` loads and plays the highlighted file and
`AUX2` backs out. Back on the platter page `AUX3` starts/stops the deck and
`AUX1` loads the next WAV (auto-playing when the deck was running).

M1 is the platter. While playing, Board B drives it through its velocity loop
at 33 1/3 RPM scaled by the pitch knob, and Board C's playback rate follows the
measured disc speed, so dragging, holding or back-spinning the disc scrubs the
audio. Turning it faster fast-forwards; holding it still freezes the stream;
reverse plays backwards. The platter's travel is also sent as a position servo
so forward and reverse retrace the same span of the file.

M0 is a ±50% pitch knob (101 absolute detents, centre detent = 0%). Turning it
changes the platter's target speed, and because the audio rate follows the disc
the pitch follows physically, like a pitch fader on a 33 1/3 RPM deck. The same
disc is a menu wheel in the other modes, so Turntable re-centres it to 0% when
it is entered; `E` re-centres it at any time. `C` mirrors `AUX3`, `C#` takes
the deck fully offline, and `D` / `D#` step through the WAV list.

Stopping the platter (AUX3 / `C`) only switches the motor off: the deck stays
live at rate 0, so the free disc can still be scratched by hand like a
turntable with its motor off.

## Mode menu (Fn)

Hold `Fn` to open the mode list. The overlay is **fully opaque** — a dark grey
(`0x1A1A1E`) menu rather than a translucent HUD — so the page underneath does
not show through, and a fully covered area also lets the renderer skip drawing
what is behind it. M0 walks the list (one detent per entry) and the selection
bar follows the disc's live angle, so it tracks the knob between detents instead
of hopping row by row. M1 is the volume knob for the highlighted mode, and
releasing `Fn` switches to it.

The bar and the needle are driven by an LVGL timer at **10 ms**. That is the
fastest an LVGL timer can fire on this port: its task sleeps in
`CONFIG_FREERTOS_HZ` ticks (1 tick = 10 ms), so a 16 ms request is really served
on 20 ms boundaries — roughly 50 updates/s. 10 ms gives ~94, which is the
ceiling the task's own tick allows.

The list is seven rows of Montserrat 22 starting at the top of the panel — the
old `M0 mode / M1 volume` hint line used to own that space, and dropping it is
what pays for the larger text. The font's line box (24 px) is taller than the
row pitch (20 px), so the rows overlap in their empty leading while the ink
still clears the neighbouring row.

The right-hand side is a **needle volume dial**, drawn with the same ring /
needle / hub idiom as the platter and the MIDI page's knobs. It uses the
**full 360° scale**: 0 % is 12 o'clock and 100 % is one turn clockwise at 356°,
because M1's 101 detents cover a whole turn — so the needle points exactly where
the disc points.

The ring is 116 px across — large enough to read as the main object on the
page — centred on x 321, the middle of the 214..428 area the mode list does not
use. One caption line sits under it: the output (`Speaker`, `Headphones` or
`USB-Audio`) with its percentage beside it, e.g. `Speaker 24%`. Both parts are
sized from their measured text widths, so the pair stays centred as the value
changes (`Speaker 0%` is narrower than `Speaker 100%`) and a long name like
`Headphones` stays on one line instead of wrapping. A mode with no volume shows
a single greyed `-`.

Because 100 % sits at 356° and 0 % at 0°/360°, the two ends are neighbours on
the disc but opposite ends of the needle's travel. The needle's target is
therefore unwrapped to whichever whole turn is nearest what is already drawn, so
crossing between them **advances** the few degrees through the join instead of
swinging a full turn. The per-tick step is capped, so a large volume change
sweeps round the dial in a visible arc rather than a blur.

**0 % and 100 % are hard ends**, enforced on **Board B** rather than by Board A.
Board A only sends the boundaries with `CMD_SET_MOTOR_LIMITS` (motor, lo, hi in
centidegrees; `lo == hi` disables) when the overlay opens and re-asserts them
once a second, so a Board B reboot recovers. Board B then owns the spring: when
the knob is pushed past either limit it replaces the detent torque with a
position spring (25 V/rad, damped, capped at 2.5 V) that drives the disc back
onto the limit, so the knob physically cannot be pushed above 100 % or below
0 %. That runs at 1 kHz on an unwrapped position — the only place the direction
past the shared 0°/360° seam is unambiguous — and is re-based whenever something
else moves the disc (a snap), so a commanded move is never mistaken for a push.

Two details make the ends read correctly rather than merely resist:

- Board B **reports the limited position**. A knob held against an end is
  reported at the limit, not at its overshoot, so a knob at 0 % can never be
  read as 100 % through the shared 0°/360° seam. The unwrapped position says
  which side it is on — a plain angle cannot (359° is either "just below 0" or
  "just above 356").
- The limits sit just past the first/last **detent centre** (101 detents put
  them at 0° and 356.4°), so the detent law can still settle on the end and the
  notch reads a clean 0 / 100 instead of a fraction short.

With the disc unable to cross either end and the position reported clamped,
Board A's side stays trivial: notch in, volume out.

Engaging needs the knob to be **turning into** the end, not merely sitting past
it: a commanded move (a mode change snapping the knob to its stored volume)
crosses the same sliver on its way — snapping 0 % → 100 % travels 0° → 356°,
i.e. *backwards* through it — and must not be mistaken for a push. That
suppression lasts until the disc has actually arrived, not for a fixed time.
Releasing is immediate as soon as the disc is back inside the usable arc, so a
hand sliding back up sees 0 %, 1 %, 2 %, 3 % again rather than being frozen at
the end. Nothing expires, so a shove that goes far past the end
still springs back rather than giving up and adopting the wrapped position. The
value is frozen throughout, so the volume can never be pushed above 100 % or
below 0 %. Once the disc has settled home for 250 ms the stop lets go and
normal tracking resumes — the settle window is what stops a finger that is still
pushing from handing the knob back mid-shove. The
needle takes the colour of the output it belongs to and eases toward each new
level, so a fast M1 sweep reads as one motion rather than a few steps. A mode
with no volume (e.g. MIDI / USB) parks the needle at zero and greys it.

The needle is driven by **M1's own disc angle**, not by the whole notches that
reach the volume handler, so it moves with the encoder rather than stepping once
per detent. An angle parked a fraction short of 360° is treated as 0 % —
otherwise the 0 % detent reads as 101 % and the needle swings past full volume.

Each row's text is centred in the 20 px selection bar: Montserrat 16 reports a
line box of 18, so the label sits one pixel inside the bar's border.

## MIDI / USB Out

Replaces the old single-deck Music Player. The page configures where the
instrument's notes go and what the two knobs do for a connected computer.

The page splits down the middle: the settings list on the left, the two knobs
as large dials (88 px circles with needles) on the right. Everything is text:

- `BT`, `USB` and `CH` show their state or number on the right of the row
  (`Off` / `On` / `Advertise` / `Linked`, `Off` / `No host` / `Ready`, `1`-`16`);
- the `Control` and `Feature` rows are plain labels — the value for each knob
  is the **text under its dial**: the knob's feel (`Detents 101`, `Clicks 24`,
  ...) on the first line, the PC action it drives (`Scroll Y`, `Pointer X`,
  ...) on the second;
- the dial of the knob whose rows are selected turns teal;
- inside that dial **only the line the selected row edits** is teal — the
  other one is greyed out, so it is obvious which of the two values the keys
  will change: `M0 Control` → the feel line, `M0 Feature` → the PC line. With
  no knob row selected (or on a transport row) both lines are plain text;
- a value is only teal while **its own row is selected** — otherwise it is
  ordinary text, so two `Off`s side by side no longer both look active.

The dials are 96 px circles (radius 48), centred in the right half with the
captions tucked 1 px under each circle.  The circle+caption block is centred
vertically too: on the 142 px panel its ink runs y 8..131, so the space above
the ring and below the last caption line match instead of pooling under the
text. The needles are animated by an LVGL
timer that runs inside the LVGL task, so a frame is never lost to a busy
renderer, and it is periodic at 10 ms because the port's task sleeps in
`CONFIG_FREERTOS_HZ` ticks — a 16 ms request would be served on 20 ms
boundaries and beat against the 50 Hz angle feed. Each tick eases toward the
latest sample (`NEEDLE_EASE`), so 50 Hz telemetry is presented at roughly
90 frames/s instead of stepping.

| Row | Shows |
| --- | --- |
| `BT` | Off / On / Advertise / Linked |
| `USB` | Off / No host / Ready |
| `CH` | number, 1-16 |
| `M0 Control` / `M1 Control` | under the dial, first line: Detents 101, Detents 9, Free spin, Spring return, Clicks 24 |
| `M0 Feature` / `M1 Feature` | under the dial, second line: Off, Scroll Y, Scroll X, Pointer X, MIDI CC7 |

Each needle is an `lv_line` fed a caller-owned point array (never a rotation
transform, which would allocate a draw layer per frame).

Only **one transport can be on at a time**: while Bluetooth is on, the `USB`
row is greyed out and refuses to switch on (and vice versa). Switching off is
always allowed, so the pair can never deadlock; a configuration saved by an
older build with both on is resolved to USB at load, matching what Board C
does (`midi_out` keeps USB and drops BLE if it is ever asked for both).

Both transport rows also grey out and read `--` whenever **Board C stops
reporting** — a reboot, a role change or an unplugged link. Board A asks for a
status frame every 250 ms; after 800 ms without one the state on screen is no
longer known, so the rows become uneditable rather than showing a value that
may already be wrong. They recover by themselves once C answers again, and
`midi_mode_poll()` then **adopts C's report as the truth** (C survives reboots
from its own NVS), so the page cannot drift from the hardware. A transport that
is enabled but not up yet reads `Starting`.

Toggling `USB` shows a grey `Loading` on that row instead of `--`: the role
change is not live — Board C has to restart into the new OTG role — so the row
stays `Loading` from the moment the switch is thrown until C reports the state
that was asked for, then settles on `Ready` / `No host` / `Off`. The wait is
capped at 15 s so a Board C that never returns cannot leave the page claiming
to be busy.

While the page is open the **WS2812 strip acts as a key guide**: only the four
keys that do something are lit — `C` / `C#` blue (row +/−), `D` / `D#` teal
(value -/+). Everything else is dark, so the mapping is readable on the
instrument rather than only on the screen.

`C` / `C#` **skip greyed rows**: a transport held by the other one, or both
transport rows while Board C is silent, are passed over instead of highlighted,
so the cursor never parks on a row that cannot be changed — and the page opens
on the first usable row for the same reason.

The knobs are what this page configures, so they are not its controls:
everything is driven from the keyboard and the AUX buttons.

| Input | Action |
| --- | --- |
| `C` / `AUX1` | row forward |
| `C#` / `AUX2` | row back |
| `D` | value back |
| `D#` / `AUX3` | value forward |

The knobs keep doing whatever the page configured for them while it is open, so
a mapping can be tried and felt without leaving it — the dials show their live
angle as you turn them.

Switching modes does not play anything: modes that send notes one at a time
detach the key bitmask, so on re-attach the first frames are sent as "no keys
down" to reset Board C's baseline (otherwise a held key — or the release as the
mode changes — looks like a fresh press).

Notes leave the board automatically: every note the sound engine plays is
mirrored to MIDI out, and each note on/off also emits CC 1 (Modulation) with
the velocity, so a host sees both. The `to PC` mappings keep working in every
other mode, which is what turns M0/M1 into a scroll wheel or trackpad; they are
suppressed only while this page is open, because the knobs are the page's own
controls there.

### USB port conflict

Board C's ESP32-S3 has one USB OTG peripheral. It is either the USB-audio
**host** (the mic recorder) or this **device** stack — never both. Enabling
`USB MIDI + HID` persists the choice, switches the audio host off and reboots
Board C into device mode; turning it off again reboots back. BLE is independent
and can run in either role.

### Bluetooth MIDI

Board C advertises as `MD-7 MIDI` with the standard BLE-MIDI service
(03B80E5A-EDE8-4B33-A751-6CE34EC4C700) plus the HID service (0x1812), so one
advertisement is discoverable by a MIDI host and by a PC/phone as a mouse. The
GATT tables are created at boot; advertising starts when a transport is
enabled (the RSSI test beacon is suspended while it runs). Bring-up progress is
reported to Board A in the status frame (`stage`: 2 = app registered,
3 = services ready, 4 = advertising requested, 5 = advertising) with the last
GATT/esp_err_t in `err`, which is what the `tms` console hook prints.

Starts a FreeRTOS task to print "Hello World".

(See the README.md file in the upper level 'examples' directory for more information about examples.)

## How to use example

Follow detailed instructions provided specifically for this example.

Select the instructions depending on Espressif chip installed on your development board:

- [ESP32 Getting Started Guide](https://docs.espressif.com/projects/esp-idf/en/stable/get-started/index.html)
- [ESP32-S2 Getting Started Guide](https://docs.espressif.com/projects/esp-idf/en/latest/esp32s2/get-started/index.html)


## Example folder contents

The project **hello_world** contains one source file in C language [hello_world_main.c](main/hello_world_main.c). The file is located in folder [main](main).

ESP-IDF projects are built using CMake. The project build configuration is contained in `CMakeLists.txt` files that provide set of directives and instructions describing the project's source files and targets (executable, library, or both).

Below is short explanation of remaining files in the project folder.

```
├── CMakeLists.txt
├── pytest_hello_world.py      Python script used for automated testing
├── main
│   ├── CMakeLists.txt
│   └── hello_world_main.c
└── README.md                  This is the file you are currently reading
```

For more information on structure and contents of ESP-IDF projects, please refer to Section [Build System](https://docs.espressif.com/projects/esp-idf/en/latest/esp32/api-guides/build-system.html) of the ESP-IDF Programming Guide.

## Troubleshooting

* Program upload failure

    * Hardware connection is not correct: run `idf.py -p PORT monitor`, and reboot your board to see if there are any output logs.
    * The baud rate for downloading is too high: lower your baud rate in the `menuconfig` menu, and try again.

## Technical support and feedback

Please use the following feedback channels:

* For technical queries, go to the [esp32.com](https://esp32.com/) forum
* For a feature request or bug report, create a [GitHub issue](https://github.com/espressif/esp-idf/issues)

We will get back to you as soon as possible.
