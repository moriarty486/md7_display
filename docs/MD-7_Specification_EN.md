# MD-7 — Technical Specification

**Motorised haptic synthesizer, sampler and performance controller**

Two motorised discs you can feel. 258 sounds, your own samples, a drum looper, a sequencer and a turntable — in one pocket-sized instrument.

---

## 1. At a glance

| Specification | Detail |
|---|---|
| **Model** | MD-7 |
| **Instrument type** | Motorised haptic synthesizer, sampler and performance controller |
| **Haptic system** | 2 × 62 mm field-oriented-control (FOC) brushless-motor discs |
| **Playing surface** | 13 keys with LED guidance |
| **Display** | 1.65-inch IPS, 428 × 142 px, 273 PPI |
| **Processing** | 3 × Espressif ESP32-class MCUs (2 × ESP32-S3, 1 × ESP32) |
| **Audio I/O** | Built-in stereo speaker · 3.5 mm stereo headphone/line jack · USB audio |
| **Storage** | microSD / microSDHC / microSDXC |
| **Connectivity** | USB-MIDI, BLE-MIDI 5.0, USB HID, USB audio |
| **Speaker** | 2 × 8 Ω 1 W |
| **Power** | USB-C Power In, 5.0 V DC · 2.0 A (10 W max) |
| **Chassis** | CNC-machined 6061 aluminium, sand-blasted finish |
| **Dimensions** | 176.2 × 107 × 22.2 mm (6.94 × 4.21 × 0.87 in) |
| **Weight** | 540 g (19.05 oz) |

---

## 2. Haptic disc system

The MD-7 replaces conventional encoders with two actively driven, motorised discs. Each disc is a brushless motor under closed-loop field-oriented control, so its feel is defined in firmware rather than by a mechanical detent spring.

| Property | Specification |
|---|---|
| Discs | 2 (M0 left, M1 right) |
| Disc diameter | 62 mm |
| Motor type | 3-phase brushless DC (BLDC), outrunner |
| Commutation | Field-oriented control (FOC) with space-vector PWM |
| Position feedback | One absolute magnetic angle sensor per disc |
| Reference rim | 36-notch reference rim, read by the control loop |
| Control loop rate | 1 kHz |
| Motor drive stage | 2 × 3-phase MOSFET bridges (6 × N-channel MOSFETs per motor), 3-phase gate drivers |
| Motor supply rail | 5 V, derived from the USB-C Power In rail |

The controller actively drives the motor, so it can also detect when a hand slows, holds or back-drives a disc.

---

## 3. Audio

### 3.1 Audio codec

| Property | Specification |
|---|---|
| Codec | Everest Semiconductor ES8388, stereo audio codec |
| Resolution | 24-bit converter architecture |
| Dynamic range | 96 dB |
| Signal-to-noise ratio | 96 dB |
| THD+N | −83 dB |
| Operating format | 48 kHz, 16-bit, stereo PCM |
| Master clock | 12.288 MHz |
| Outputs | OUT1 → headphone jack; OUT2 → speaker amplifiers |
| Volume control | Independent digital + analogue gain per output path |

### 3.2 3.5 mm jack — hardware specification

| Property | Specification |
|---|---|
| Connector | 3.5 mm (1/8″) stereo jack, PJ-342, board-mounted |
| Configuration | TRS — Tip = Left, Ring = Right, Sleeve = Ground |
| Channels | 2 (stereo) |
| Signal source | ES8388 OUT1 headphone amplifier (LOUT1 / ROUT1) |
| Plug detection | Dedicated plug-detect switch line |
| Detected behaviour | Speaker amplifier disabled, headphone volume recalled on insert; speaker volume restored on removal |
| Volume memory | Speaker and headphone levels stored separately and persistently |
| Intended loads | Headphones 16 Ω and above; also usable as a line-level output to a mixer or interface |
| Microphone input | Not available on this jack — microphone capture is via USB |

The jack is a stereo output only. Inserting a plug automatically mutes the built-in speaker and switches to the stored headphone level, so quiet headphone listening never changes the speaker level.

### 3.3 Built-in speaker

| Property | Specification |
|---|---|
| Driver | 2 × 8 Ω, 1 W |
| Channels | 2 (stereo) |
| Amplifier | 2 × NS4150C class-D amplifier |
| Muting | Hardware enable line, driven by plug detection |
| Volume | Separate level from the headphone output |

### 3.4 USB audio

| Property | Specification |
|---|---|
| Port | USB-C Data — a separate port from USB-C Power In |
| Role | USB audio **host** (for a USB speaker or USB microphone) |
| Stream format | 48 kHz, 16-bit stereo PCM |
| Power output | 5 V DC sourced by the MD-7 on the USB-C Data port, 1 A maximum, switchable on/off |
| Microphone capture | USB microphone or audio interface, recorded into a sampler slot |
| Volume control | Volume button control supported |
| Input gain | Adjustable during recording |
| Exclusivity | USB audio host and USB-MIDI device roles are mutually exclusive; switching restarts the sound engine |

### 3.5 Supported audio files

| Property | Specification |
|---|---|
| Container | RIFF / WAVE |
| Encoding | Uncompressed PCM |
| Bit depth | 16-bit |
| Channels | Mono or stereo |
| Sample rate | Any common rate; resampled to 48 kHz by the engine |
| Not supported | MP3, AAC, FLAC, 24/32-bit PCM, compressed WAV |

---

## 4. Processing architecture

The MD-7 uses three independent microcontrollers so that audio, motion and interface work do not compete for time on a single core.

