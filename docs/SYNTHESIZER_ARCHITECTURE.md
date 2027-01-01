# Multi-ESP32 Synthesizer System Architecture

## 1. System Overview

**Three ESP32-S3 boards** communicate via **UART** (inter-board) and **I²C** (local peripherals):

| Board | Role | Address | Project Path |
|-------|------|---------|-------------|
| **A** | Master Controller & Display | — | `lvgl_test` |
| **B** | Motor Controller (FOC) | 0x09 (slave) | `esp_stock_idf_foc` |
| **C** | Sound Engine | 0x0A (slave) | `ml_synth_sampler_example` |

**Communication flow:**
```
[Piano keys / UI] → Board A ──UART1──→ Board B (motors)
                           ──UART2──→ Board C (audio)
[Encoder angles]   ← Board B ──UART1──→ Board A
[Board C status]   ← Board C ──UART2──→ Board A
```

> **Note:** Inter-board communication uses **UART** with a SYNC-framed protocol.
> I²C bus (42 SDA, 41 SCL) is reserved for local peripherals (AS5600 encoders, MAX17048 fuel gauge, etc.).
> Board B has a dedicated I²C bus for its two AS5600 encoders.
> Board C has a dedicated I²C bus for the ES8388 codec.

**Development environment:** ESP-IDF v5.5.3

```bash
source /Users/steve/.espressif/v5.5.3/esp-idf/export.sh
```

---

## 2. UART Inter-Board Protocol

All inter-board communication uses a UART-framed protocol. The legacy I²C command codes are reused as the command byte within UART frames.

### Frame Format (Board A → Board B and Board A → Board C)

```
SYNC (0xAA) | LENGTH (1B) | CMD (1B) | DATA… | CHECKSUM (1B)
```

- **SYNC:** `0xAA` — frame start marker
- **LENGTH:** `1 + len(DATA)` (counts the CMD byte + payload)
- **CMD:** Command byte (from `i2c_protocol.h` — same command codes)
- **DATA:** Variable-length payload (up to 128 bytes)
- **CHECKSUM:** XOR of LENGTH, CMD, and all DATA bytes

### UART Configurations

| Link | UART | TX (A) | RX (A) | Baud Rate |
|------|------|--------|--------|-----------|
| Board A → Board B | UART1 | GPIO3 → B GPIO16 | GPIO46 ← B GPIO4 | 115200 |
| Board A → Board C | UART2 | GPIO42 → C GPIO39 | GPIO41 ← C GPIO38 | 460800 |

> Board A's UART0 is reserved for USB-CDC console output.

### USB on Power In

Board A has one USB PHY, shared by the serial console and USB MIDI (`hw/power_in_midi.c`).
**Settings → Developer → Debug Mode** selects which one owns the port:

- **OFF** (default): USB MIDI starts 10 s after every boot (the console has the port during that
  window, and any input — a serial tool or the web updater — keeps it for that boot). MIDI hosts and
  the MD-7 editor see the Power In MIDI composite. Toggling Debug Mode OFF starts MIDI immediately.
- **ON**: USB MIDI is held off, so the USB-Serial-JTAG console — Board A's COM port — stays visible
  for VS Code flashing/monitoring and the web updater. Stored in NVS (`md7_debug/debug_mode`), so it
  survives resets and reflashes.

**Settings → Firmware releases every board's serial port for the web updater.** While the page is
open Board A switches Power In MIDI off (`power_in_midi_hold(true)`), so its Power In port is the
USB-Serial-JTAG console again, and sends `CMD_USB_UPDATE_MODE 1` to Board C. Board C parks its
USB-audio host and USB-MIDI device roles — the saved roles are untouched, only an NVS flag
(`md7_update/console`) changes — and restarts with the OTG idle, which brings up the Data port's
USB-Serial-JTAG console. Closing the page sends `CMD_USB_UPDATE_MODE 0` (repeated for a few seconds
afterwards, in case Board C was still rebooting) and makes USB MIDI available again (unless Debug
Mode is ON). The flag lives in NVS, so it survives software resets and reflashes: the ports stay
visible while Board A itself is updated and restarted, leaving Board C's port up for its own
update. A power cycle clears the flag in Board C (fresh start with the saved role). Board B's
service port is a separate USB-UART and is always visible. Other pages can stop Power In MIDI with
`power_in_midi_hold()`.

**Control console (CDC, on by default).** The Power In MIDI composite also carries a CDC-ACM
interface, so serial tooling keeps working while USB MIDI runs: while the host has the port open
(DTR asserted) it carries the ESP_LOG stream, `cap` / `tre` and every console command. The flag is
stored in NVS (`md7_debug/usb_console`) and is read when USB MIDI starts: **absent means ON** (so a
factory-reset board has it too), `dbg0` stores the opt-out and `dbg1` turns it back on. Console
commands `umd0` / `umd1` stop / start Power In MIDI at once: `umd0` puts MIDI on hold and brings the
USB-Serial-JTAG console back for flashing. The VS Code ESP Board Toolbar
(`md_7_vs_code_extension`) uses this channel to flash and monitor Board A without Debug Mode: it
sends `umd0` over the CDC port, waits for the USB-Serial-JTAG port, and flashes. For Monitor it runs
`idf.py monitor --no-reset` so the RAM hold survives, then sends `umd1` when the monitor exits to
bring USB MIDI back; Build, Flash, Monitor re-sends `umd0` after the flash reset (a reset clears the
hold) and restores MIDI the same way. The web updater (`machdevices.com/pages/firmware-update`) uses
the same route: when the user picks the Power In control console, the page identifies Board A with
`md7id?` on the CDC port, sends `umd0`, waits for the USB-Serial-JTAG console and flashes it; on a
browser's first update `requestPort()` must be clicked once more for the new USB device. The
control console therefore answers `md7id?` too, and the page treats the CDC port as a switchable
console rather than a flashable port.

### Heartbeat / Ping

