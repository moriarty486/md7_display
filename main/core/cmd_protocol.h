/*
 * cmd_protocol.h — shared across all three ESP32 projects
 * Multi-ESP32 Synthesizer Communication Protocol
 *
 * This file defines the I²C address map, command codes, parameter IDs,
 * and enumerations used by Board A (Master), Board B (Motor Controller),
 * and Board C (Sound Engine).
 */
#pragma once

#include <stdint.h>

/* ── I²C Addresses ─────────────────────────────── */
#define I2C_ADDR_DISPLAY      0x08   /* Board A (master) */
#define I2C_ADDR_MOTOR        0x09   /* Board B */
#define I2C_ADDR_AUDIO        0x0A   /* Board C */
#define I2C_ADDR_AS5600       0x36   /* Magnetic encoder */

/* ── Board A → Board B Commands ────────────────── */
#define CMD_SET_MOTOR_ANGLE    0x10  /* + motor(1) + angle_hi(1) + angle_lo(1) */
#define CMD_READ_MOTOR_ANGLE   0x11  /* + motor(1) → angle_hi + angle_lo */
#define CMD_SET_MOTOR_MODE     0x12  /* + motor(1) + mode(1) */
#define CMD_SET_MOTOR_TORQUE   0x13  /* + motor(1) + torque(1) */
#define CMD_SET_MOTOR_DETENTS  0x14  /* + motor(1) + detents(2, big-endian) */
#define CMD_READ_BOTH_ANGLES   0x15  /* → m0_hi + m0_lo + m1_hi + m1_lo */
#define CMD_OCTAVE_SHIFT       0x16  /* Board B→A: + octave(1) [signed int8] */
#define CMD_MOTOR_STATUS       0x17  /* B→A: angles(4), octave, notches(2), signed velocity cdeg/s(4) */
#define CMD_CALIBRATE_ZERO      0x18  /* Board A→B: reset zero-point offset */
#define CMD_SNAP_TO_ZERO        0x19  /* + motor_mask(1): 0x01=M0, 0x02=M1, 0x03=both */
#define CMD_MANUAL_OVERRIDE     0x1A  /* B→A: + motor(1) — user grabbed knob, auto-positioning stopped */
#define CMD_LOOPER_CASCADE      0x1B  /* A→B: + enable(1) — enable/disable M0→M1 cascade */
#define CMD_LOOPER_CASCADE_ACK  0x1C  /* B→A: + enable(1) + ok(1) — cascade state confirmed */
#define CMD_MOTOR_ESTOP         0x1D  /* A→B: immediate latched stop, no payload */
#define CMD_SET_MOTOR_VELOCITY  0x1E  /* + motor(1) + signed centideg/s hi,lo */
#define CMD_DJ_SPIN            0x1F  /* A→B: + motor(1) + on(1) — Board B owns the
                                      * 33 1/3 RPM deck platter spin */
#define CMD_DIAG_MOTOR         0x20  /* A→B: + motor(1) — factory self-test →
                                      * B→A: motor(1)+field_status(1)+healthy(1)
                                      * +angle_cdeg(2)+velocity_cdeg_s(2) */
#define CMD_SET_MOTOR_LIMITS   0x22  /* A→B: + motor(1) + lo_cdeg(2 BE) + hi_cdeg(2 BE)
                                      *  Soft ends for a knob: outside [lo,hi] Board B
                                      *  springs the disc back, so the knob cannot be
                                      *  pushed past them.  lo == hi disables. */
#define CMD_DIAG_MOTOR_DRIVE   0x21  /* A→B: + motor(1) — per-phase winding/drive
                                      * response → B→A: motor(1)+ok_bits(1)+
                                      * resp1(2)+resp2(2)+resp3(2) mrad/s */
#define CMD_PING               0xFF  /* heartbeat ping → Board B replies with CMD_PONG */
#define CMD_PONG               0xFE  /* heartbeat pong → Board B → Board A reply */

