# Multi-ESP32 Synthesizer System Architecture

## 1. System Overview

**Three ESP32-S3 boards** connected via a shared I²C bus form a modular synthesizer:

| Board | Role | I²C Address | Project Path |
|-------|------|-------------|-------------|
| **A** | Master Controller & Display | 0x08 | `lvgl_test` |
| **B** | Motor Controller (FOC) | 0x09 (slave) | `esp_stock_idf_foc` |
| **C** | Sound Engine | 0x0A (slave) | `ml_synth_sampler_example` |

**I²C Bus Topology:**
- Board A is the **sole master**; B and C are **slaves only**

**Communication flow:**
```
[Piano keys / UI] → Board A → I²C commands → Board B (motors)
                                          → Board C (audio)
[Encoder angles]   ← Board B → I²C reads ← Board A (master)
[Board C status]   ← Board C → I²C reads ← Board A (master)
```

**Development environment:** ESP-IDF v5.5.3

```bash
source /Users/steve/.espressif/v5.5.3/esp-idf/export.sh
```

---

## 2. I²C Protocol

The shared protocol header is `main/i2c_protocol.h` (present in each project). Key definitions:

### Addresses
| Address | Device |
|---------|--------|
| 0x08 | Board A (master) |
| 0x09 | Board B (motor controller) |
| 0x0A | Board C (sound engine) |
| 0x36 | AS5600 magnetic encoder |

### Board A → Board B Commands
| Command | Code | Payload |
|---------|------|---------|
| `CMD_SET_MOTOR_ANGLE` | 0x10 | motor(1) + angle_hi + angle_lo |
| `CMD_READ_MOTOR_ANGLE` | 0x11 | motor(1) → angle_hi + angle_lo |
| `CMD_SET_MOTOR_MODE` | 0x12 | motor(1) + mode(1) |
| `CMD_SET_MOTOR_TORQUE` | 0x13 | motor(1) + torque(1) |
| `CMD_SET_MOTOR_DETENTS` | 0x14 | motor(1) + detents(1) |
| `CMD_READ_BOTH_ANGLES` | 0x15 | → m0_hi + m0_lo + m1_hi + m1_lo |

### Board A → Board C Commands
| Command | Code | Payload |
|---------|------|---------|
| `CMD_NOTE_ON` | 0x30 | note(1) + velocity(1) |
| `CMD_NOTE_OFF` | 0x31 | note(1) |
| `CMD_SELECT_PRESET` | 0x32 | preset(1) |
| `CMD_SET_PARAM` | 0x33 | param_id(1) + value(1) |
| `CMD_SET_BPM` | 0x34 | bpm_hi + bpm_lo |
| `CMD_PLAY_CHORD` | 0x35 | root(1) + quality(1) |
| `CMD_SET_OCTAVE` | 0x36 | octave(1) [signed] |
| `CMD_REQ_STATUS` | 0x37 | → 7 bytes status |
| `CMD_LOOPER_CTL` | 0x38 | track(1) + action(1) |
| `CMD_SET_DRUM_PATTERN` | 0x39 | pattern(1) |
| `CMD_ALL_NOTES_OFF` | 0x3A | panic |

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
- **ESP32-S3** with 3.5" TFT LCD (ILI9488, 320×480, 16-bit parallel interface)
- **WS2812 LED strip** on IO48 (RMT peripheral)
- **Battery** monitoring via ADC (IO1)

### Pin Mapping — Piano Keyboard
| Button | GPIO | Note |
|--------|------|------|
| Shared SDA | 42 | Also used by Board B & C |
| Shared SCL | 41 | Also used by Board B & C |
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

### Software Modules
| Module | File | Responsibility |
|--------|------|----------------|
| I²C Master | `i2c_master.c` | All master-mode I²C transactions on IO18/IO19 |
| Piano Keyboard | `piano_keyboard.c` | 50ms scan/debounce, note-on/off events |
| Motor Communication | `motor_comm.c` | Send motor commands, read encoder angles |
| Sound Communication | `sound_comm.c` | Send audio commands, read Board C status |
| Note Mapper | `note_mapper.c` | Keyboard note → MIDI note number mapping |
| UI Main Screen | `ui_main_screen.c` | Main performance/settings view |
| UI Effects Page | `ui_effects_page.c` | Scrollable effects configuration |
| UI Motor Assign | `ui_motor_assign_page.c` | Motor knob parameter assignment |
| UI Components | `ui_components.c` | Shared UI widgets |
| UI Styles | `ui_styles.c` | Dark theme, custom fonts |
| Synthesizer App | `synthesizer_app.c` | Top-level application orchestration |
| Synth State | `synth_state.c` | Global synthesizer state management |
| Battery Monitor | `battery_monitor.c` | ADC reading + fuel gauge |
| I²C Connection | `i2c_connection_monitor.c` | Health monitoring of slave devices |