| Command | Code | Purpose |
|---------|------|---------|
| `CMD_PING` | 0xFF | Board A sends; slave replies with `CMD_PONG` |
| `CMD_PONG` | 0xFE | Board B/C → Board A reply (includes status data from Board C) |

Both `motor_comm` and `sound_comm` maintain a periodic ping cycle (1s interval) with 2s timeout for connection monitoring.

---

## 3. I²C Protocol (Legacy Codes Reused)

The shared protocol header is `main/i2c_protocol.h` (present in each project). Although inter-board communication now uses UART frames, the **command codes, parameter IDs, and enums** defined here remain the authoritative reference.

### Addresses
| Address | Device |
|---------|--------|
| 0x08 | Board A (master — local I²C peripherals) |
| 0x09 | Board B (motor controller) |
| 0x0A | Board C (sound engine) |
| 0x36 | AS5600 magnetic encoder |

### Board A → Board B Commands
| Command | Code | Payload |
|---------|------|---------|
| `CMD_SET_MOTOR_ANGLE` | 0x10 | motor(1) + angle_hi + angle_lo |
| `CMD_READ_MOTOR_ANGLE` | 0x11 | motor(1) → angle_hi + angle_lo |
| `CMD_SET_MOTOR_MODE` | 0x12 | motor(1) + mode(1) |
| `CMD_SET_MOTOR_TORQUE` | 0x13 | motor(1) + torque_signed(1) [-100..+100] |
| `CMD_SET_MOTOR_DETENTS` | 0x14 | motor(1) + detents(1) |
| `CMD_READ_BOTH_ANGLES` | 0x15 | → m0_hi + m0_lo + m1_hi + m1_lo |
| `CMD_DIAG_MOTOR` | 0x20 | motor(1) → motor(1) + field_status(1) + healthy(1) + angle_cdeg(2) + velocity_cdeg_s(2) — factory encoder/motion self-test |
| `CMD_PING` | 0xFF | Heartbeat → Board B replies `CMD_PONG` |
| `CMD_PONG` | 0xFE | Board B → A: heartbeat reply |

### Board A → Board C Commands
| Command | Code | Payload |
|---------|------|---------|
| `CMD_NOTE_ON` | 0x30 | note(1) + velocity(1) |
| `CMD_NOTE_OFF` | 0x31 | note(1) + velocity(1) |
| `CMD_SELECT_PRESET` | 0x32 | preset(1) |
| `CMD_SET_PARAM` | 0x33 | param_id(1) + value(1) |
| `CMD_SET_BPM` | 0x34 | bpm_hi + bpm_lo |
| `CMD_PLAY_CHORD` | 0x35 | root(1) + quality(1) |
| `CMD_SET_OCTAVE` | 0x36 | octave(1) [signed] |
| `CMD_REQ_STATUS` | 0x37 | → 7 bytes status |
| `CMD_LOOPER_CTL` | 0x38 | track(1) + action(1) |
| `CMD_SET_DRUM_PATTERN` | 0x39 | pattern(1) |
| `CMD_ALL_NOTES_OFF` | 0x3A | panic |
| `CMD_SET_SOUND_FX` | 0x3C | sound_fx_id(1) — select sound effect engine |
| `CMD_KEYPRESS_BITS` | 0x3D | bitmask_lo(1) + bitmask_hi(1) — 12-key fire-and-forget bitmask |
| `CMD_DIAG_CODEC` | 0x84 | no payload → ok(1) + 4×{reg(1),val(1)} — ES8388 register readback for the factory diag page |
| `CMD_DIAG_TONE` | 0x85 | freq_lo(1) + freq_hi(1) + dur_10ms(1) — speaker test tone on the local DAC; → ok(1) + peak_hi(1) + peak_lo(1) + usb(1) |
| `CMD_DIAG_SD` | 0x86 | size_kb(1, 4 KB units, 0 = 256 KB) — SD speed test (write + verified read-back + delete); → mounted(1) + ok(1) + wr_kbps(2) + rd_kbps(2) + size_kb(2) + verified(1) + free_mb(2) |
| `CMD_DIAG_MOTOR` | 0x20 (Board B) | motor(1) — encoder health readback; → motor(1) + field_status(1) + healthy(1) + angle_cdeg(2) + velocity_cdeg_s(2) |
| `CMD_DIAG_MOTOR_DRIVE` | 0x21 (Board B) | motor(1) — per-phase drive response (parks both FOC loops, ~1.2 s); → motor(1) + ok_bits(1) + resp1(2) + resp2(2) + resp3(2) mrad displacement |
| `CMD_PING` → `CMD_PONG` | 0xFF / 0xFE | Heartbeat (PONG carries CPU load + underrun flag) |
| `CMD_ACK_KEYPRESS` | 0xFD | Board C → A: legacy per-note ACK (deprecated; bitmask is fire-and-forget) |

### Parameter IDs (for `CMD_SET_PARAM`)
| ID | Name | Description |
|----|------|-------------|
| 0x00 | VOLUME | Master volume |
| 0x01 | FX_TYPE | Effect type selection |
| 0x02 | FX_MIX | Wet/dry mix |
| 0x03 | FX_TIME | Delay/Reverb time |
| 0x04 | FX_FEEDBACK | Effect feedback |
| 0x05 | FX_RATE | Modulation rate |
| 0x06 | FILTER_CUTOFF | Filter cutoff frequency |
| 0x07 | FILTER_RES | Filter resonance |
| 0x08 | MOTOR0_ASSIGN | Motor 0 parameter mapping |
| 0x09 | MOTOR1_ASSIGN | Motor 1 parameter mapping |
| 0x0A | ARP_MODE | Arpeggiator mode |
| 0x0B | ARP_OCTAVES | Arpeggiator octave range |
| 0x0C | SOUND_C1 | Sound engine control 1 |
| 0x0D | SOUND_C2 | Sound engine control 2 |