/* ── Board A → Board C Commands ────────────────── */
#define CMD_NOTE_ON            0x30  /* + note(1) + velocity(1) */
#define CMD_NOTE_OFF           0x31  /* + note(1) + velocity(1) */
#define CMD_SELECT_PRESET      0x32  /* + preset(1) */
#define CMD_SET_PARAM          0x33  /* + param_id(1) + value(1) */
#define CMD_SET_BPM            0x34  /* + bpm_hi(1) + bpm_lo(1) */
#define CMD_PLAY_CHORD         0x35  /* + root(1) + quality(1) */
#define CMD_SET_OCTAVE         0x36  /* + octave(1) [signed] */
#define CMD_REQ_STATUS         0x37  /* → 7 bytes status */
#define CMD_LOOPER_CTL         0x38  /* + track(1) + action(1) */
#define CMD_SET_DRUM_PATTERN   0x39  /* + pattern(1) */
#define CMD_ALL_NOTES_OFF      0x3A  /* panic */
#define CMD_SET_MUTE           0x3B  /* + mute(1): 0=unmute, 1=mute local notes */
#define CMD_SET_SOUND_FX       0x3C  /* + sound_fx_lo(1) + sound_fx_hi(1) — select sound effect (0-257) */
#define CMD_KEYPRESS_BITS      0x3D  /* + bitmask_lo(1) + bitmask_hi(1) — 12-key bitmask (fire-and-forget) */
#define CMD_BTN_EVENT          0x3E  /* Board C→A: + btn_id(1) + state(1) */
#define CMD_SET_SPEAKER_VOL    0x3F  /* + vol_pct(1): speaker volume 0-100 */
#define CMD_SET_HP_VOL         0x40  /* + vol_pct(1): headphone volume 0-100 */

/* ── SD Card / Sampler File Ops ───────────────── */
#define CMD_SD_LIST              0x41  /* Board A→C: + [path_len(1)+path(N)] relative dir
                                        * (no payload = card root); dirs flagged 0x04 */
#define CMD_SD_MAKE_TEST         0x62  /* Board A→C: no payload — debug: create testdir +
                                        * small test WAVs on the SD card (browser tests) */
#define CMD_SD_LOAD              0x42  /* Board A→C: + bank(1)+preset_idx(1)+fname_len(1)+fname(N) */
#define CMD_SD_LIST_RESP         0x43  /* Board C→A: file listing entry */
#define CMD_SD_LOAD_RESP         0x44  /* Board C→A: + bank(1)+result(1)+preset_cnt(1)+name_len(1)+name(N) */
#define CMD_SD_UNLOAD            0x63  /* Board A→C: + bank(1) — unload WAV bank (frees file + buffers) */
#define CMD_SD_LIST_PRESETS      0x45  /* Board A→C: + fname_len(1)+fname(N) — list SF2 presets */
#define CMD_SD_LIST_PRESETS_RESP 0x46  /* Board C→A: + total(1)+[file_idx(1)+name_len(1)+name(N)...] */
#define CMD_SET_SUSTAIN          0x47  /* Board A→C: + pedal(1): 0=off, 1=on */

/* ── Drum & Sequencer Commands ────────────────── */
#define CMD_DRUM_NOTE          0x48  /* Board A→C: + drum_note(1) + velocity(1) */
#define CMD_SEQUENCER_RUN      0x49  /* Board A→C: + run(1): 0=stop, 1=play */
#define CMD_SEQUENCER_CLEAR    0x4A  /* Board A→C: clear all sequencer events */
#define CMD_BEAT_PULSE         0x4B  /* Board C→A: + step(1) + total_steps(1) — beat sync pulse */
#define CMD_DRUMS_ON           0x4C  /* Board A→C: restore drum voice allocation (no data) */
#define CMD_PITCH_BEND         0x4D  /* Board A→C: + bend_lo(1) + bend_hi(1) — 14-bit pitch bend, centre=8192 */
#define CMD_SET_PATTERN_LEN    0x4E  /* Board A→C: + len(1) — beat hook pattern length */
#define CMD_UART_TEST          0x50  /* Board A→B/C: + seq(2) + payload(N) — echo back as CMD_UART_TEST_ACK */
#define CMD_UART_TEST_ACK      0x51  /* Board B/C→A: + seq(2) + payload(N) — test echo reply */
#define CMD_HP_STATUS          0x52  /* Board C→A: + plugged(1): 1=HP plugged, 0=speaker */
#define CMD_SET_USB_AUDIO      0x53  /* Board A→C: + enabled(1), persist and reboot into USB role */
#define CMD_SET_USB_VOL        0x54  /* Board A→C: + vol_pct(1): USB speaker volume 0-100 */
#define CMD_DJ_LOAD            0x55  /* Board A→C: + deck(1)+fname_len(1)+fname(N) */
#define CMD_DJ_TRANSPORT       0x56  /* Board A→C: + deck(1)+playing(1) */
#define CMD_DJ_MIX             0x57  /* Board A→C: + param(1)+value(1), value 0-100 */
#define CMD_DJ_SCRUB           0x58  /* Board A→C: + deck(1)+signed_delta_cdeg(2) */
#define CMD_DJ_STATUS          0x59  /* A→C request; C→A active mask + frame progress */
#define CMD_DJ_RATE            0x5A  /* Board A→C: + deck(1)+signed_rate_permille(2)
                                      * 1000 = 33 1/3 RPM, negative = reverse,
                                      * 0 = stop (position retained) */