---

## 4. Board B — Motor Controller

### Hardware
- **2× BLDC motors** with AS5600 magnetic encoders
- **Motor 0 encoder** — read locally
- **Motor 1 encoder** — read locally
- **INA181 current sense** amplifiers on ADC channels

### Pin Mapping
| Signal | GPIO | Notes |
|--------|------|-------|
| Shared SDA | 17 | Also used by Board A & C |
| Shared SCL | 16 | Also used by Board A & C |
| M0 Encoder SDA | 19| Dedicated bus |
| M0 Encoder SCL | 18 | Dedicated bus |
| M1 Encoder SDA | 5 | Dedicated bus |
| M1 Encoder SCL | 23 | Dedicated bus |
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
| `i2c_slave_b.c` | I²C slave at 0x09 on I2C_NUM_0, receives commands from Board A |
| `main.cpp` | FOC loop tasks for both motors using `esp_simplefoc` library |
| `motor_controller.c` (planned) | Smart knob modes: detent, free-spin, spring-return, end-stop |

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
- **5 auxiliary buttons** for extended control (read via Board C GPIO, reported in status 0x37)

### Pin Mapping
| Signal | GPIO | Notes |
|--------|------|-------|
| Shared SDA | 39 | Shared I²C bus Also used by Board A & B | 
| Shared SCL | 38 | Shared I²C bus Also used by Board A & B |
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
| `i2c_slave_c.c` | I²C slave at 0x0A, receives audio commands from Board A |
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

---

## 6. UI/UX Design (Board A)

### Main Screen (428×142 landscape on 3.5" 320×480 TFT)
- **Piano keyboard** visualization (highlighted notes)
- **Current preset** display (Analog / FM / Sampler)
- **BPM** readout with tap-tempo
- **Octave** indicator (+/- buttons)
- **Navigation buttons:** Effects, Motor Assign, Settings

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
- **Monitoring:** ADC on IO1 + MAX17048 fuel gauge on I²C
- **Low-battery warning** displayed on main screen at < 3.4V
- Each board has independent power regulation; power domain separation prevents motor noise from coupling into audio

---

## 8. Implementation Phases

### Phase 1 — Infrastructure & Refactoring (Week 1–2)
**Board A:**
- [ ] Refactor `main/lvgl.c` → modular file structure
- [ ] Implement `i2c_master.c` for shared I²C bus
- [ ] Implement `piano_keyboard.c` with 50ms scan + debounce
- [ ] Implement `battery_monitor.c`

**Board B:**
- [ ] Project skeleton, `i2c_slave.c` echo/ACK handler
- [ ] Verify I²C bus communication

**Board C:**
- [ ] Project skeleton, `i2c_slave.c` echo/ACK handler
- [ ] Implement `es8388_driver.c` autonomous boot init

### Phase 2 — UI Foundation (Week 2–3)
- [ ] `ui_main_screen.c` — landscape layout
- [ ] `ui_effects_page.c` — scrollable effects configuration
- [ ] `ui_motor_assign_page.c` — motor assignment lists
- [ ] `ui_styles.c` — dark theme, custom fonts
- [ ] Screen navigation (button-based page switching)

### Phase 3 — Sound Engine (Week 3–5)
- [ ] `synth_analog.c` — 2-oscillator subtractive synth
- [ ] `synth_fm.c` — 4-operator FM
- [ ] `sampler.c` — SF2/WAV from SD card
- [ ] `voice_manager.c` — 16-voice polyphony
- [ ] `effects_chain.c` — 6-effect DSP chain
- [ ] `drum_machine.c` — 16-step sequencer
- [ ] `looper.c` — 4-track looper
- [ ] Full I²C command handler integration

### Phase 4 — Motor Control (Week 4–5)
- [ ] Dual FOC loops (esp_simplefoc)
- [ ] Smart knob modes: detent, free-spin, spring-return, end-stop
- [ ] Full I²C command handler integration

### Phase 5 — Integration (Week 5–6)
- [ ] Piano key → I²C → Board C → audio output
- [ ] Motor disc turn → I²C read → I²C param set → real-time parameter change
- [ ] BPM → delay/arpeggio/drum/looper sync
- [ ] Chord mode + octave transpose

### Phase 6 — Polish (Week 6–7)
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
| BTN 12 | C | 16 | Status 0x37 | C (high octave) |
| BTN 13 | C | 17 | Status 0x37 | Fn (function) |
| BTN 14 | C | 18 | Status 0x37 | Aux 1 |
| BTN 15 | C | 48 | Status 0x37 | Aux 3 |
| BTN 16 | C | 40 | Status 0x37 | Aux 2 |