### Semantic Aliases (defined in `i2c_protocol.h`)
| Alias | Maps To | Purpose |
|-------|---------|---------|
| `I2C_PARAM_MASTER_VOLUME` | `PARAM_VOLUME` (0x00) | Master volume |
| `I2C_PARAM_REVERB` | `PARAM_FX_MIX` (0x02) | Reverb wet/dry |
| `I2C_PARAM_CHORUS` | `PARAM_FX_RATE` (0x05) | Chorus rate |
| `I2C_PARAM_DELAY` | `PARAM_FX_TIME` (0x03) | Delay time |
| `I2C_PARAM_FILTER_CUTOFF` | `PARAM_FILTER_CUTOFF` (0x06) | Filter cutoff |
| `I2C_PARAM_FILTER_RESONANCE` | `PARAM_FILTER_RES` (0x07) | Filter resonance |

### Sound Effect IDs (for `CMD_SET_SOUND_FX`)
| ID | Name | Engine |
|----|------|--------|
| 0 | SOUND_FX_MULTISAW_SAW | MultiSawSynth — sawtooth |
| 1 | SOUND_FX_MULTISAW_SINE | MultiSawSynth — sine |
| 2 | SOUND_FX_MULTISAW_TRIANGLE | MultiSawSynth — triangle |
| 3 | SOUND_FX_MULTISAW_SQUARE | MultiSawSynth — square |
| 4 | SOUND_FX_FMSYNTH_EPIANO | FmSynth — electric piano |
| 5 | SOUND_FX_FMSYNTH_BELL | FmSynth — bell |
| 6 | SOUND_FX_EPIANO_PIANO | ML_EPiano — piano |
| 7 | SOUND_FX_EPIANO_STRINGS | ML_EPiano — strings |
| 8 | SOUND_FX_MULTISAW_JUNO_POLY | MultiSawSynth — Juno poly |
| 9 | SOUND_FX_EPIANO_FLUTE | ML_EPiano — flute |
| 10 | SOUND_FX_EASYSYNTH_BRASS | EasySynth — brass |
| 11 | SOUND_FX_EPIANO_OCEAN_PAD | ML_EPiano — ocean pad |
| 12 | SOUND_FX_EASYSYNTH_CLARINET | EasySynth — clarinet |
| 13 | SOUND_FX_EPIANO_WURLI | ML_EPiano — Wurlitzer |
| 14 | SOUND_FX_EPIANO_VOX_AHH | ML_EPiano — vox ahh |
| 15 | SOUND_FX_EASYSYNTH_VIBRAPHONE | EasySynth — vibraphone |
| 16 | SOUND_FX_EPIANO_ACOUSTIC | ML_EPiano — acoustic |
| 17 | SOUND_FX_EASYSYNTH_HARP | EasySynth — harp |
| 18 | SOUND_FX_EPIANO_HUMMING | ML_EPiano — humming |
| 19 | SOUND_FX_MULTISAW_ROBBO | MultiSawSynth — robbo |
| 20 | SOUND_FX_MULTISAW_SHUTTER | MultiSawSynth — shutter |
| 21 | SOUND_FX_MULTISAW_SAWSQUARE | MultiSawSynth — saw+square |
| 22 | SOUND_FX_ORGAN_JAZZ | Organ — jazz |
| 23 | SOUND_FX_ORGAN_FULL | Organ — full |
| 24 | SOUND_FX_ORGAN_SOFT | Organ — soft |

### Enums
| Enum | Values |
|------|--------|
| `sound_preset_t` | ANALOG(0), FM(1), SAMPLER(2) |
| `motor_mode_t` | DETENT(0), FREE_SPIN(1), SPRING_RETURN(2), END_STOP(3) |
| `looper_action_t` | RECORD(0), PLAY(1), STOP(2), OVERDUB(3), CLEAR(4) |
| `motor_assign_t` | FILTER_CUTOFF(0), FILTER_RES(1), FX_MIX(2), FX_TIME(3), VOLUME(4), BPM(5), ARP_RATE(6), NONE(7) |
| `chord_quality_t` | MAJOR(0), MINOR(1), DIM(2), AUG(3) |
| `effect_type_t` | REVERB(0), DELAY(1), CHORUS(2), FILTER(3), TREMOLO(4), FLANGER(5) |

---

## 3. Board A — Master Controller & Display

### Hardware
- **ESP32-S3** with **NV3007** 428×142 TFT LCD via **SPI3** (10 MHz, 16-bit RGB565 color)
- **WS2812 LED strip** on **IO8** (RMT peripheral, 14 LEDs)
- **Battery** monitoring via ADC on **IO1** (3.3k/1k voltage divider)
- **Power supply control** GPIOs: 5V_EN_AMP(4), TFT_3V0_EN(5), 5V_EN(6), AVDD_EN(7)

### Pin Mapping — Display (SPI3)
| Signal | GPIO | Notes |
|--------|------|-------|
| MOSI (SDA_DISPLAY) | 38 | SPI data |
| SCLK (SCL_DISPLAY) | 48 | SPI clock |
| CS (CS_DISPLAY) | 47 | Chip select |
| DC (RS_DISPLAY) | 39 | Data/Command |
| RST (RESET_DISPLAY) | 40 | Hardware reset |
| BL (Backlight) | — | Not wired on this board |

### Pin Mapping — Inter-Board UART
| Signal | GPIO | Notes |
|--------|------|-------|
| UART1 TX (→ Board B) | 3 | Board B GPIO16 (RX) |
| UART1 RX (← Board B) | 46 | Board B GPIO4 (TX) |
| UART2 TX (→ Board C) | 42 | Board C GPIO39 (RX) — repurposed former I²C SDA |
| UART2 RX (← Board C) | 41 | Board C GPIO38 (TX) — repurposed former I²C SCL |

### Pin Mapping — Local I²C Bus
| Signal | GPIO | Notes |
|--------|------|-------|
| SDA | 42 | I2C_NUM_1 — local peripherals (see note above: shared with UART2 on same GPIOs; I²C used only for local devices) |
| SCL | 41 | I2C_NUM_1 — 100 kHz |

> **Note on GPIO 41/42:** These pins are shared between I²C (I2C_NUM_1, 100 kHz) for local peripherals and UART2 (460800 baud) for Board C communication. In the current implementation, UART2 takes priority on these pins for inter-board communication. The I²C bus on these pins may be used for local I²C devices (e.g., MAX17048 fuel gauge) when UART2 is not active.