#define CMD_DJ_POS             0x5B  /* Board A→C: + deck(1)+signed_delta_cdeg(4,
                                      * big-endian) — platter travel since the
                                      * last message; the audio position is
                                      * servoed onto the accumulated angle */
/* ── MIDI / USB Out (Board A ⇄ C) ──────────────── */
#define CMD_MIDI_CC            0x62  /* + cc(1) + value(1) — CC to the hosts    */
#define CMD_MIDI_CFG           0x7C  /* + flags(1): bit0 BLE, bit1 USB + channel(1) */
#define CMD_MIDI_HID           0x7D  /* + kind(1) + dx(1,signed) + dy(1,signed) */
#define CMD_MIDI_STATUS_REQ    0x7E  /* A→C: request a status frame               */
#define CMD_MIDI_STATUS        0x7F  /* C→A: + ble(1)+usb(1)+adv(1)+conn(1)+
                                        mounted(1)+ch(1)+notes(2)               */

#define CMD_USB_HEADSET_REPORT 0x5A  /* Board C→A: len(1)+raw HID report+USB volume(1) */
#define CMD_VU_STREAM          0x5C  /* Board A→C: + enabled(1) — start/stop the 30 Hz VU feed */
#define CMD_VU_LEVEL           0x5D  /* Board C→A: + level(1): AMY output peak 0-100 (log-mapped) */
#define CMD_WAVE_STREAM        0x5E  /* Board A→C: + enabled(1) — start/stop the 30 Hz waveform feed */
#define CMD_WAVE_DATA          0x5F  /* Board C→A: 128 signed 8-bit samples (left ch, trigger-aligned) */
#define CMD_SAMPLER_MODE       0x60  /* Board A→C: + enabled(1) + bank(1): 0xFF = last loaded
                                      * SD WAV — note on/off play the sample (file-backed
                                      * PCM, pitched from C4) instead of the AMY patch */
#define CMD_SAMPLER_KIT        0x61  /* Board A→C: + 13×{slot_lo(1),slot_hi(1),bank(1)} = 39 bytes;
                                      * slot 0xFFFF = no slot, bank 0xFF = default bank */

/* ── Beat & Sampler · slot records / waveform / trim ── */
#define CMD_SLOT_SET           0x6A  /* Board A→C: + slot(2) + fname_len(1) + fname(N) — set a slot's
                                      * WAV FILE RECORD (probe header only; NO bank is opened) */
#define CMD_SLOT_SET_RESP      0x6B  /* Board C→A: + slot(2) + ok(1) */
#define CMD_SLOT_LIST_REQ      0x6C  /* Board A→C: no payload — list all populated slot file records */
#define CMD_SLOT_LIST_RESP     0x6D  /* Board C→A: + total(1)+idx(1)+slot(2)+name_len(1)+name(N);
                                      * one frame per populated slot; total=0 = no slot records */
#define CMD_SLOT_BANK_LOAD     0x6E  /* Board A→C: + slot(2) + bank(1) — open the slot's file record
                                      * into a WAV bank; the FULL file name is resolved from
                                      * load_info.json (never sent over the wire) */
#define CMD_SLOT_BANK_LOAD_RESP 0x6F /* Board C→A: + slot(2) + bank(1) + ok(1) */
#define CMD_KIT_GET            0x70  /* Board A→C: no payload — read the key→slot kit from the
                                      * SD manifest (load_info.json is the single truth) */
#define CMD_KIT_GET_RESP       0x71  /* Board C→A: + ok(1) + 13×slot(2); ok=0 = not restored yet */
#define CMD_KIT_SET            0x72  /* Board A→C: + 13×slot(2) — persist the kit into the SD manifest */
#define CMD_KIT_SET_RESP       0x73  /* Board C→A: + ok(1) */
#define CMD_MIC_REC            0x74  /* Board A→C: + action(1): 1=start, 0=stop, 2=status, 3=clear result,
                                      * 4=cancel+delete */