| Subsystem | MCU | Memory | Responsibility |
|---|---|---|---|
| Display & keyboard | ESP32-S3 (N16R8) | 16 MB flash, 8 MB PSRAM | 428 × 142 display, key and button scanning, LED guidance, inter-board coordination |
| Sound engine | ESP32-S3 (N16R8) | 16 MB flash, 8 MB PSRAM | Synthesis, sampling, ES8388 codec control, USB-MIDI / USB-audio, microSD streaming |
| Motion control | ESP32 | 4 MB flash | Dual FOC motor loops, magnetic angle readback |

| Interconnect | Detail |
|---|---|
| Firmware isolation | Each MCU is updated independently, so a sound-engine update cannot disturb motor calibration |
| Wireless | BLE radio on the interface MCU; 2.4 GHz Wi-Fi radio present in hardware |

---

## 5. Display, controls and indicators

| Property | Specification |
|---|---|
| Display | 1.65-inch IPS, 428 × 142 px, 273 PPI, wide viewing angle |
| Playing surface | 13 keys |
| Key size | 18 mm pads |
| Buttons | Fn, AUX1, AUX2, AUX3 |
| Guidance LEDs | 4 beside the AUX buttons (tap / hold / start / stop / record / attention) |
| Illumination | 18 addressable RGB LEDs (WS2812), brightness 0–100 % |

---

## 6. Connectivity

| Interface | Specification |
|---|---|
| USB-C Power In | 5.0 V DC · 2.0 A (10 W max). Power, USB-MIDI, and display and keyboard firmware updates |
| USB-C Data | USB Full-Speed device / host. USB-MIDI, USB audio, USB microphone, sound-engine firmware; supplies 5 V / 1 A to a connected audio device in USB-audio host mode |
| USB-C service port (front) | Motor-controller firmware updates |
| USB-MIDI | Class-compliant, no driver required; channels 1–16; CC 1 and CC 7 |
| USB HID | Mouse wheel (vertical / horizontal) and pointer movement from the discs |
| BLE-MIDI | BLE 5.0; BLE-MIDI and HID mouse combined in a single advertisement |
| BLE range | Approximately 5.0 m in open air |
| Wi-Fi | 2.4 GHz 802.11 b/g/n radio present; not started in current firmware, reserved for future service features |
| microSD | microSD / microSDHC / microSDXC; FAT12/16/32 or exFAT; MBR, GPT or superfloppy layouts |

Only one MIDI transport is active at a time: BLE and USB-MIDI are mutually exclusive, and turning either one off is always permitted.

---

## 7. Power

| Property | Specification |
|---|---|
| Input | USB-C Power In |
| Rating | 5.0 V DC · 2.0 A (10 W maximum) |
| Maximum draw | 2.0 A at 5 V |
| Power switch | None — the instrument starts when a 5 V supply is connected and stops when it is removed |
| Battery | None; external 5 V / 2 A USB-C supply or power bank required |
| Negotiation | A higher-power USB-C charger is safe; the MD-7 negotiates 5 V |
| USB audio power out | 5 V DC on the USB-C Data port, 1 A maximum, switchable on/off |
| Input protection | Active eFuse with inrush limiting and over/undervoltage lockout |

A 5 V / 2 A USB-C power bank makes the MD-7 portable. Sustained high motor torque warms the discs; this is expected behaviour.

---

## 8. Chassis and physical

| Property | Specification |
|---|---|
| Material | 6061 aluminium alloy |
| Manufacturing | CNC machined |
| Finish | Sand-blasted |
| Dimensions (W × D × H) | 176.2 × 107 × 22.2 mm |
| Dimensions (in) | 6.94 × 4.21 × 0.87 in |
| Weight | 540 g / 19.05 oz |
| Display window | 1.65-inch IPS panel, flush with the upper key row |

---

## 9. Environment and care

| Property | Specification |
|---|---|
| Operating environment | Indoor, dry location |
| Thermal note | Let the unit reach room temperature before powering on after cold storage |
| Cleaning | Soft, dry microfibre cloth. No solvents, alcohol or abrasives on the display or discs |
| Magnets | The FOC motors contain strong magnets — keep away from pacemakers, implanted devices, magnetic cards and mechanical watches |
| Moving parts | Keep fingers, hair, jewellery and cables clear of the discs while powered |
| Service | No user-serviceable parts inside |

---

## 10. Firmware

| Property | Specification |
|---|---|
| Update paths | Display and keyboard via USB-C Power In; sound engine via USB-C Data; motors via the front USB-C service port |
| Diagnostics | Factory self-test covering keys, buttons, screen, LEDs, USB, codec, speaker, microSD and motor encoders |
| Settings persistence | Patch, volume and settings are saved as you work and restored after power-off |

---

## 11. Compliance

| Property | Specification |
|---|---|
| Certification | CE-RED and FCC certified |
| Disposal | Contains electronic components; dispose of at an authorised e-waste recycling point. Not household waste |
| Radio | 2.4 GHz BLE and Wi-Fi radio hardware |

---

## 12. Notes

- Specifications may change without notice as firmware and hardware revisions are released.
- Power input figures refer to the USB-C Power In port; the 5 V / 1 A output is delivered on the USB-C Data port in USB-audio host mode. Actual draw depends on volume, LED brightness and motor load.
- Features described reflect the current firmware; updates may change details.
- Dimensions and weight are for the instrument body, excluding cables and packaging.

*Mach Devices · machdevices.com*