### Pin Mapping — Piano Keyboard
| Button | GPIO | Note |
|--------|------|------|
| BTN 0 | 15 | C |
| BTN 1 | 16 | C# |
| BTN 2 | 17 | D |
| BTN 3 | 18 | D# |
| BTN 4 | 9 | E |
| BTN 5 | 10 | F |
| BTN 6 | 11 | F# |
| BTN 7 | 12 | G |
| BTN 8 | 13 | G# |
| BTN 9 | 14 | A |
| BTN 10 | 21 | A# |
| BTN 11 | 2 | B |

### Pin Mapping — Other
| Signal | GPIO | Notes |
|--------|------|-------|
| LED Strip Data | 8 | WS2812, 14 LEDs |
| Battery ADC | 1 | ADC1_CH0, 3.3k/1k divider → B+ |
| 5V_EN_AMP | 4 | Enable dual NS4150C power |
| TFT_3V0_EN | 5 | Enable display 3.0V |
| 5V_EN | 6 | Enable MOSFET & WS2811 LED |
| AVDD_EN | 7 | Enable ES8388 power |
| Encoder 1–4 | -1 | Placeholder (future hardware) |

### Software Modules
| Module | File | Responsibility |
|--------|------|----------------|
| I²C Master | `i2c_master.c` | Local I²C bus (IO42/IO41, I2C_NUM_1, 100 kHz) |
| Motor Communication | `motor_comm.c` | **UART1** framing: SYNC/LEN/CMD/DATA/CHECKSUM to Board B |
| Sound Communication | `sound_comm.c` | **UART2** framing: SYNC/LEN/CMD/DATA/CHECKSUM to Board C |
| Piano Keyboard | `piano_keyboard.c` | 10ms scan/debounce, bitmask sender, note-on/off events |
| Note Mapper | `note_mapper.c` | Keyboard note → MIDI note number mapping |
| UI Main Screen | `ui_main_screen.c` | Main performance/settings view |
| UI Effects Page | `ui_effects_page.c` | Scrollable effects configuration |
| UI Motor Assign | `ui_motor_assign_page.c` | Motor knob parameter assignment |
| UI Components | `ui_components.c` | Shared UI widgets |
| UI Styles | `ui_styles.c` | Dark theme, custom fonts |
| Synthesizer App | `synthesizer_app.c` | Top-level application orchestration (init sequence, LVGL display) |
| Synth State | `synth_state.c` | Global synthesizer state management |
| Battery Monitor | `battery_monitor.c` | ADC reading (IO1), voltage/percentage, 20ms update |
| I²C Connection | `i2c_connection_monitor.c` | UART ping (Board B) + UART ping (Board C) health monitoring |

---

## 4. Board B — Motor Controller

### Hardware
- **2× BLDC motors** with AS5600 magnetic encoders
- **Motor 0 encoder** — read locally via dedicated I²C
- **Motor 1 encoder** — read locally via dedicated I²C
- *(no current-sense amplifiers fitted — the INA181 footprints on the motor
  phases are unpopulated, so no firmware feature may read motor current)*

### Inter-Board Communication
| Direction | Link | Board A Pin | Board B Pin |
|-----------|------|-------------|-------------|
| A → B (TX) | UART1 | GPIO3 | GPIO16 (RX) |
| B → A (RX) | UART1 | GPIO46 | GPIO4 (TX) |

> Board B receives UART-framed commands from Board A at 115200 baud.
> Same frame format: SYNC(0xAA) | LEN | CMD | DATA | CHECKSUM.

### Pin Mapping
| Signal | GPIO | Notes |
|--------|------|-------|
| UART RX (from A) | 16 | Receives motor commands |
| UART TX (to A) | 4 | Sends encoder angles, PONG |
| M0 Encoder SDA | 19 | Dedicated I²C bus |
| M0 Encoder SCL | 18 | Dedicated I²C bus |
| M1 Encoder SDA | 5 | Dedicated I²C bus |
| M1 Encoder SCL | 23 | Dedicated I²C bus |
| PWM0_A | 32 | Motor 0, MCPWM group 0 |
| PWM0_B | 33 | Motor 0, MCPWM group 0 |
| PWM0_C | 25 | Motor 0, MCPWM group 0 |
| PWM1_A | 26 | Motor 1, MCPWM group 1 |
| PWM1_B | 27 | Motor 1, MCPWM group 1 |
| PWM1_C | 14 | Motor 1, MCPWM group 1 |
| Current0_A | ADC0 | SENSOR_VN |
| Current0_B | ADC3 | SENSOR_VP |
| Current1_A | ADC7 | IO35 |
| Current1_B | ADC6 | IO34 |

### Software Modules
| Module | Responsibility |
|--------|----------------|
| `i2c_slave_b.c` | I²C slave at 0x09 (local encoder bus) |
| `main.cpp` | FOC loop tasks for both motors using `esp_simplefoc` library |
| `motor_controller.c` (planned) | Smart knob modes: detent, free-spin, spring-return, end-stop |
| `uart_parser.c` | UART frame parser for incoming Board A commands |

### FOC Configuration (from `main.cpp`)
- **Library:** esp_simplefoc
- **FOC Modulation:** SpaceVectorPWM
- **Control Mode:** Velocity
- **Motor Pole Pairs:** 6
- **Voltage Limit:** 11V (12V power supply)
- **PID Velocity:** P=0.02, I=4.0
- **Sample Rate:** 1 kHz (1ms FOC loop)

---

## 5. Board C — Sound Engine

### Hardware
- **ESP32-S3** with ES8388 audio codec
- **I²S interface** for audio data: 16-bit, 44.1 kHz, I²S Philips format
- **SD card** for sample/preset storage
- **5 auxiliary buttons** for extended control (read via Board C GPIO, reported in status)