#define CMD_MIC_RESP           0x75  /* Board C→A: + state(1)+level(1)+peak(1)+secs(2)+name_len(1)+name(N) */
#define CMD_SET_MIC_VOL        0x76  /* Board A→C: + gain_pct(1): USB mic input gain 0-100 */
#define CMD_SLOT_PITCH_SET     0x77  /* Board A→C: +slot(2)+semi(1)+cents(1) — base pitch tune (JSON) */
#define CMD_SLOT_PITCH_SET_RESP 0x78 /* Board C→A: +slot(2)+ok(1) */
#define CMD_SLOT_PATCH_ARM      0x79 /* Board A→C: +slot(2) — decode the slot's WAV into a RAM
                                      * PCM preset and arm the patch sampler (polyphonic) */
#define CMD_SLOT_PATCH_ARM_RESP 0x7A /* Board C→A: +slot(2)+ok(1) */
#define CMD_SEQ_NOTE            0x7B /* Board A→C: +step(1)+pattern_len(1)+note(1)+vel(1)
                                      * +dur_steps(1)+target(1)+tag(1)+tag_off(1) — schedule a
                                      * sequencer-page note (target: 0=GM drums, 1=current melodic,
                                      * 2=patch sampler). dur_steps=0 → no note-off (drums). */
/* ── Sequencer track channels (4-track sequencer) ──
 * Each track is an independent sound channel on Board C:
 *   NOTES   — one factory patch per track, played via a per-track synth
 *   SAMPLER — per-key sources (user WAV slot or built-in drum sample) */
#define CMD_SEQ_TRK_SETUP       0x80 /* Board A→C: + track(1) + type(1) + patch_lo(1) + patch_hi(1)
                                      *   type: SEQ_TRACK_NOTES / SEQ_TRACK_SAMPLER */
#define CMD_SEQ_TRK_KIT         0x81 /* Board A→C: + track(1) + 13×{kind(1),val_lo(1),val_hi(1),bank(1)}
                                      *   kind: SEQ_KIT_*; WAV: val=slot, bank; DRUM: val=drum note */
#define CMD_SEQ_TRK_NOTE        0x82 /* Board A→C: + track(1) + on(1) + note(1) + vel(1) */
#define CMD_SEQ_TRK_PARAM       0x83 /* Board A→C: + track(1) + param(1) + value(1)
                                      *   param: SEQ_TRK_PARAM_* */
/* ── Drum Looper per-voice mixer ──
 * Every looper voice owns a dedicated PCM drum synth on Board C, so pitch and
 * pan can be set per voice (AMY only supports them per synth).  Volume stays
 * on the trigger's velocity, scaled here in Board A. */
#define CMD_LOOPER_VOICE_NOTE   0x87 /* Board A→C: + voice(1) + drum_note(1) + vel(1) */
#define CMD_LOOPER_VOICE_FX     0x88 /* Board A→C: + voice(1) + pan(1, 0..127) +
                                      *   pitch(1, semitones +24; 24 = 0) —
                                      *   voice = 0xFF sets the looper-active flag
                                      *   (pan byte: 1 = on, 0 = off) so the shared
                                      *   track-3 sampler only takes the looper FX
                                      *   while the looper page owns it */
/* ── Factory diagnostics (Settings → Diagnostics) ── */
#define CMD_DIAG_CODEC          0x84 /* Board A→C: no payload — codec register readback
                                      *   Board C→A: + ok(1) + 4×{reg(1),val(1)} */
#define CMD_DIAG_TONE           0x85 /* Board A→C: + freq_lo(1)+freq_hi(1)+dur_10ms(1) —
                                      *   speaker test tone on the local DAC
                                      *   Board C→A: + ok(1)+peak_hi(1)+peak_lo(1)+usb(1) */
#define CMD_DIAG_SD             0x86 /* Board A→C: + size_kb(1, 4 KB units, 0=default) —
                                      *   SD read/write speed test with read-back verify
                                      *   Board C→A: + mounted(1)+ok(1)+wr_kbps(2)+
                                      *   rd_kbps(2)+size_kb(2)+verified(1)+free_mb(2) */
