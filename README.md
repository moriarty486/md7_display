| Supported Targets | ESP32 | ESP32-C2 | ESP32-C3 | ESP32-C5 | ESP32-C6 | ESP32-C61 | ESP32-H2 | ESP32-H21 | ESP32-H4 | ESP32-P4 | ESP32-S2 | ESP32-S3 | Linux |
| ----------------- | ----- | -------- | -------- | -------- | -------- | --------- | -------- | --------- | -------- | -------- | -------- | -------- | ----- |

# Hello World Example

## MD-7 Turntable

Turntable mode is a single-deck digital scratch instrument: one root-directory
WAV from Board C's SD card, one motorised platter. `AUX2` opens a single-column
file browser; M1 scrolls it, `AUX1` loads and plays the highlighted file and
`AUX2` backs out. Back on the platter page `AUX1` starts/stops the deck and
`AUX3` loads the next WAV (auto-playing when the deck was running).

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
it is entered; `E` re-centres it at any time. `C` mirrors `AUX1`, `C#` takes
the deck fully offline, and `D` / `D#` step through the WAV list.

Stopping the platter (AUX1 / `C`) only switches the motor off: the deck stays
live at rate 0, so the free disc can still be scratched by hand like a
turntable with its motor off.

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