### Inter-Board Communication
| Direction | Link | Board A Pin | Board C Pin |
|-----------|------|-------------|-------------|
| A → C (TX) | UART2 | GPIO42 | GPIO39 (RX) |
| C → A (RX) | UART2 | GPIO41 | GPIO38 (TX) |

> Board C receives UART-framed commands from Board A at **460800 baud**.
> Same frame format: SYNC(0xAA) | LEN | CMD | DATA | CHECKSUM.
> Board C sends `CMD_PONG` responses (carrying CPU load + underrun flag) on each PING.

### Pin Mapping
| Signal | GPIO | Notes |
|--------|------|-------|
| UART RX (from A) | 39 | Receives audio/keypress commands |
| UART TX (to A) | 38 | Sends status/PONG responses |
| ES8388 I2C SDA | 21 | Dedicated bus for codec control |
| ES8388 I2C SCL | 47 | Dedicated bus for codec control |
| I2S BCLK | 41 | Bit clock |
| I2S LRCK | 42 | Left/right clock |
| I2S DOUT | 43 | DAC data out |
| I2S DIN | 44 | ADC data in |
| I2S MCLK | 45 | Master clock (12.288 MHz) |
| BTN 12 | 16 | C (high octave) |
| BTN 13 | 17 | Fn (function) |
| BTN 14 | 18 | Aux 1 |
| BTN 15 | 48 | Aux 3 |
| BTN 16 | 40 | Aux 2 |

### Software Modules
| Module | Responsibility |
|--------|----------------|
| `uart_slave_c.c` | UART frame parser, receives audio/keypress commands from Board A |
| `es8388_driver.c` | Autonomous ES8388 boot initialization |
| `synth_analog.c` (planned) | 2-oscillator subtractive synth |
| `synth_fm.c` (planned) | 4-operator FM synthesis |
| `sampler.c` (planned) | SF2/WAV loading from SD card |
| `voice_manager.c` (planned) | 16-voice polyphony with voice stealing |
| `effects_chain.c` (planned) | 6-effect DSP chain |
| `drum_machine.c` (planned) | 16-step pattern sequencer |
| `looper.c` (planned) | 4-track looper with quantization |

### ES8388 Boot Initialization
1. Configure I²C bus (IO21 SDA, IO47 SCL) at 100 kHz
2. Reset ES8388 (write 0x00 to reg 0x00, then 0x80)
3. Configure clock: MCLK from external 12.288 MHz crystal
4. Configure I²S: 16-bit, Philips format, slave mode
5. Set sample rate: 44.1 kHz
6. Configure ADC path (line in / mic)
7. Configure DAC path (headphone + line out)
8. Set initial volume: -20 dB
9. Enable output

Board C initializes autonomously — no start command from Board A required.

### Audio Outputs (ES8388 + USB-Audio host)
- **Local ES8388** (I²S, speaker amplifier + 3.5 mm headphones): normally the only output.
  Settings → Dual Audio Output ON keeps the speaker and headphones playing together;
  OFF lets headphones take over from the speaker.
- **USB-Audio host** (Data port, 48 kHz 16-bit stereo): while a USB speaker streams,
  the rendered block goes to the USB device. With Dual Audio Output **OFF** the local
  I2S path pauses ("USB only") and the blocking USB queue send paces the render loop.
  With Dual Audio Output **ON** the same block is also written to the local codec
  (USB + local speaker/headphones, jack-switched: headphones still mute the speaker),
  the local level follows the USB-Audio volume (the nav knob controls both), and the
  USB send is non-blocking so a full/stalled USB queue drops a USB block instead of
  stalling the I2S ring that paces all audio.

---

## 6. UI/UX Design (Board A)

### Main Screen (428×142 landscape on NV3007 SPI display)
- **Piano keyboard** visualization (highlighted notes)
- **Current preset** display (Analog / FM / Sampler)
- **BPM** readout with tap-tempo
- **Octave** indicator (+/- buttons)
- **Navigation buttons:** Effects, Motor Assign, Settings
- **Status bar** with battery voltage, Board B/C connection indicators

### Effects Page
- Scrollable list of all 6 effects
- Per-effect: type selector, mix/rate/time controls
- Real-time parameter updates sent to Board C via `CMD_SET_PARAM`

### Motor Assign Page
- Lists all assignable parameters
- Per-motor radio list: select which parameter each motor knob controls
- Visual feedback showing current motor angle as parameter value

---

## 7. Power Management

- **Battery:** Li-Po 3.7V nominal
- **Monitoring:** ADC on IO1 (3.3k/1k voltage divider, ADC1_CH0, 12dB attenuation)
  - Full: 4.2V, Empty: 3.0V
  - Update interval: 20ms
- **Low-battery warning** displayed on main screen at < 3.4V
- **Power supply control GPIOs** (all HIGH on init):
  - GPIO4: 5V_EN_AMP (dual NS4150C amplifiers)
  - GPIO5: TFT_3V0_EN (display 3.0V)
  - GPIO6: 5V_EN (MOSFET driver & WS2811 LED)
  - GPIO7: AVDD_EN (ES8388 power)
- Each board has independent power regulation; power domain separation prevents motor noise from coupling into audio

---

## 8. Factory Diagnostics (Settings → Diagnostics)

Board A's Settings menu has a fifth row, **Diagnostics** (C# opens it). It hosts a
factory self-test page (`main/modes/mode_diag.c`) that checks every subsystem
in one pass:

| # | Step | What is checked | How |
|---|------|-----------------|-----|
| 1 | Keys+Buttons | all 12 piano keys **and** Fn, C-High, AUX1–AUX3 | one combined page with all 17 input boxes — AUX1–3 on the upper row, the piano keys with C-High and Fn following B below; press each (Fn also cycles to the next check) |
| 2 | Screen | dead pixels, tint, backlight | full-screen R/G/B/W/K field, all text hidden; keys **C/D/E/F/G** pick red/green/blue/white/black and light the WS2812 strip in the same colour (C-High also cycles) |
| 3 | WS2812 | all 18 LEDs, colour order | R/G/B/W/chase/off patterns (M1 cycles) |
| 4 | USB | USB-CDC console + Board C USB-audio host | `usb_serial_jtag_is_connected()` + PONG status |
| 5 | ES8388 | codec present + configured | Board C `CMD_DIAG_CODEC` readback (0x00/0x01/0x04/0x2E); the page shows PASS/FAIL, the register values and marks any that break the runtime invariants (00=35, 01=40, 04=3C). C-High re-runs it: the panel shows *Loading…* and then the fresh values |
| 6 | Speaker | amp + speaker produce sound | Board C `CMD_DIAG_TONE` (880 Hz, 1.2 s) plays **LEFT alone, then RIGHT alone** (the other DAC channel is muted per phase) and reports the rendered peak per channel; C-High re-plays the pair |
| 7 | Motors | MT6701 magnet health + motion | Board B `CMD_DIAG_MOTOR` readback, then a 1.5 s spin test that must move both encoders |
| 8 | Motor Drive | per-phase winding/drive response | Board B `CMD_DIAG_MOTOR_DRIVE`: both FOC loops are parked; for three stator orientations 120° (electrical) apart the rotor is aligned (d-axis, until it holds still), then given the same 1.8 V q-axis step for 150 ms and the resulting angular displacement compared |
| 9 | SD Card | card presence + read/write throughput | Board C `CMD_DIAG_SD`: writes a 256 KB pattern file, reads it back verifying the content, reports both throughputs and deletes the file; up to three measured write passes run (best wins) so a cold/nearly-full card reports its real speed; mount is retried on demand so a card can be inserted after boot |

**Motor drive note:** the INA181 current-sense amplifiers are not fitted, so
phase resistance/inductance cannot be measured and there is no current
feedback of any kind. Step 9 therefore checks the drive path instead: a healthy three-phase drive gives three matching responses
(observed: M0 6.94/7.16/7.07 rad, M1 6.92/6.92/6.97 rad); a dead phase, open
winding or stuck half-bridge makes one of the three stand out, which fails the
step (`ok=0x7` requires all three above the 80 mrad floor and within 1.6×).
The metric is a real torque proxy: halving the step voltage to 0.9 V roughly
halves every response (measured 3.36/3.49/3.44 rad).

**SD note:** the card is mounted at boot; if that fails the diagnostic retries
the mount, so an operator can insert a card and re-run the step. Without a card
the step reports *no SD card mounted*. A nearly-full card's first write after
a mount pays one-off FAT allocation costs (~146 KB/s) versus ~310 KB/s warm,
so up to three measured passes run and the best is reported; the step passes on
a verified read-back with ≥ 200 KB/s write and read.

**Controls:** **Fn cycles the checks** — every fresh press moves to the next
step (wrapping). **C-High runs/re-runs the current check**: next full-screen
colour, next WS2812 pattern, spin test; on the ES8388/speaker/drive/SD checks
it re-runs them (the ES8388 panel shows *Loading…* until the new readback
lands).  On the screen check the **piano keys C/D/E/F/G** select
red/green/blue/white/black on the LCD **and** on the WS2812 strip together. **The M0/M1 knobs are test targets only** — their notches are
ignored while the page is open. **Hold AUX2 ≈1.5 s to leave.** While the page
is open, keys and buttons feed only the self-test (no notes, no mode actions,
Fn cannot open mode-nav), the settings motor table is replaced by the 9-step
layout, and leaving settings for another mode aborts the page safely.
The screen-colour check (step 2) hides **all** text so the operator sees a
plain colour field for dead-pixel/tint inspection.

**Invasion handling:** the spin test (step 7) and the drive test (step 8)
rotate both knobs by design; after each, both knobs are driven back to their
pre-test positions. Since the knobs no longer drive the page, their (self-
inflicted) notch traffic can never move the current check.

### Host harness (no buttons required)

A bare board whose keys/buttons are not reachable can be driven from the host
over the USB console (`/dev/secondary` — the same channel as `cap`; commands
are handled by `screen_capture_cmd_task` in `synthesizer_app.c`). While USB MIDI
runs, with the debug console mode on (`dbg1`), the same commands also arrive on
the CDC port of the Power In composite device.

| Console line | Action |
|--------------|--------|
| `umd0` | stop USB MIDI on Power In now — the USB-Serial-JTAG console returns (for flashing) |
| `umd1` | start USB MIDI on Power In now — the serial console goes |
| `dbg0` / `dbg1` | turn the Power In CDC control console off / on (on by default if never set); applies next time USB MIDI starts |
| `dbg?` | print whether the CDC console is on, Developer → Debug Mode and whether USB MIDI is running |
| `dev` | toggle the Settings → Developer sub-page (MIDI Clock, Debug Mode) |
| `dv0` / `dv1` | park the Developer sub-page on MIDI Clock / Debug Mode |
| `sm0`..`sm6` | move M0 to that Settings row (e.g. `sm6` highlights Developer) |
| `diag` | switch to Settings and open the Diagnostics page |
| `dfake` | run the simulated first self-test — all 12 keys are injected through the real key handler (`synthesizer_app_simulate_key` → `kb_note_handler` → `diag_handle_key`) — then record the result |
| `dauto` | auto-run **every** step (~20 s): injected keys + buttons, screen-colour and WS2812 pattern sequences, USB/inter-board links, ES8388 readback, speaker tone, encoder health + motor spin, motor R/L measurement and the SD speed test; records one result per step plus a summary |
| `dgoN` | park the page on step N (0–8) and run that step — used to inspect or screen-capture a single panel (`diag_harness.py` socket command `{"cmd":"goto","step":N}`) |
| `dch` | simulate one C-High press (run/re-run the current check) — host-side equivalent of the C-High key |
| `dkeyN` | simulate piano key N (0–9 → C..A) — e.g. `dkey4` presses E; on the screen check the keys pick colours |
| `dfn` | simulate one Fn press (cycles to the next check) — host-side equivalent of the Fn key |
| `dres` | re-print the last recorded results |

Results are stored in RAM and logged machine-readably:

```
I (22607) DIAG: DIAG_RESULT seq=1 test=keys    seen=17/17 injected=1 pass=1
I (23100) DIAG: DIAG_RESULT seq=1 test=screen  colours=5 manual=1 pass=1
I (23600) DIAG: DIAG_RESULT seq=1 test=rgb     patterns=6 manual=1 pass=1
I (24000) DIAG: DIAG_RESULT seq=1 test=usb     cdc=1 link_c=1 link_b=1 usb=0 err=0x0000 pass=1
I (24500) DIAG: DIAG_RESULT seq=1 test=es8388  ok=1 timeout=0 regs=00:35,01:40,04:3C,2E:21 pass=1
I (26000) DIAG: DIAG_RESULT seq=1 test=speaker peak=10061 usb=0 timeout=0 pass=1
I (29500) DIAG: DIAG_RESULT seq=1 test=motors  enc0=1 enc1=1 d0=112.7 d1=119.3 spin=1 pass=1
I (31000) DIAG: DIAG_RESULT seq=1 test=motor_drive m0_ok=0x7 m0_a=6939 m0_b=7159 m0_c=7073 ... pass=1
I (32500) DIAG: DIAG_RESULT seq=1 test=sd mounted=1 ok=0x3 wr_kbps=313 rd_kbps=927 size_kb=256 verified=1 free_mb=4 pass=1
I (32510) DIAG: DIAG_SUMMARY seq=1 total=9 pass=7 fail=0 manual=2
```

`manual=1` marks a step whose final verification is visual (screen/RGB);
`pass=1` there means the pattern sequence ran to completion. The speaker
step plays the tone on a dedicated sine synth (`AMY_DIAG_TONE_SYNTH` 30,
configured per request) so no loaded patch can mute it, and measures the
rendered DAC peak with a dedicated accumulator
(`amy_bridge_diag_peak_fetch`), so a concurrently running VU meter cannot
consume it — pass requires peak > 200; the motors step retries each
encoder reply and passes on healthy magnets plus > 20° of spin movement.
The motor-drive step passes when all three phase orientations produce a
displacement above 80 mrad and within 1.6× of each other; the SD step passes on
a successful verified read-back with ≥ 200 KB/s in both directions.

Host tool: `scripts/diag_harness.py` — one-shot commands (`open`,
`fake-keys`, `auto`, `status`) or a JSON socket server (`serve --listen
127.0.0.1:8765`) that keeps the serial port open; every reply is appended
to `build/diag_harness_results.jsonl`.

---

## 9. Implementation Progress

### ✅ Completed (Phase 1 — Infrastructure)
**Board A:**
- [x] Refactor `main/lvgl.c` → modular file structure (`synthesizer_app.c`, `ui_*.c`, etc.)
- [x] NV3007 SPI display driver with LVGL v9 integration (428×142, full-screen buffer, 180° rotation)
- [x] Implement `i2c_master.c` for local I²C bus (IO42/IO41, I2C_NUM_1, 100 kHz)
- [x] Implement `motor_comm.c` — UART1 framing to Board B (GPIO3 TX, GPIO46 RX, 115200 baud)
- [x] Implement `sound_comm.c` — UART2 framing to Board C (GPIO42 TX, GPIO41 RX, 460800 baud)
- [x] Implement `piano_keyboard.c` with 10ms scan + debounce + fire-and-forget bitmask sender
- [x] Implement `battery_monitor.c` with ADC on IO1
- [x] WS2812 LED strip init (IO8, 14 LEDs)
- [x] Power supply pin initialization (4, 5, 6, 7)

**Board A (UI Foundation):**
- [x] `ui_main_screen.c` — landscape layout with status bar, gauges, key indicators
- [x] `ui_styles.c` — dark theme
- [x] `ui_components.c` — shared widgets (status bar I²C indicator)
- [x] `ui_effects_page.c` — effects configuration page (planned structure)
- [x] `ui_motor_assign_page.c` — motor assignment page (planned structure)

**Inter-Board Communication:**
- [x] UART1 link (Board A → Board B): Motor commands (set torque, set angle, get angle, estop, ping/pong)
- [x] UART2 link (Board A → Board C): Note on/off, keypress bitmask, sound FX, params, ping/pong
- [x] UART framing protocol: SYNC(0xAA) | LEN | CMD | DATA | CHECKSUM
- [x] `i2c_connection_monitor.c` — UART ping-based health monitoring (Board B via UART1, Board C via UART2, 1s interval, 2s timeout)
- [x] Board C status caching: CPU load + underrun flag from PONG responses

**Board A (Factory Diagnostics):**
- [x] `modes/mode_diag.c` — 8-step factory self-test page (Settings → Diagnostics)
- [x] Key + button registration test with live indicators
- [x] Full-screen LCD colour patterns (R/G/B/W/K)
- [x] WS2812 test patterns (R/G/B/W/chase/off, full brightness)
- [x] USB state panel — Board A CDC console (`usb_serial_jtag_is_connected`), Board B/C link health
- [x] ES8388 register readback via `CMD_DIAG_CODEC` (Board C)
- [x] Speaker test tone via `CMD_DIAG_TONE` (Board C, forced local DAC path)
- [x] ES8388 verdict + register values rendered on the diag page
- [x] Per-phase motor drive response via `CMD_DIAG_MOTOR_DRIVE` (Board B)
      — replaces the R/L measurement: the INA181 current-sense amplifiers
      are not fitted, and nothing in the firmware reads motor current
- [x] SD card read/write speed test via `CMD_DIAG_SD` (Board C, verifying
      read-back; needs a card — the bench unit currently reports none)
- [x] MT6701 encoder health + motor spin test via `CMD_DIAG_MOTOR` (Board B)
- [x] Host harness: `diag` / `dfake` / `dres` console commands + `scripts/diag_harness.py` (CLI + JSON socket, results recorded)

### 🔲 In Progress / Planned

**Phase 2 — UI Polish:**
- [ ] Screen navigation (button-based page switching)
- [ ] Encoder knob support (pins placed but hardware not yet integrated)
- [ ] LED strip animations (beat pulse, recording indicator, mode colors)