/* ── Beat & Sampler · slot info / waveform / trim ── */
#define CMD_SLOT_INFO          0x64  /* Board A→C: + slot_lo(1) + slot_hi(1) — query a slot's WAV info */
#define CMD_SLOT_INFO_RESP     0x65  /* Board C→A: + slot(2)+ok(1)+rate_hz(4)+ch(1)+frames(4)+dur_ms(4)+trim_start(4)+trim_end(4) = 24B */
#define CMD_WAVEFORM           0x66  /* Board A→C: + slot(2) + buckets(1) — request min/max envelope */
#define CMD_WAVEFORM_RESP      0x67  /* Board C→A: + seq(1)+total(1)+n(1)+n×(min,max int8) — streamed chunks */
#define CMD_TRIM_SET           0x68  /* Board A→C: + slot(2) + start(4) + end(4) — save trim range (frames) */
#define CMD_TRIM_SET_RESP      0x69  /* Board C→A: + slot(2) + ok(1) */

#define DJ_MIX_CROSSFADER      0x00
#define DJ_MIX_MASTER          0x01
#define DJ_MIX_EQ_TILT         0x02
#define CMD_ACK_KEYPRESS       0xFD  /* Board C → A: ack for note on/off, + note(1) (legacy, deprecated) */

/* ── Sequencer track channel enums ─────────────── */
#define SEQ_TRK_COUNT     4
#define SEQ_TRK_KEYS      13   /* C4..B4 + C-HIGH */

typedef enum {
    SEQ_TRACK_NOTES = 0,       /* one factory patch per track */
    SEQ_TRACK_SAMPLER = 1,     /* per-key WAV slot / drum sample */
    SEQ_TRACK_OFF = 0xFF       /* release the track's synth (mode exit) */
} seq_track_type_t;

typedef enum {
    SEQ_KIT_NONE = 0,          /* key silent */
    SEQ_KIT_WAV  = 1,          /* val = user WAV slot (258..359), bank = loaded bank */
    SEQ_KIT_DRUM = 2           /* val = GM drum note */
} seq_kit_kind_t;

typedef enum {
    SEQ_TRK_PARAM_ATK = 0,     /* ADSR attack 0..127 */
    SEQ_TRK_PARAM_LPF = 1,     /* low-pass cutoff 0..127 */
    SEQ_TRK_PARAM_HPF = 2,     /* high-pass cutoff 0..127 */
    SEQ_TRK_PARAM_PITCH = 3,   /* reserved (Board A transposes NOTES tracks) */
    SEQ_TRK_PARAM_REL = 4,     /* ADSR release 0..127 */
    SEQ_TRK_PARAM_PAN = 5,     /* pan 0..127, 64 = centre */
    SEQ_TRK_PARAM_VOL = 6      /* track volume 0..127, 127 = full */
} seq_trk_param_t;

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
    MOTOR_MODE_END_STOP,
    /* Click landmarks without a positioning spring: the knob turns freely
     * and rests wherever it is left, but ticks once per detent. */
    MOTOR_MODE_HAPTIC_CLICKS,
    /* Detents with the soft "fine spacing" spring + click model at any
     * count.  The stiff spring law hunts once the cells get small, so a
     * mid-count knob (e.g. 36) needs the fine model to sit still. */
    MOTOR_MODE_FINE_DETENT
} motor_mode_t;

typedef enum {
    LOOPER_RECORD = 0,
    LOOPER_PLAY,
    LOOPER_STOP,
    LOOPER_OVERDUB,
    LOOPER_CLEAR
} looper_action_t;

typedef enum {
    PARAM_VOLUME          = 0x00,
    PARAM_FX_TYPE         = 0x01,
    PARAM_FX_MIX          = 0x02,
    PARAM_FX_TIME         = 0x03,
    PARAM_FX_FEEDBACK     = 0x04,
    PARAM_FX_RATE         = 0x05,
    PARAM_FILTER_CUTOFF   = 0x06,
    PARAM_FILTER_RES      = 0x07,
    PARAM_MOTOR0_ASSIGN   = 0x08,
    PARAM_MOTOR1_ASSIGN   = 0x09,
    PARAM_ARP_MODE        = 0x0A,
    PARAM_ARP_OCTAVES     = 0x0B,
    PARAM_SOUND_C1        = 0x0C,
    PARAM_SOUND_C2        = 0x0D,
    PARAM_VIBRATO         = 0x0E,   /* 0 = off, else vibrato depth */
    PARAM_ADSR_ATTACK     = 0x0F,
    PARAM_ADSR_DECAY      = 0x10,
    PARAM_ADSR_SUSTAIN    = 0x11,
    PARAM_ADSR_RELEASE    = 0x12,
    PARAM_FILTER_TYPE     = 0x13,   /* 0=LP12, 1=LP24, 2=BP, 3=HP */
    PARAM_FILTER_ENV      = 0x14,   /* eg0 → cutoff depth */
    PARAM_FILTER_KBD      = 0x15,   /* key tracking */
    PARAM_FILTER_MOD      = 0x16    /* LFO → cutoff depth */
} param_id_t;

