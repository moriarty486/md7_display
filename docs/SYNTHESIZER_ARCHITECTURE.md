# 🎹 Multi-ESP32 Synthesizer — Complete Architecture Plan

## Table of Contents
1. [System Overview](#1-system-overview)
2. [Complete Pin Assignments](#2-complete-pin-assignments)
3. [I²C Bus Architecture](#3-i2c-bus-architecture)
4. [Communication Protocol](#4-communication-protocol)
5. [Software Architecture](#5-software-architecture)
6. [UI Screen Layouts](#6-ui-screen-layouts)
7. [Data Flows](#7-data-flows)
8. [Implementation Phases](#8-implementation-phases)

---

## 1. System Overview

Three ESP32 boards connected by a single shared I²C bus. Board A is the sole I²C master; Boards B and C operate as I²C slaves.

```
┌────────────────────────────────────────────────────────────────┐
│                     SHARED I²C BUS                             │
│   Board A: SDA=IO42, SCL=IO41                                  │
│   Board B: SDA=IO19, SCL=IO18                                  │
│   Board C: SDA=IO39, SCL=IO38                                  │
│   AS5600 Motor 0: SDA/SCl via shared bus                       │
├──────────┬─────────────────────┬──────────────────────────────┤
│          │                     │                               │
│  BOARD A │               BOARD B│                      BOARD C │
│  ESP32-S3│               ESP32 │                     ESP32-S3 │
│  lvgl    │         esp_stock   │          ml_synth_sampler    │
│  _test   │         _idf_foc    │          _example            │
│          │                     │                               │
│  • UI    │               • 2×  │                       • Sound │
│  • 12key│               FOC   │                       Engine  │
│  • LED   │               motor │                       • ES8388│
│  strip   │               • 2×  │                       • SD    │
│  • 142×  │               AS5600│                       card    │
│    428   │               encoder│                      • 5     │
│    LCD   │               • 2×  │                       extra   │
│          │               INA181│                       buttons │
│          │               current│                      • USB   │
│          │               sense │                       MIDI    │
└──────────┴─────────────────────┴──────────────────────────────┘
```

### Board Roles

| Board | Project Name | Role | I²C Address |
|-------|-------------|------|-------------|
| A | `lvgl_test` | UI Master, I²C Bus Master | 0x08 |
| B | `esp_stock_idf_foc` | Motor Controller, I²C Slave | 0x09 |
| C | `ml_synth_sampler_example` | Sound Engine, I²C Slave | 0x0A |

**Board A** scans the 12-key piano keyboard, drives the NV3007 142×428 display via LVGL v9, controls the 14-LED WS2812 strip, monitors battery voltage, and sends commands over I²C to Boards B and C.

**Board B** runs dual FOC motor control with magnetic encoders (AS5600) and current sensing (INA181). It exposes motor position, mode, and torque control via I²C. Motor 0's AS5600 sits on the shared I²C bus; Motor 1's AS5600 occupies a dedicated I²C bus.

**Board C** hosts the complete sound engine: virtual analog subtractive synthesis, 4-operator FM, SF2/WAV sampler, 6-effect chain (reverb, delay, chorus, filter, tremolo, flanger), pattern-based drum machine, multi-track looper, and ES8388 audio codec output. It loads samples from SD card, initializes the ES8388 autonomously at boot, and receives all musical commands via I²C.

---

## 2. Complete Pin Assignments

### 2.1 Board A — Display / UI (`lvgl_test`, ESP32-S3)

```
┌─────────────────────────────────────────────────────────┐
│ POWER SUPPLY                                            │
├──────────────┬──────┬───────────────────────────────────┤
│ 5V_EN_AMP    │ IO4  │ Enable dual NS4150C power supply  │
│ TFT_3V0_EN   │ IO5  │ Enable display 3.0V power supply  │
│ 5V_EN        │ IO6  │ Enable MOSFET driver & WS2811 LED │
│ AVDD_EN      │ IO7  │ Enable ES8388 power supply        │
└──────────────┴──────┴───────────────────────────────────┘
┌─────────────────────────────────────────────────────────┐
│ NV3007 DISPLAY (SPI)                                    │
├──────────────┬──────┬───────────────────────────────────┤
│ CS_DISPLAY   │ IO47 │ Chip select                       │
│ SCL_DISPLAY  │ IO48 │ Serial clock                      │
│ RESET_DISPLAY│ IO40 │ Hardware reset                    │
│ RS_DISPLAY   │ IO39 │ Data/Command select (DC)           │
│ SDA_DISPLAY  │ IO38 │ MOSI data line                    │
└──────────────┴──────┴───────────────────────────────────┘
┌─────────────────────────────────────────────────────────┐
│ PIANO KEYBOARD (12 keys, active-low)                    │
├──────────────┬──────┬───────────────────────────────────┤
│ BUTTON_0     │ IO15 │ C  key                            │
│ BUTTON_1     │ IO16 │ C# key                            │
│ BUTTON_2     │ IO17 │ D  key                            │
│ BUTTON_3     │ IO18 │ D# key                            │
│ BUTTON_4     │ IO9  │ E  key                            │
│ BUTTON_5     │ IO10 │ F  key                            │
│ BUTTON_6     │ IO11 │ F# key                            │
│ BUTTON_7     │ IO12 │ G  key                            │
│ BUTTON_8     │ IO13 │ G# key                            │
│ BUTTON_9     │ IO14 │ A  key                            │
│ BUTTON_10    │ IO21 │ A# key                            │
│ BUTTON_11    │ IO2  │ B  key                            │
└──────────────┴──────┴───────────────────────────────────┘
┌─────────────────────────────────────────────────────────┐
│ WS2812 LED STRIP (14 LEDs)                              │
├──────────────┬──────┬───────────────────────────────────┤
│ WS2812       │ IO8  │ Data line for 14-LED strip        │
└──────────────┴──────┴───────────────────────────────────┘
┌─────────────────────────────────────────────────────────┐
│ SHARED I²C BUS                                          │
├──────────────┬──────┬───────────────────────────────────┤
│ SDA_BUS      │ IO42 │ I²C data to Board B & C           │
│ SCL_BUS      │ IO41 │ I²C clock to Board B & C          │
└──────────────┴──────┴───────────────────────────────────┘
┌─────────────────────────────────────────────────────────┐
│ BATTERY MONITOR                                         │
├──────────────┬──────┬───────────────────────────────────┤
│ VOLTAGE_DET  │ IO1  │ ADC for B+ via 3.3k/1k divider   │
└──────────────┴──────┴───────────────────────────────────┘
┌─────────────────────────────────────────────────────────┐
│ RESERVED / USB DEBUG                                    │
├──────────────┬──────┬───────────────────────────────────┤
│ USB_D-       │ IO19 │ Do not use — USB debug            │
│ USB_D+       │ IO20 │ Do not use — USB debug            │
│ Unused       │ IO0  │ Reserved                          │
│ Unused       │ IO3  │ Reserved                          │
│ Unused       │ 33–37│ Reserved                          │
│ Unused       │ 43–46│ Reserved                          │
│ Unused       │ 49–50│ Reserved                          │
└──────────────┴──────┴───────────────────────────────────┘
```

### 2.2 Board B — Motor Controller (`esp_stock_idf_foc`, ESP32)

```
┌─────────────────────────────────────────────────────────┐
│ SHARED I²C BUS                                          │
├──────────────┬──────┬───────────────────────────────────┤
│ SDA_BUS      │ IO19 │ I²C data to Board A, C, AS5600 M0 │
│ SCL_BUS      │ IO18 │ I²C clock to Board A, C, AS5600 M0│
└──────────────┴──────┴───────────────────────────────────┘
┌─────────────────────────────────────────────────────────┐
│ MOTOR 0 AS5600 ENCODER (on shared I²C bus)              │
├──────────────┬──────┬───────────────────────────────────┤
│ (shared SDA) │ IO19 │ Address 0x36                      │
│ (shared SCL) │ IO18 │                                   │
└──────────────┴──────┴───────────────────────────────────┘
┌─────────────────────────────────────────────────────────┐
│ MOTOR 1 AS5600 ENCODER (dedicated I²C bus)              │
├──────────────┬──────┬───────────────────────────────────┤
│ SDA_1        │ IO23 │ Address 0x36                      │
│ SCL_1        │ IO5  │                                   │
└──────────────┴──────┴───────────────────────────────────┘
┌─────────────────────────────────────────────────────────┐
│ MOTOR 0 CURRENT SENSE (INA181)                          │
├──────────────┬──────┬───────────────────────────────────┤
│ CURRENT0_A   │SENSOR│ INA181 output for Motor 0 A phase │
│              │ _VN  │                                   │
│ CURRENT0_B   │SENSOR│ INA181 output for Motor 0 B phase │
│              │ _VP  │                                   │
└──────────────┴──────┴───────────────────────────────────┘
┌─────────────────────────────────────────────────────────┐
│ MOTOR 1 CURRENT SENSE (INA181)                          │
├──────────────┬──────┬───────────────────────────────────┤
│ CURRENT1_B   │ IO34 │ INA181 output for Motor 1 B phase │
│ CURRENT1_A   │ IO35 │ INA181 output for Motor 1 A phase │
└──────────────┴──────┴───────────────────────────────────┘
┌─────────────────────────────────────────────────────────┐
│ MOTOR 0 PWM OUTPUTS                                     │
├──────────────┬──────┬───────────────────────────────────┤
│ PHASEA0      │ IO32 │ PWM output for Motor 0 A phase    │
│ PHASEB0      │ IO33 │ PWM output for Motor 0 B phase    │
│ PHASEC0      │ IO25 │ PWM output for Motor 0 C phase    │
└──────────────┴──────┴───────────────────────────────────┘
┌─────────────────────────────────────────────────────────┐
│ MOTOR 1 PWM OUTPUTS                                     │
├──────────────┬──────┬───────────────────────────────────┤
│ PHASEA1      │ IO26 │ PWM output for Motor 1 A phase    │
│ PHASEB1      │ IO27 │ PWM output for Motor 1 B phase    │
│ PHASEC1      │ IO14 │ PWM output for Motor 1 C phase    │
└──────────────┴──────┴───────────────────────────────────┘
```

### 2.3 Board C — Audio Engine (`ml_synth_sampler_example`, ESP32-S3)

```
┌─────────────────────────────────────────────────────────┐
│ SD CARD (SPI MODE)                                      │
├──────────────┬──────┬───────────────────────────────────┤
│ SD_DAT_0     │ IO4  │ SPI MISO                          │
│ SD_DAT_1     │ IO5  │ SPI data line 1                   │
│ SD_DAT_2     │ IO6  │ SPI data line 2                   │
│ SD_DAT_3     │ IO9  │ SPI CS                            │
│ SD_CLK       │ IO15 │ SPI clock                         │
│ SD_CMD       │ IO7  │ SPI MOSI                          │
│ SD_DET        │ IO8  │ Card detect switch               │
└──────────────┴──────┴───────────────────────────────────┘
┌─────────────────────────────────────────────────────────┐
│ ES8388 AUDIO CODEC (I²S + I²C)                          │
├──────────────┬──────┬───────────────────────────────────┤
│ DIN          │ IO10 │ I²S data input (from codec)       │
│ SCLK         │ IO11 │ I²S bit clock                    │
│ LRCK         │ IO12 │ I²S word select (LRCLK)           │
│ DOUT         │ IO13 │ I²S data output (to codec)        │
│ MCLK         │ IO14 │ Master clock                      │
│ ES8388_SDA   │ IO21 │ Codec I²C SDA (separate bus)      │
│ ES8388_SCL   │ IO47 │ Codec I²C SCL (separate bus)      │
└──────────────┴──────┴───────────────────────────────────┘
┌─────────────────────────────────────────────────────────┐
│ AMPLIFIER & HEADPHONE                                   │
├──────────────┬──────┬───────────────────────────────────┤
│ AMP_EN       │ IO42 │ CTRL pin for dual NS4150C         │
│ HEADPHONE_DET│ IO41 │ Headphone insertion detect         │
└──────────────┴──────┴───────────────────────────────────┘
┌─────────────────────────────────────────────────────────┐
│ USB (MIDI + DIGITAL AUDIO / PROGRAMMING)                │
├──────────────┬──────┬───────────────────────────────────┤
│ D-           │ IO19 │ USB data minus                    │
│ D+           │ IO20 │ USB data plus                     │
└──────────────┴──────┴───────────────────────────────────┘
┌─────────────────────────────────────────────────────────┐
│ EXTRA BUTTONS (active-low)                              │
├──────────────┬──────┬───────────────────────────────────┤
│ BUTTON_12    │ IO16 │ C (high octave) key              │
│ BUTTON_13    │ IO17 │ Fn (function) key                 │
│ BUTTON_14    │ IO18 │ Aux 1 key                         │
│ BUTTON_15    │ IO48 │ Aux 3 key                         │
│ BUTTON_16    │ IO40 │ Aux 2 key                         │
└──────────────┴──────┴───────────────────────────────────┘
┌─────────────────────────────────────────────────────────┐
│ SHARED I²C BUS                                          │
├──────────────┬──────┬───────────────────────────────────┤
│ SDA_BUS      │ IO39 │ I²C data to Board A & B           │
│ SCL_BUS      │ IO38 │ I²C clock to Board A & B          │
└──────────────┴──────┴───────────────────────────────────┘
```

---

## 3. I²C Bus Architecture

### 3.1 Physical Topology

A single shared I²C bus connects all three boards plus Motor 0's AS5600 encoder. Motor 1 has its own isolated I²C bus. The ES8388 codec on Board C has its own separate I²C bus.

```
                    SHARED I²C BUS
       SDA ───────────────────────────────
       SCL ───────────────────────────────
         │         │          │          │
      Board A   Board B    Board C    AS5600 M0
      (Master)  (Slave)    (Slave)    (addr 0x36)
      addr 0x08 addr 0x09  addr 0x0A
         │
    [IO42/IO41]     [IO19/IO18]  [IO39/IO38]  [shared bus pins]


    DEDICATED I²C BUS (Motor 1 Encoder)
       SDA ─── AS5600 M1 (addr 0x36)
       SCL ───
         │
    [IO23/IO5]    Board B only


    ES8388 I²C BUS (Board C only)
       SDA ─── ES8388 (addr 0x10)
       SCL ───
         │
    [IO21/IO47]   Board C only
```

### 3.2 Address Map

| Device | I²C Address | Bus | Description |
|--------|------------|-----|-------------|
| Board A | **0x08** | Shared | I²C Master — initiates all transactions |
| Board B | **0x09** | Shared | Motor controller slave |
| Board C | **0x0A** | Shared | Sound engine slave |
| AS5600 M0 | **0x36** | Shared | Motor 0 magnetic encoder |
| AS5600 M1 | **0x36** | Dedicated | Motor 1 magnetic encoder (no conflict — separate bus) |
| ES8388 | **0x10** | ES8388 private | Audio codec (Board C only) |

### 3.3 Bus Speed

- Shared I²C bus: **400 kHz** (Fast Mode)
- Dedicated Motor 1 encoder bus: **400 kHz**
- ES8388 bus: **400 kHz** or **100 kHz** (depending on codec requirements)

---

## 4. Communication Protocol

### 4.1 Board A → Board B: Motor Commands

Board B listens at address **0x09**. All commands are master-write; position queries use a write-then-read sequence.

| Command | Bytes Sent | Bytes Received | Description |
|---------|-----------|---------------|-------------|
| `0x10 motor angle_hi angle_lo` | 3 | — | Set motor target angle. `motor`: 0 or 1. `angle`: 0–360° encoded as 12-bit (0–4095) |
| `0x11 motor` | 1 | 2 | Read motor actual angle. Returns `angle_hi angle_lo` (12-bit) |
| `0x12 motor mode` | 2 | — | Set motor mode. `mode`: 0=detent, 1=free-spin, 2=spring-return, 3=virtual-end-stop |
| `0x13 motor torque` | 2 | — | Set motor torque/holding strength. `torque`: 0–255 |
| `0x14 motor detents` | 2 | — | Set number of detent steps per revolution. `detents`: 1–128, 0=continuous |
| `0x15` | 1 | 4 | Read both motor angles at once. Returns `m0_hi m0_lo m1_hi m1_lo` |

**Mode behaviors:**
- **Detent (0):** Motor snaps to nearest detent step; user feels clicks
- **Free-spin (1):** Motor spins freely with configurable damping
- **Spring-return (2):** Motor returns to center (0°) when released
- **Virtual-end-stop (3):** Motor resists beyond min/max angle limits

### 4.2 Board A → Board C: Audio Commands

Board C listens at address **0x0A**. All commands are master-write; status uses write-then-read.

| Command | Bytes Sent | Bytes Received | Description |
|---------|-----------|---------------|-------------|
| `0x30 note velocity` | 3 | — | Note ON. `note`: MIDI 0–127. `velocity`: 0–127 |
| `0x31 note` | 2 | — | Note OFF. `note`: MIDI 0–127 |
| `0x32 preset` | 2 | — | Select sound engine. 0=Analog, 1=FM, 2=Sampler |
| `0x33 param_id value` | 3 | — | Set arbitrary parameter by ID (see table below) |
| `0x34 bpm_hi bpm_lo` | 3 | — | Set BPM. Range 40–300, encoded as 16-bit |
| `0x35 root quality` | 3 | — | Play chord. `root`: MIDI 0–127. `quality`: 0=major, 1=minor, 2=dim, 3=aug |
| `0x36 octave` | 2 | — | Octave offset. Signed byte: -3 to +3 |
| `0x37` | 1 | 7 | Request status. Returns `voices cpu looper drum bpm_hi bpm_lo preset` |
| `0x38 track action` | 3 | — | Looper control. `track`: 0–3. `action`: 0=record, 1=play, 2=stop, 3=overdub, 4=clear |
| `0x39 pattern` | 2 | — | Drum pattern. 0=off, 1–16=pattern number |
| `0x3A` | 1 | — | All notes off (panic) |

**Parameter IDs for `CMD_SET_PARAM` (0x33):**

| ID | Parameter | Range | Description |
|----|-----------|-------|-------------|
| 0x00 | Volume | 0–127 | Master volume |
| 0x01 | FX Type | 0–5 | 0=Reverb, 1=Delay, 2=Chorus, 3=Filter, 4=Tremolo, 5=Flanger |
| 0x02 | FX Mix | 0–127 | Wet/dry mix |
| 0x03 | FX Time | 0–127 | Delay time / reverb decay |
| 0x04 | FX Feedback | 0–127 | Delay feedback / flanger resonance |
| 0x05 | FX Rate | 0–127 | Tremolo LFO / flanger rate |
| 0x06 | Filter Cutoff | 0–127 | Low-pass filter cutoff frequency |
| 0x07 | Filter Resonance | 0–127 | LPF resonance (Q) |
| 0x08 | Motor 0 Assignment | 0–7 | Parameter controlled by Motor 0 disc |
| 0x09 | Motor 1 Assignment | 0–7 | Parameter controlled by Motor 1 disc |
| 0x0A | Arp Mode | 0–3 | 0=off, 1=up, 2=down, 3=up-down |
| 0x0B | Arp Octaves | 1–4 | Arpeggiator octave range |

### 4.3 Board A → Board C: Motor Assignment Table

Both motor discs are freely assignable via the display menu. The assignment is stored as parameter IDs 0x08 (Motor 0) and 0x09 (Motor 1):

| Assignment ID | Parameter Controlled |
|--------------|---------------------|
| 0 | Filter Cutoff |
| 1 | Filter Resonance |
| 2 | FX Mix (of currently selected effect) |
| 3 | FX Time/Rate |
| 4 | Volume |
| 5 | BPM |
| 6 | Arp Rate |
| 7 | None (motor idle) |

When a motor disc is turned, Board A receives the position from Board B, scales it to the assigned parameter's range, and sends `CMD_SET_PARAM` to Board C.

---

## 5. Software Architecture

### 5.1 Board A — Display / UI Master

```
main/
├── CMakeLists.txt
├── idf_component.yml               # lvgl v9, esp_lvgl_port, led_strip
├── synthesizer_app.c               # app_main, init sequence, task creation
├── synthesizer_app.h
├── pin_config.h                    # ALL pin definitions (locked, verified)
│
├── ui/
│   ├── ui_main_screen.c            # Main performance screen (428×142)
│   ├── ui_main_screen.h
│   ├── ui_effects_page.c           # Effects chain configuration page
│   ├── ui_effects_page.h
│   ├── ui_motor_assign_page.c      # Motor assignment menu
│   ├── ui_motor_assign_page.h
│   ├── ui_components.c             # Reusable LVGL widgets
│   ├── ui_components.h
│   ├── ui_styles.c                 # LVGL theme, colors, fonts
│   └── ui_styles.h
│
├── io/
│   ├── piano_keyboard.c            # 12-key GPIO scanning + debounce
│   ├── piano_keyboard.h
│   ├── i2c_master.c                # Shared I²C bus communication
│   ├── i2c_master.h
│   ├── i2c_protocol.h              # Protocol constants (shared across 3 projects)
│   ├── led_manager.c               # WS2812 LED animations
│   ├── led_manager.h
│   └── battery_monitor.c           # ADC battery voltage monitoring
│   └── battery_monitor.h
│
├── audio/
│   ├── note_mapper.c               # Key→MIDI note + octave shift + chord logic
│   ├── note_mapper.h
│   └── synth_state.c               # Global synthesizer parameter state
│   └── synth_state.h
│
└── comm/
    ├── motor_comm.c                 # Board B command interface
    ├── motor_comm.h
    ├── sound_comm.c                 # Board C command interface
    └── sound_comm.h
```

#### Task Architecture

```
app_main()
  │
  ├─► power_init()                    // GPIO4-7 HIGH
  ├─► led_strip_init()                // WS2812 on IO8
  ├─► spi_init()                      // Display SPI bus
  ├─► display_init()                  // NV3007 hardware init + LVGL port
  ├─► i2c_master_init()              // Shared bus on IO42/IO41
  ├─► piano_keyboard_init()          // 12 GPIO inputs
  ├─► battery_monitor_init()         // ADC on IO1
  │
  ├─► xTaskCreate(ui_task)           // LVGL handler (core 0, prio 5)
  ├─► xTaskCreate(button_scan_task)  // 50ms keyboard scan (core 0, prio 4)
  ├─► xTaskCreate(motor_poll_task)   // 50ms motor position poll (core 0, prio 3)
  ├─► xTaskCreate(status_poll_task)  // 200ms audio status poll (core 0, prio 2)
  └─► xTaskCreate(led_animation_task)// LED animation (core 0, prio 3)
```

### 5.2 Board B — Motor Controller

```
esp_stock_idf_foc/
├── CMakeLists.txt
├── sdkconfig
│
└── main/
    ├── main.c                        // Entry, task creation
    ├── pin_config.h                  // Locked motor pin definitions
    ├── motor_controller.c            // Dual FOC motor control (SimpleFOC)
    ├── motor_controller.h
    ├── encoder_as5600.c              // AS5600 magnetic encoder driver
    ├── encoder_as5600.h
    ├── current_sense.c               // INA181 current sensing
    ├── current_sense.h
    ├── i2c_slave.c                   // I²C slave handler (address 0x09)
    ├── i2c_slave.h
    ├── smart_knob.c                  // Detent / spring / free-spin / end-stop modes
    └── smart_knob.h
```

#### Task Architecture

```
app_main()
  │
  ├─► i2c_slave_init()                // Join shared bus as slave 0x09
  ├─► i2c_motor1_init()              // Dedicated bus for Motor 1 AS5600
  ├─► motor0_init()                   // FOC init, AS5600 on shared bus
  ├─► motor1_init()                   // FOC init, AS5600 on dedicated bus
  │
  ├─► xTaskCreate(motor0_loop)       // FOC loop + position update (core 1, prio 6, 20kHz)
  ├─► xTaskCreate(motor1_loop)       // FOC loop + position update (core 1, prio 6, 20kHz)
  └─► xTaskCreate(i2c_command_handler)// Process incoming I²C commands (core 0, prio 4)
```

### 5.3 Board C — Audio Engine

```
ml_synth_sampler_example/
├── CMakeLists.txt
├── sdkconfig
│
└── main/
    ├── main.c                         // Entry, task creation
    ├── pin_config.h                   // Locked audio pin definitions
    ├── sound_engine.c                 // Top-level synth orchestrator
    ├── sound_engine.h
    ├── synth_analog.c                 // Virtual analog subtractive synth
    ├── synth_analog.h
    ├── synth_fm.c                     // 4-operator FM synth
    ├── synth_fm.h
    ├── sampler.c                      // SF2/WAV loader + playback engine
    ├── sampler.h
    ├── voice_manager.c                // 16-voice polyphony allocator
    ├── voice_manager.h
    ├── effects_chain.c                // Reverb, Delay, Chorus, Filter, Tremolo, Flanger
    ├── effects_chain.h
    ├── drum_machine.c                 // Pattern-based drum sequencer
    ├── drum_machine.h
    ├── looper.c                       // Multi-track audio looper
    ├── looper.h
    ├── es8388_driver.c                // ES8388 codec I²C + I²S configuration
    ├── es8388_driver.h
    ├── sdcard_manager.c               // SD card init + SF2/WAV file loading
    ├── sdcard_manager.h
    ├── i2c_slave.c                    // I²C slave handler (address 0x0A)
    ├── i2c_slave.h
    ├── extra_buttons.c                // 5 extra button handlers
    └── extra_buttons.h
```

#### Task Architecture

```
app_main()
  │
  ├─► es8388_init()                    // Initialize ES8388 autonomously at boot
  │     ├── I²C bus init (IO21/IO47)
  │     ├── Codec register configuration
  │     └── I²S peripheral init (IO10–IO14)
  │
  ├─► sdcard_init()                    // Mount SD card, scan for samples
  ├─► voice_manager_init()            // Allocate 16-voice pool
  ├─► effects_chain_init()            // Initialize 6-effect pipeline
  ├─► drum_machine_init()             // Load default patterns
  ├─► looper_init()                   // Allocate 4-track audio buffers
  ├─► i2c_slave_init()                // Join shared bus as slave 0x0A
  ├─► extra_buttons_init()            // 5 GPIO inputs
  │
  ├─► xTaskCreate(audio_render_task)  // I²S audio callback / render (core 1, prio 7, 44.1kHz)
  ├─► xTaskCreate(i2c_command_handler)// Process incoming I²C commands (core 0, prio 4)
  ├─► xTaskCreate(drum_sequencer_task)// Drum pattern sequencer (core 0, prio 3)
  └─► xTaskCreate(extra_buttons_task) // Scan extra buttons (core 0, prio 2)
```

---

## 6. UI Screen Layouts

### WS2812 LED Mapping

Per the hardware specification, the 14 WS2812 LEDs are mapped to buttons as follows:

| LED Index | Connected Button | Button Function |
|-----------|-----------------|-----------------|
| LED 0 | Button 1 | C# key |
| LED 1 | Button 3 | D# key |
| LED 2 | Button 6 | F# key |
| LED 3 | Button 8 | G# key |
| LED 4 | Button 10 | A# key |
| LED 5 | Button 13 | Status indicator (recording/play) |
| LED 6 | Button 12 | Status indicator (BPM pulse) |
| LED 7 | Button 11 | B key |
| LED 8 | Button 9 | A key |
| LED 9 | Button 7 | G key |
| LED 10 | Button 5 | F key |
| LED 11 | Button 4 | E key |
| LED 12 | Button 2 | D key |
| LED 13 | Button 0 | C key |

> **Note:** LEDs 5 and 6 correspond to Button 13 and Button 12 respectively. Since these are on Board C (not Board A's piano), they serve as status indicators. The state of Buttons 12/13 on Board C is read by Board C and reported back to Board A via the status response (`0x37`), allowing Board A to update these LEDs accordingly.

### 6.1 Main Performance Screen

```
┌──────────────────────────────────────────────────────────┐ 428 px
│ ♫ ANALOG ▼    BPM:120 ●●●●      ⚡3.7V          [⚙ MENU]│  Top bar (28px)
├──────────────────────────────────────────────────────────┤
│                                                          │
│  ┌──────────┐  ┌──────────┐  ┌─────────┐ ┌───────────┐  │
│  │  ◐ MOTOR0│  │  ● MOTOR1│  │ CHORD   │ │ OCTAVE    │  │
│  │   45°    │  │   320°   │  │ ON  C M │ │ -1  ◄ ►   │  │  Knobs + settings (48px)
│  │  FILTER  │  │   RES    │  │         │ │           │  │
│  └──────────┘  └──────────┘  └─────────┘ └───────────┘  │
│                                                          │
│  EFFECTS: [REVERB ██░] [DELAY ███] [CHOR █░] [FILT ██]  │  Effect bar (18px)
│                                                          │
│  DRUM: ▶ P4 ████░░░░░░░░ LOOPER: ▣ Trk1 ● RECORDING     │  Drum + Looper (18px)
│                                                          │
│  [⌂]──────────────────────────────────────────[⏻]        │  Bottom nav (12px)
└──────────────────────────────────────────────────────────┘ 142 px tall
```

**Elements description:**
- **Top bar:** Sound engine preset dropdown, BPM with beat indicator, battery voltage, menu button
- **Motor knobs:** Show current angle as arc + numeric degrees, plus currently assigned parameter name
- **Chord toggle:** ON/OFF with key and quality display
- **Octave control:** Current offset with decrement/increment arrows
- **Effect bar:** Horizontal list of enabled effects with mix level bargraphs. Tap to open effects page
- **Drum + Looper:** Pattern number, play/stop indicator, track number, recording status
- **Bottom nav:** Home and power icons

### 6.2 Motor Assignment Page

Accessed via `[⚙ MENU]` → "Motor Assign"

```
┌──────────────────────────────────────────────────────────┐
│ ← BACK          MOTOR ASSIGNMENT              DEFAULTS → │
├──────────────────────────────────────────────────────────┤
│                                                          │
│  MOTOR 0 DISC                          MOTOR 1 DISC      │
│  ┌────────────────────┐               ┌────────────────┐ │
│  │ ● Filter Cutoff    │               │ ● Filter Res   │ │
│  │ ○ Filter Resonance │               │ ○ FX Mix       │ │
│  │ ○ FX Mix           │               │ ○ FX Time      │ │
│  │ ○ FX Time/Rate     │               │ ○ Volume       │ │
│  │ ○ Volume           │               │ ○ BPM          │ │
│  │ ○ BPM              │               │ ○ Arp Rate     │ │
│  │ ○ Arp Rate         │               │ ○ None (idle)  │ │
│  │ ○ None (idle)      │               │                │ │
│  └────────────────────┘               └────────────────┘ │
│                                                          │
│  Turn the motor disc to preview the selected parameter.   │
└──────────────────────────────────────────────────────────┘
```

### 6.3 Effects Configuration Page

```
┌──────────────────────────────────────────────────────────┐
│ ← BACK                   EFFECTS                        │
├──────────────────────────────────────────────────────────┤
│  REVERB   [ON ●] Type: Room ▾  Mix: [███████░░░] 70%    │
│           Decay: [████████░░] 2.3s                       │
│  ─────────────────────────────────────────────────────── │
│  DELAY    [ON ●] Type: Ping ▾  Mix: [████░░░░░░░] 40%   │
│           Time: [██████░░░░] 1/4 note  Fbk: [███░░░░] 30%│
│  ─────────────────────────────────────────────────────── │
│  CHORUS   [ON ●] Type: Warm ▾  Mix: [███░░░░░░░░] 25%   │
│           Rate: 0.8Hz  Depth: [████░░░░░] 40%            │
│  ─────────────────────────────────────────────────────── │
│  FILTER   [ON ●] Type: LPF ▾   Cut: [██████░░░] 2.0kHz  │
│           Res: [████░░░░░░] 0.4  Env: [██░░░░░░░] 20%   │
│  ─────────────────────────────────────────────────────── │
│  TREMOLO  [OFF ○] Type: Sine    Rate: 4.0Hz             │
│           Mix: [░░░░░░░░░░░] 0%                          │
│  ─────────────────────────────────────────────────────── │
│  FLANGER  [OFF ○] Type: Std     Rate: 0.5Hz             │
│           Mix: [░░░░░░░░░░░] 0%   Fbk: 0.3              │
│                                                          │
│  [⌂]──────────────────────────────────────────[⏻]        │
└──────────────────────────────────────────────────────────┘
```

---

## 7. Data Flows

### 7.1 Piano Key Press → Sound Output

```
User presses piano key
        │
        ▼
Board A: piano_keyboard.c scans GPIOs every 50ms
        │
        ├─ Debounce: key must be stable for 2 consecutive reads
        ├─ Detect edge: released→pressed triggers NOTE ON
        │
        ▼
Board A: note_mapper.c
        │
        ├─ Map button index to MIDI base note
        │    (C=60, C#=61, D=62, ..., B=71)
        ├─ Apply octave offset from synth_state
        │    (e.g., octave=-1 → C3=48)
        ├─ If chord mode ON:
        │    ├─ Root = pressed key
        │    ├─ Generate triad (major: +0,+4,+7; minor: +0,+3,+7)
        │    └─ Send 3× CMD_NOTE_ON
        ├─ Else: send 1× CMD_NOTE_ON
        │
        ▼
Board A: sound_comm.c → i2c_master.c
        │
        ├─ I²C write to address 0x0A
        ├─ Packet: [0x30] [note] [velocity]
        │
        ▼
Board C: i2c_slave.c receives command
        │
        ├─ Parse CMD_NOTE_ON
        ├─ Route to sound_engine.c
        │
        ▼
Board C: voice_manager.c
        │
        ├─ Allocate free voice (or steal oldest)
        ├─ Assign note + velocity to voice
        │
        ▼
Board C: synth_analog.c / synth_fm.c / sampler.c
        │
        ├─ Generate waveform (VA: saw/square/triangle + sub osc)
        ├─ Apply filter envelope
        ├─ Apply amplitude envelope
        │
        ▼
Board C: effects_chain.c
        │
        ├─ Process through enabled effects in order:
        │    Filter → Tremolo → Chorus → Flanger → Delay → Reverb
        │
        ▼
Board C: es8388_driver.c → I²S output
        │
        ├─ DMA buffer → ES8388 codec
        ├─ Codec → analog output
        │
        ▼
         ♪ Sound! ♪
```

### 7.2 Motor Disc → Parameter Change

```
User turns motor disc
        │
        ▼
Board B: AS5600 encoder detects angle change
        │
        ├─ motor_controller.c FOC loop runs at 20kHz
        ├─ Updates current motor angle (0–4095)
        │
        ▼
Board A: motor_poll_task runs every 20ms
        │
        ├─ Sends CMD_READ_BOTH_ANGLES (0x15) to Board B
        ├─ Receives [m0_hi m0_lo m1_hi m1_lo]
        ├─ Compares to previous angle → detect delta
        │
        ▼
Board A: motor_comm.c
        │
        ├─ Look up motor assignment from synth_state
        │    (Motor 0 assigned to Filter Cutoff, Motor 1 assigned to Resonance)
        ├─ Scale 12-bit angle to parameter range
        │    (0–4095 → 0–127 for filter cutoff)
        │
        ▼
Board A: sound_comm.c → i2c_master.c
        │
        ├─ I²C write to address 0x0A
        ├─ Packet: [0x33] [param_id] [scaled_value]
        │    e.g., [0x33] [0x06] [85] → Set Filter Cutoff to 85
        │
        ▼
Board C: i2c_slave.c → sound_engine.c
        │
        ├─ Updates parameter in real-time
        ├─ No audio glitch — parameters are interpolated per audio sample
        │
        ▼
Board A: ui_task updates LVGL
        │
        ├─ Knob arc indicator rotates to show new angle
        ├─ Parameter value label updates (e.g., "Cutoff: 2.0kHz")
```

### 7.3 BPM Change → System-Wide Sync

```
User adjusts BPM (via motor disc or on-screen)
        │
        ▼
Board A: synth_state.c updates bpm value
        │
        ├─ sound_comm.c sends CMD_SET_BPM [0x34] [bpm_hi] [bpm_lo] → Board C
        │
        ▼
Board C: Receives BPM
        │
        ├─ Delay line: updates delay time (e.g., dotted 8th = 60/BPM * 3/16 seconds)
        ├─ Arpeggiator: updates step interval (60/BPM / steps_per_beat)
        ├─ Drum machine: updates sequencer tick (60/BPM / 4 for 16th notes)
        ├─ Looper: updates quantization grid
        ├─ Metronome: updates click interval
        │
        ▼
Board A: LED strip pulses on quarter-note beats
        │
        ├─ led_animation_task calculates beat timing from BPM
        ├─ LED 6 (BPM indicator) flashes on each beat
```

---

## 8. Development Environment

### 8.1 ESP-IDF Installation

The active ESP-IDF toolchain is located at:

```
/Users/steve/.espressif/v5.5.3/esp-idf/
```

**Source the environment before building any project:**

```bash
source /Users/steve/.espressif/v5.5.3/esp-idf/export.sh
```

**Build a project (e.g., Board A):**

```bash
cd /Users/steve/VS_Workspace/lvgl_test
source /Users/steve/.espressif/v5.5.3/esp-idf/export.sh
idf.py build
```

**Flash and monitor:**

```bash
# Flash + monitor (default USB port)
idf.py flash monitor

# Flash + monitor (specific port)
idf.py -p /dev/cu.usbmodem* flash monitor
```

**Board-specific project directories:**

| Board | Project Path | I²C Role |
|-------|-------------|----------|
| A | `/Users/steve/VS_Workspace/lvgl_test` | Master (0x08) |
| B | `/Users/steve/VS_Workspace/esp_stock_idf_foc` | Slave (0x09) |
| C | `/Users/steve/VS_Workspace/ml_synth_sampler_example` | Slave (0x0A) |

---

## 9. Implementation Phases

### Phase 1 — Infrastructure & Refactoring (Week 1–2)

**Board A:**
- [ ] Refactor `main/lvgl.c` → modular file structure (ui/, io/, audio/, comm/)
- [ ] Create `pin_config.h` with all verified pin definitions
- [ ] Implement `i2c_master.c` for shared bus on IO42/IO41
- [ ] Create `i2c_protocol.h` with all command/address constants
- [ ] Implement `piano_keyboard.c` with 50ms scan + debounce
- [ ] Implement `battery_monitor.c` with ADC on IO1

**Board B:**
- [ ] Create project skeleton: `CMakeLists.txt`, `sdkconfig`, `main.c`
- [ ] Create `pin_config.h` with motor pin definitions
- [ ] Implement `i2c_slave.c` echo/ACK handler (verify I²C bus works)

**Board C:**
- [ ] Create project skeleton: `CMakeLists.txt`, `sdkconfig`, `main.c`
- [ ] Create `pin_config.h` with audio pin definitions
- [ ] Implement `i2c_slave.c` echo/ACK handler
- [ ] Implement `es8388_driver.c` (autonomous boot init)

### Phase 2 — UI Foundation (Week 2–3)

**Board A:**
- [ ] Build `ui_main_screen.c` — full 428×142 landscape layout
- [ ] Build `ui_effects_page.c` — scrollable effects configuration
- [ ] Build `ui_motor_assign_page.c` — motor assignment radio lists
- [ ] Implement `ui_styles.c` — dark theme, custom fonts
- [ ] Implement screen navigation (button-based page switching)

### Phase 3 — Sound Engine (Week 3–5)

**Board C:**
- [ ] `synth_analog.c` — 2-oscillator subtractive synth
- [ ] `synth_fm.c` — 4-operator FM with configurable algorithms
- [ ] `sampler.c` — SF2/WAV loading from SD card
- [ ] `voice_manager.c` — 16-voice polyphony with smart stealing
- [ ] `effects_chain.c` — all 6 effects in correct order
- [ ] `drum_machine.c` — 16-step pattern sequencer
- [ ] `looper.c` — 4-track looper with quantization
- [ ] I²C command handler integration with all audio commands

### Phase 4 — Motor Control (Week 4–5)

**Board B:**
- [ ] `encoder_as5600.c` — read angle from both encoders
- [ ] `current_sense.c` — INA181 ADC reading
- [ ] `motor_controller.c` — FOC loops for both motors
- [ ] `smart_knob.c` — detent, free-spin, spring-return, end-stop modes
- [ ] Full I²C command handler integration

### Phase 5 — Integration (Week 5–6)

**Full pipeline test:**
- [ ] Press piano key → I²C → Board C → audio output
- [ ] Turn motor disc → I²C read → I²C param set → real-time parameter change
- [ ] BPM change → delay/arpeggio/drum/looper all sync
- [ ] Chord mode: single key → triad playback
- [ ] Octave switch: all keys transpose correctly

### Phase 6 — Polish (Week 6–7)

- [ ] LED strip animations (beat pulse, recording indicator, mode colors)
- [ ] Haptic feedback on motor knobs (detent click feel)
- [ ] Battery voltage display with low-battery warning
- [ ] Preset save/load system (sound + motor assignments)
- [ ] Performance optimization (audio buffer underrun prevention, I²C bus timing)

---

## Appendix A: Shared Protocol Header

```c
// i2c_protocol.h — shared across all three ESP32 projects
#pragma once

/* ── I²C Addresses ─────────────────────────────── */
#define I2C_ADDR_DISPLAY      0x08   // Board A (master)
#define I2C_ADDR_MOTOR        0x09   // Board B
#define I2C_ADDR_AUDIO        0x0A   // Board C
#define I2C_ADDR_AS5600       0x36   // Magnetic encoder

/* ── Board A → Board B Commands ────────────────── */
#define CMD_SET_MOTOR_ANGLE    0x10  // + motor(1) + angle_hi(1) + angle_lo(1)
#define CMD_READ_MOTOR_ANGLE   0x11  // + motor(1) → angle_hi + angle_lo
#define CMD_SET_MOTOR_MODE     0x12  // + motor(1) + mode(1)
#define CMD_SET_MOTOR_TORQUE   0x13  // + motor(1) + torque(1)
#define CMD_SET_MOTOR_DETENTS  0x14  // + motor(1) + detents(1)
#define CMD_READ_BOTH_ANGLES   0x15  // → m0_hi + m0_lo + m1_hi + m1_lo

/* ── Board A → Board C Commands ────────────────── */
#define CMD_NOTE_ON            0x30  // + note(1) + velocity(1)
#define CMD_NOTE_OFF           0x31  // + note(1)
#define CMD_SELECT_PRESET      0x32  // + preset(1)
#define CMD_SET_PARAM          0x33  // + param_id(1) + value(1)
#define CMD_SET_BPM            0x34  // + bpm_hi(1) + bpm_lo(1)
#define CMD_PLAY_CHORD         0x35  // + root(1) + quality(1)
#define CMD_SET_OCTAVE         0x36  // + octave(1) [signed]
#define CMD_REQ_STATUS         0x37  // → 7 bytes status
#define CMD_LOOPER_CTL         0x38  // + track(1) + action(1)
#define CMD_SET_DRUM_PATTERN   0x39  // + pattern(1)
#define CMD_ALL_NOTES_OFF      0x3A  // panic

/* ── Enums ──────────────────────────────────────── */
typedef enum {
    PRESET_ANALOG = 0,
    PRESET_FM,
    PRESET_SAMPLER
} sound_preset_t;

typedef enum {
    MOTOR_MODE_DETENT = 0,
    MOTOR_MODE_FREE_SPIN,
    MOTOR_MODE_SPRING_RETURN,
    MOTOR_MODE_END_STOP
} motor_mode_t;

typedef enum {
    LOOPER_RECORD = 0,
    LOOPER_PLAY,
    LOOPER_STOP,
    LOOPER_OVERDUB,
    LOOPER_CLEAR
} looper_action_t;

typedef enum {
    PARAM_VOLUME = 0x00,
    PARAM_FX_TYPE = 0x01,
    PARAM_FX_MIX = 0x02,
    PARAM_FX_TIME = 0x03,
    PARAM_FX_FEEDBACK = 0x04,
    PARAM_FX_RATE = 0x05,
    PARAM_FILTER_CUTOFF = 0x06,
    PARAM_FILTER_RES = 0x07,
    PARAM_MOTOR0_ASSIGN = 0x08,
    PARAM_MOTOR1_ASSIGN = 0x09,
    PARAM_ARP_MODE = 0x0A,
    PARAM_ARP_OCTAVES = 0x0B
} param_id_t;

typedef enum {
    ASSIGN_FILTER_CUTOFF = 0,
    ASSIGN_FILTER_RES,
    ASSIGN_FX_MIX,
    ASSIGN_FX_TIME,
    ASSIGN_VOLUME,
    ASSIGN_BPM,
    ASSIGN_ARP_RATE,
    ASSIGN_NONE
} motor_assign_t;

typedef enum {
    CHORD_MAJOR = 0,
    CHORD_MINOR,
    CHORD_DIM,
    CHORD_AUG
} chord_quality_t;
```

---

## Appendix B: Complete Button Mapping Summary

| Button | Board | GPIO | I²C Reported | Function |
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
| BTN 12 | C | 16 | Via status 0x37 | C (high octave) |
| BTN 13 | C | 17 | Via status 0x37 | Fn (function) |
| BTN 14 | C | 18 | Via status 0x37 | Aux 1 |
| BTN 15 | C | 48 | Via status 0x37 | Aux 3 |
| BTN 16 | C | 40 | Via status 0x37 | Aux 2 |

---

## Appendix C: ES8388 Initialization Sequence

Board C initializes the ES8388 autonomously at boot. The sequence is:

1. Configure I²C bus (IO21: SDA, IO47: SCL) at 100 kHz
2. Reset ES8388 (write 0x00 to register 0x00, then 0x80)
3. Configure clock source: MCLK from external crystal (12.288 MHz)
4. Configure I²S format: 16-bit, I²S Philips format, slave mode
5. Set sample rate: 44.1 kHz
6. Configure ADC path (line in / mic selection)
7. Configure DAC path (headphone + line out)
8. Set initial volume: -20 dB
9. Enable ES8388 output

Board C does **not** require a start command from Board A; it completes initialization independently.

This architecture plan is now complete and ready for implementation.