**Phase 3 — Sound Engine (Board C):**
- [ ] `synth_analog.c` — 2-oscillator subtractive synth
- [ ] `synth_fm.c` — 4-operator FM
- [ ] `sampler.c` — SF2/WAV from SD card
- [ ] `voice_manager.c` — 16-voice polyphony
- [ ] `effects_chain.c` — 6-effect DSP chain
- [ ] `drum_machine.c` — 16-step sequencer
- [ ] `looper.c` — 4-track looper
- [ ] Full UART command handler integration with audio pipeline

**Phase 4 — Motor Control (Board B):**
- [ ] UART frame parser integration with FOC loop
- [ ] Smart knob modes: detent, free-spin, spring-return, end-stop
- [ ] Encoder angle reporting via UART PONG
- [ ] Full UART command handler integration

**Phase 5 — Integration:**
- [ ] Piano key → UART bitmask → Board C → audio output
- [ ] Motor disc turn → UART read → UART param set → real-time parameter change
- [ ] BPM → delay/arpeggio/drum/looper sync
- [ ] Chord mode + octave transpose

**Phase 6 — Polish:**
- [ ] LED strip animations (beat pulse, recording indicator, mode colors)
- [ ] Haptic feedback on motor knobs
- [ ] Battery voltage display with low-battery warning
- [ ] Preset save/load system
- [ ] Performance optimization

---

## Appendix A: Extended Button Mapping

| Button | Board | GPIO | Reported Via | Function |
|--------|-------|------|-------------|----------|
| BTN 0 | A | 15 | — | Piano C |
| BTN 1 | A | 16 | — | Piano C# |
| BTN 2 | A | 17 | — | Piano D |
| BTN 3 | A | 18 | — | Piano D# |
| BTN 4 | A | 9 | — | Piano E |
| BTN 5 | A | 10 | — | Piano F |
| BTN 6 | A | 11 | — | Piano F# |
| BTN 7 | A | 12 | — | Piano G |
| BTN 8 | A | 13 | — | Piano G# |
| BTN 9 | A | 14 | — | Piano A |
| BTN 10 | A | 21 | — | Piano A# |
| BTN 11 | A | 2 | — | Piano B |
| BTN 12 | C | 16 | PONG status | C (high octave) |
| BTN 13 | C | 17 | PONG status | Fn (function) |
| BTN 14 | C | 18 | PONG status | Aux 1 |
| BTN 15 | C | 48 | PONG status | Aux 3 |
| BTN 16 | C | 40 | PONG status | Aux 2 |

---

## Appendix B: UART Frame Examples

### Board A → Board B: Set Torque (Motor 0, +50%)
```
AA 03 13 00 32 21
│  │  │  │  │  └─ CHECKSUM: XOR of (03,13,00,32) = 21
│  │  │  │  └──── DATA[1]: torque_signed = 0x32 (+50)
│  │  │  └─────── DATA[0]: motor_idx = 0
│  │  └────────── CMD: CMD_SET_MOTOR_TORQUE (0x13)
│  └───────────── LENGTH: 1 + 2 = 3 (CMD + 2 data bytes)
└──────────────── SYNC: 0xAA
```

### Board A → Board C: Keypress Bitmask (keys 0, 4, 7 pressed)
```
AA 04 3D 91 00 96
│  │  │  │  │  └─ CHECKSUM: XOR of (04,3D,91,00) = 96
│  │  │  │  └──── DATA[1]: bitmask_hi = 0x00
│  │  │  └─────── DATA[0]: bitmask_lo = 0x91 (bits 0,4,7 set)
│  │  └────────── CMD: CMD_KEYPRESS_BITS (0x3D)
│  └───────────── LENGTH: 1 + 2 = 4
└──────────────── SYNC: 0xAA
```

### Board A → Board C: Heartbeat Ping
Board A sends:
```
AA 01 FF FE
│  │  │  └─ CHECKSUM: 01 ^ FF = FE
│  │  └──── CMD: CMD_PING (0xFF)
│  └─────── LENGTH: 1 + 0 = 1 (CMD byte only)
└────────── SYNC: 0xAA
```
Board C replies:
```
AA 04 FE 00 3C 00 C6
│  │  │  │  │  │  └─ CHECKSUM: 04 ^ FE ^ 00 ^ 3C ^ 00 = C6
│  │  │  │  │  └──── DATA[2]: underrun flag = 0x00
│  │  │  │  └─────── DATA[1]: CPU load = 60% (0x3C)
│  │  │  └────────── DATA[0]: board_id = 0x00 (C)
│  │  └───────────── CMD: CMD_PONG (0xFE)
│  └──────────────── LENGTH: 1 + 3 = 4 (CMD + 3 data bytes)
└─────────────────── SYNC: 0xAA
```

---

## Appendix C: Initialization Sequence (Board A)

1. **Hardware reset** — LCD RST pin pulse
2. **Power supply** — GPIOs 4,5,6,7 all HIGH
3. **SPI bus** — SPI2_HOST @ 10 MHz, MOSI=38, CLK=48, CS=47, DC=39
4. **LVGL port** — spawns dedicated LVGL task, creates display (428×142, RGB565_SWAPPED)
5. **NV3007 raw init** — vendor register sequence + MADCTL 0xA0 (180° rotation)
6. **I²C master** — I2C_NUM_1, SDA=42, SCL=41, 100 kHz
7. **Sound comm** — UART2 init (GPIO42 TX, GPIO41 RX, 460800 baud) + RX task
8. **LED strip** — all 14 LEDs to dim white (50,50,50)
9. **Piano keyboard** — 12-key scan task with bitmask sender callback
10. **Battery monitor** — ADC task on IO1
11. **Motor comm** — UART1 init (GPIO3 TX, GPIO46 RX, 115200 baud) + RX task
12. **Connection monitor** — periodic ping task (UART1 → B, UART2 → C, 1s interval)
13. **Status UI updater** — task updating Board B/C connection indicators at 500ms