/* ── Semantic aliases for common effect parameters   */
#define I2C_PARAM_MASTER_VOLUME     PARAM_VOLUME
#define I2C_PARAM_REVERB            PARAM_FX_MIX        /* wet/dry for reverb */
#define I2C_PARAM_CHORUS            PARAM_FX_RATE       /* chorus rate */
#define I2C_PARAM_DELAY             PARAM_FX_TIME       /* delay time */
#define I2C_PARAM_FILTER_CUTOFF     PARAM_FILTER_CUTOFF
#define I2C_PARAM_FILTER_RESONANCE  PARAM_FILTER_RES

typedef enum {
    ASSIGN_FILTER_CUTOFF  = 0,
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

typedef enum {
    EFFECT_REVERB = 0,
    EFFECT_DELAY,
    EFFECT_CHORUS,
    EFFECT_FILTER,
    EFFECT_TREMOLO,
    EFFECT_FLANGER
} effect_type_t;

/* ── Sound Effect IDs (for CMD_SET_SOUND_FX) ─────── */
typedef enum {
    /* ── Engine: MultiSawSynth (detuned oscillator stack) ── */
    SOUND_FX_MULTISAW_SAW        = 0,
    SOUND_FX_MULTISAW_SINE       = 1,
    SOUND_FX_MULTISAW_TRIANGLE   = 2,
    SOUND_FX_MULTISAW_SQUARE     = 3,
    /* ── Engine: FmSynth (4-op YM2612-style FM) ── */
    SOUND_FX_FMSYNTH_EPIANO      = 4,
    SOUND_FX_FMSYNTH_BELL        = 5,
    /* ── Engine: ML_EPiano (physical-model timbres) ── */
    SOUND_FX_EPIANO_PIANO        = 6,
    SOUND_FX_EPIANO_STRINGS      = 7,
    /* ── Engine: MultiSawSynth (hybrid patches) ── */
    SOUND_FX_MULTISAW_JUNO_POLY  = 8,
    /* ── Engine: ML_EPiano (physical-model) ── */
    SOUND_FX_EPIANO_FLUTE        = 9,
    /* ── Engine: EasySynth (wavetable / polyphonic) ── */
    SOUND_FX_EASYSYNTH_BRASS     = 10,
    /* ── Engine: ML_EPiano ── */
    SOUND_FX_EPIANO_OCEAN_PAD    = 11,
    /* ── Engine: EasySynth ── */
    SOUND_FX_EASYSYNTH_CLARINET  = 12,
    /* ── Engine: ML_EPiano ── */
    SOUND_FX_EPIANO_WURLI        = 13,
    SOUND_FX_EPIANO_VOX_AHH      = 14,
    /* ── Engine: EasySynth ── */
    SOUND_FX_EASYSYNTH_VIBRAPHONE = 15,
    /* ── Engine: ML_EPiano ── */
    SOUND_FX_EPIANO_ACOUSTIC     = 16,
    /* ── Engine: EasySynth ── */
    SOUND_FX_EASYSYNTH_HARP      = 17,
    /* ── Engine: ML_EPiano ── */
    SOUND_FX_EPIANO_HUMMING      = 18,
    /* ── Engine: MultiSawSynth (aggressive / percussive) ── */
    SOUND_FX_MULTISAW_ROBBO      = 19,
    SOUND_FX_MULTISAW_SHUTTER    = 20,
    SOUND_FX_MULTISAW_SAWSQUARE  = 21,
    /* ── Engine: Organ (tonewheel drawbar engine) ── */
    SOUND_FX_ORGAN_JAZZ          = 22,
    SOUND_FX_ORGAN_FULL          = 23,
    SOUND_FX_ORGAN_SOFT          = 24,
    SOUND_FX_COUNT
} sound_fx_t;
