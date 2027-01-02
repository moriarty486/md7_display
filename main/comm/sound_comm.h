/*
 * sound_comm.h — UART Communication to Sound Engine (Board C)
 */
#pragma once
#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Initialize UART link to Board C for synth commands.
 *  Uses UART2 (private bus).  TX=GPIO42, RX=GPIO41. */
esp_err_t sound_comm_init(void);

/**
 * Send a framed command to Board C (fire‑and‑forget).
 *
 * @param cmd    Command byte (from md7_protocol.h)
 * @param data   Payload bytes (may be NULL if len == 0)
 * @param len    Number of payload bytes
 * @return ESP_OK on success
 */
esp_err_t sound_comm_send(uint8_t cmd, const uint8_t *data, size_t len);

/** Fire-and-forget send — no flush, no wait, for high-frequency commands. */
esp_err_t sound_comm_send_fast(uint8_t cmd, const uint8_t *data, size_t len);

/** The screen mirror's frames (CMD_HOST_RSP_PART data).  Call only after
 *  sound_comm_line_idle(): it goes straight into the UART FIFO, and doesn't
 *  count as traffic for sound_comm_line_idle. */
esp_err_t sound_comm_send_mirror(const uint8_t *data, size_t len);

/** True when nothing is waiting or on the wire to Board C and nothing else
 *  was sent in the last quiet_us, so a frame sent now delays nobody. */
bool sound_comm_line_idle(int64_t quiet_us);

/** Send a MIDI Note-On to the sound engine.
 *  note: 0–127, velocity: 0–127. */
esp_err_t sound_comm_note_on(uint8_t note, uint8_t velocity);

/** Send a MIDI Note-Off to the sound engine. */
esp_err_t sound_comm_note_off(uint8_t note, uint8_t velocity);

/**
 * Fire‑and‑forget 12-key bitmask to Board C (maximises response time).
 * Bit 0 = key 1 (C4), bit 11 = key 12 (B4).  1 = pressed, 0 = released.
 * Board C XORs with previous mask and fires note on/off for each changed bit.
 *
 * @param mask  16-bit bitmask of currently pressed piano keys
 * @return ESP_OK on successful transmission
 */
esp_err_t sound_comm_send_keypress_bits(uint16_t mask);

/** Send a single note-on or note-off with absolute MIDI note number.
 *  Use CMD_NOTE_ON / CMD_NOTE_OFF.  Fire-and-forget (no ACK). */
esp_err_t sound_comm_send_note(uint8_t cmd, uint8_t note, uint8_t velocity);

/** Set a synthesis parameter (register-based). */
esp_err_t sound_comm_set_param(uint8_t param_id, uint8_t value);

/** Select a sound effect preset on Board C (0-257, maps to AMY patches).
 *  Sends CMD_SET_SOUND_FX with 2-byte little-endian ID. */
esp_err_t sound_comm_set_sound_fx(uint16_t fx_id);

/** Enable/disable SD sampler mode on Board C: while enabled, note on/off
 *  play the file-backed WAV of SD bank `bank` (0-3, 0xFF = last loaded)
 *  pitched from C4 instead of the AMY patch. */
esp_err_t sound_comm_set_sampler_mode(bool on, uint8_t bank, bool keytrack);

/** Kit map (CMD_SAMPLER_KIT): 13 entries for C4..C-HIGH — the FX slot
 *  and WAV bank each key plays.  slot 0xFFFF = no slot, bank 0xFF =
 *  the default (last loaded) bank.  Both arrays need 13 entries. */
esp_err_t sound_comm_set_sampler_kit(const uint16_t *slots, const uint8_t *banks);

/** Request the current CPU load / underrun flag from Board C. */
esp_err_t sound_comm_get_status(uint8_t *cpu_load_pct, uint8_t *underrun);

/** Mute / unmute audio output. */
esp_err_t sound_comm_set_mute(bool mute);

/**
 * Send sustain pedal state (MIDI CC64).
 * @param on  true = pedal down, false = pedal up
 */
esp_err_t sound_comm_set_sustain(bool on);

/** Play a 3-note chord via individual Note-On commands.
 *  root: 0=C, 1=C#, ..., 11=B
 *  quality: 0=Maj, 1=Min, 2=Dim, 3=Aug
 *  octave: octave shift applied to root (e.g. 0=C4, +1=C5)
 *  velocity: MIDI velocity 0-127                         */
esp_err_t sound_comm_play_chord(uint8_t root, uint8_t quality,
                                int8_t octave, uint8_t velocity);

/** Stop a 3-note chord via individual Note-Off commands.
 *  Must match the last root/quality sent to play_chord.    */
esp_err_t sound_comm_stop_chord(uint8_t root, uint8_t quality, int8_t octave);

/** Play a chord from explicit semitone intervals (chord machine).
 *  base_note: absolute MIDI note of the chord root (0-127, clamped 0-115),
 *  intervals: semitone offsets from the root (max 6), velocity: 0-127. */
esp_err_t sound_comm_play_chord_notes(uint8_t base_note, const int8_t *intervals,
                                      uint8_t count, uint8_t velocity);

/** Stop a chord played via play_chord_notes — same base/intervals. */
esp_err_t sound_comm_stop_chord_notes(uint8_t base_note, const int8_t *intervals,
                                      uint8_t count);

/** Set speaker output volume on Board C (ES8388 ROUT2/LOUT2).
 *  pct: 0–100                                            */
esp_err_t sound_comm_set_speaker_vol(uint8_t pct);

/** Set headphone output volume on Board C (ES8388 ROUT1/LOUT1).
 *  pct: 0–100                                            */
esp_err_t sound_comm_set_hp_vol(uint8_t pct);

/** Speaker + headphones together (Settings → Dual Out).
 *  true  = the speaker amp stays on and OUT2 is driven alongside OUT1 while
 *          headphones are plugged;
 *  false = the default exclusive speaker-or-headphone behaviour. */
esp_err_t sound_comm_set_dual_out(bool enabled);

/** Set USB speaker volume on Board C. pct: 0–100.  State only: the UAC
 *  feature-unit volume is fixed at full scale; this value is reported for
 *  the inline headset buttons. */
esp_err_t sound_comm_set_usb_vol(uint8_t pct);

/** Set one source's linear output gain on Board C (Q15: 0 = silence,
 *  0x7FFF = unity).  source: SRC_GAIN_SYNTH (buses 0-3) or SRC_GAIN_DECK
 *  (Turntable deck bus).  The hardware output stage stays at full scale. */
esp_err_t sound_comm_set_source_gain(uint8_t source, uint16_t gain_q15);

/** Set USB mic input gain on Board C (software capture gain, 0..4x).
 *  pct: 0–100; 50 = 2x (board default). */
esp_err_t sound_comm_set_mic_vol(uint8_t pct);

/** True while Board C reports an active USB audio stream. */
bool sound_comm_usb_audio_is_streaming(void);

/** True while Board C has detected a USB audio device and is bringing its
 *  stream up (status 9 = loading). The active output is still the local
 *  speaker/headphones until the stream starts. */
bool sound_comm_usb_audio_is_loading(void);

/** Persist Board C USB host audio mode and reboot it into the selected role. */
esp_err_t sound_comm_set_usb_audio(bool enabled);

/** Board C's Data port in update (console) mode: 1 parks the USB-audio host
 *  and USB-MIDI roles so the USB-Serial-JTAG console the web updater flashes
 *  appears, 0 returns to the saved role.  Board C restarts on a change; the
 *  saved roles are untouched.  Sent by Settings -> Firmware. */
esp_err_t sound_comm_usb_update_mode(bool enabled);

/** Latest USB-audio host state reported by Board C in its PONG.
 *  status: 0=disabled, 1=waiting, 2=streaming, 3=unsupported,
 *  4=init-error, 5=open-error, 6=start-error, 7=transfer-error,
 *  8=write-error, 9=loading (device attached, stream starting);
 *  error is the last USB host error code (0 = none). */
void sound_comm_get_usb_status(uint8_t *status, uint16_t *error);

/* ── Factory diagnostics (Settings → Diagnostics) ── */

#define SOUND_DIAG_CODEC_REGS  4

/** Ask Board C to read back its ES8388 register set (CMD_DIAG_CODEC).
 *  The reply arrives asynchronously — poll with sound_comm_poll_diag_codec(). */
esp_err_t sound_comm_diag_codec(void);

/** Ask Board C to play a factory test tone on the local speaker path
 *  (CMD_DIAG_TONE).  Acked after the tone finishes with the rendered peak. */
esp_err_t sound_comm_diag_tone(uint16_t freq_hz, uint16_t duration_ms);

/** Poll for a codec readback reply.  Returns true once; regs_vals receives
 *  up to SOUND_DIAG_CODEC_REGS {reg, value} pairs (count = pairs stored). */
bool sound_comm_poll_diag_codec(bool *ok, uint8_t *regs_vals, uint8_t *count);

/** Poll for a test-tone result: ok = both channel phases rendered above
 *  silence, peak = highest rendered |sample| peak (0..32767),
 *  usb_streaming = Board C was streaming USB audio (the tone still played
 *  locally), attempts = how many full left+right sequences ran,
 *  peak_left/peak_right = the per-channel rendered peaks (the tone plays
 *  left alone, then right alone). */
bool sound_comm_poll_diag_tone(bool *ok, uint16_t *peak, bool *usb_streaming,
                               uint8_t *attempts, uint16_t *peak_left,
                               uint16_t *peak_right);

/** Ask Board C to run the factory SD speed test (CMD_DIAG_SD): writes a
 *  pattern file, reads it back verifying it, and deletes it again.
 *  size_kb is sent as a 16-bit KB count; 0 requests Board C's default
 *  (1 MB). Acked once the test completes (~1-2 s) — poll with
 *  sound_comm_poll_diag_sd(). */
esp_err_t sound_comm_diag_sd(uint16_t size_kb);

/** Poll for an SD test result: mounted = card detected, ok bits (1 = write,
 *  2 = read completed), wr_kbps/rd_kbps = throughput, size_kb = file size
 *  used, verified = read-back content matched, free_mb = free space. */
bool sound_comm_poll_diag_sd(bool *mounted, uint8_t *ok, uint16_t *wr_kbps,
                             uint16_t *rd_kbps, uint16_t *size_kb,
                             uint8_t *verified, uint16_t *free_mb);

/** Send a 14-bit pitch bend to Board C.
 *  value: 0..16383, centre = 8192 (no bend), ±2 semitones full range. */
esp_err_t sound_comm_pitch_bend(uint16_t value);

/**
 * Send a heartbeat ping to Board C (CMD_PING, 0xFF).
 * Returns ESP_OK if UART link is up.
 */
esp_err_t sound_comm_ping(void);

/** Enable/disable Board C's ~50 Hz VU level stream (5-byte frames).
 *  Board C stops sending immediately when disabled. */
esp_err_t sound_comm_set_vu_stream(bool on);

/** Latest VU level reported by Board C (0-100). */
uint8_t sound_comm_get_vu_level(void);

/** Enable/disable Board C's ~50 Hz waveform stream (128 samples/frame). */
esp_err_t sound_comm_set_wave_stream(bool on);

/** Copy the latest waveform frame (signed 8-bit samples).  Returns the
 *  number of samples copied, or 0 if no (stable) frame is available. */
uint8_t sound_comm_get_waveform(int8_t *dst, uint8_t max_len);

/* ── Stream/link diagnostics ── */
/** Waveform frames received since boot (fresh-frame detector). */
uint32_t sound_comm_get_wave_gen(void);
/** RX checksum failures since boot (link integrity). */
uint32_t sound_comm_get_csum_errors(void);

/**
 * Check if Board C is alive (PONG received within last 2 seconds).
 *
 * @return true if a CMD_PONG response was received recently
 */
/** Ask Board C for its firmware version (CMD_FW_VERSION).  The reply is
 *  decoded by the RX task; poll it with sound_comm_get_fw_version(). */
esp_err_t sound_comm_dj_reanchor(uint8_t deck);

esp_err_t sound_comm_fw_version_req(void);

/** Copy Board C's firmware version as {major, minor, patch}.
 *  @return false if no reply has arrived since the last request. */
bool sound_comm_get_fw_version(uint8_t out[3]);

bool sound_comm_is_alive(void);

/**
 * Get cached Board C status (CPU load % and underrun flag).
 * Values are updated on every PONG response from the 250ms ping cycle
 * and on explicit REQ_STATUS responses.
 *
 * @param cpu_load_pct  [out] CPU load 0–100, NULL to ignore
 * @param underrun      [out] 1 if underrun occurred, 0 if clean, NULL to ignore
 */
void sound_comm_get_cached_status(uint8_t *cpu_load_pct, uint8_t *underrun);

/** Get the latest Board C DJ playing bitmask and PONG update generation. */
void sound_comm_get_dj_status(uint8_t *playing_mask, uint32_t *generation);

/** Headphone plugged flag — updated by CMD_HP_STATUS frames from Board C. */
extern bool s_hp_plugged;

/** SD card socket switch (Board C IO8) — CMD_SD_STATUS frames.  True while
 *  Board C reports a card seated and mounted; the generation increments on
 *  every insert/removal so a poller can tell a change from the heartbeat. */
bool sound_comm_sd_card_present(void);
uint32_t sound_comm_sd_status_generation(void);

/* ── SD Card File Operations ─────────────────── */

/** Filename buffer: up to 120 bytes plus NUL, within the 128-byte UART payload. */
#define SD_FILENAME_MAX  121

/** Most entries of one folder listing Board A keeps.  Board C sends a folder
 *  in pages (MD7_SD_LIST_PAGE), and Board A collects them up to this many;
 *  255 keeps the modes' uint8_t counters valid. */
#define SD_RESP_QUEUE_MAX  255

/** A single SD file entry */
typedef struct {
    char     name[SD_FILENAME_MAX];
    uint8_t  flags;    /* bit0=wav, bit1=sf2, bit2=dir, bit3=mp3 */
    uint8_t  name_len;
} sd_file_info_t;

/**
 * Request a directory listing from Board C's SD card.
 * The response arrives asynchronously via CMD_SD_LIST_RESP frames.
 * Call sound_comm_poll_sd_response() to collect entries.
 *
 * @param path  Relative directory ("dir/sub"), NULL/"" = card root
 * @return ESP_OK if the request was sent
 */
esp_err_t sound_comm_sd_request_list(const char *path);

/** A zeroed list of SD_RESP_QUEUE_MAX entries, in PSRAM when there is some.
 *  NULL if memory is exhausted.  Never freed: each mode keeps one. */
sd_file_info_t *sound_comm_sd_alloc_list(void);

/** Drop incomplete or pending SD responses before a mode takes queue ownership. */
void sound_comm_sd_discard_responses(void);

/**
 * Request Board C to load a sample file into a WAV bank (streamed from
 * SD — pick a bank up to 15; banks 0/1 are the DJ decks, 2..14 the kit).
 *
 * @param bank        WAV bank index (0-15)
 * @param filename    Root-directory file name (e.g. "Kick.wav")
 * @param preset_idx  For SF2: file-order phdr index to load (0 for WAV)
 * @return ESP_OK if the request was sent
 */
esp_err_t sound_comm_sd_load(uint8_t bank, const char *filename, uint8_t preset_idx);

/** Unload a WAV bank on Board C — closes its stream file handle and frees
 *  the PSRAM buffers.  Empty/failed banks are a no-op. */
esp_err_t sound_comm_sd_unload(uint8_t bank);

/** Load a root-directory WAV file into DJ deck 0 or 1. */
esp_err_t sound_comm_dj_load(uint8_t deck, const char *filename);

/** Start/restart or stop DJ deck 0 or 1. */
esp_err_t sound_comm_dj_transport(uint8_t deck, bool playing);

/** Set DJ crossfader, master, or EQ tilt to a value from 0 to 100. */
esp_err_t sound_comm_dj_mix(uint8_t param, uint8_t value);

/** Scrub a deck by signed physical platter centidegrees. */
esp_err_t sound_comm_dj_scrub(uint8_t deck, int16_t delta_centidegrees);

/** Varispeed a deck to follow the platter: 1000 = 33 1/3 RPM (native),
 *  negative = play backwards, 0 = stop and hold the file position. */
esp_err_t sound_comm_dj_rate(uint8_t deck, int16_t rate_permille);

/** Raw platter shaft report relayed to Board C: the platter's absolute
 *  angle (degrees) and Board B's observer rate (deg/s), same units and
 *  cadence as CMD_SHAFT_TELEMETRY.  Board C derives the deck rate, the stop
 *  dwell/crawl and the disc→file position servo from it. */
esp_err_t sound_comm_dj_shaft(uint8_t deck, float angle_deg, float rate_deg_s);

/** Get cached source-frame progress for both decks. */
void sound_comm_get_dj_progress(uint32_t current_frame[2],
                                uint32_t total_frames[2],
                                uint32_t *generation);

/** Source sample rate of a deck's file in Hz (0 = not loaded). */
uint32_t sound_comm_get_dj_sample_rate(uint8_t deck);

/** Count of CMD_DJ_SHAFT frames sent — the Turntable's shaft-relay rate.
 *  Verifies the fast shaft relay is running at Board B's frame rate. */
uint32_t sound_comm_get_dj_shaft_count(void);

/** Request an immediate two-deck progress snapshot. */
esp_err_t sound_comm_dj_request_status(void);

/* ── Beat & Sampler · slot info / waveform / trim ── */

/** Slot info snapshot (CMD_SLOT_INFO_RESP). */
typedef struct {
    uint16_t slot;
    bool     ok;          /* slot tracked / has a file */
    uint32_t rate_hz;     /* 0 when unknown */
    uint8_t  channels;    /* 1 = mono, 2 = stereo */
    uint32_t frames;      /* whole-file length */
    uint32_t duration_ms; /* whole-file length */
    uint32_t trim_start;  /* playback range [start, end) in frames… */
    uint32_t trim_end;    /* …end 0 = to end of file */
    int8_t   pitch_semi;  /* base pitch tune: semitones -24..+24 */
    int8_t   pitch_cents; /* base pitch tune: cents -100..+100 */
} sound_comm_slot_info_t;

/** Request info for one slot from Board C (async; poll below). */
esp_err_t sound_comm_slot_info_req(uint16_t slot);

/** Collect a slot-info response.  false = none pending. */
bool sound_comm_poll_slot_info(sound_comm_slot_info_t *out);

/** Save a slot's base pitch tune (CMD_SLOT_PITCH_SET) — persisted in
 *  Board C's load_info.json pitch section (single source of truth). */
esp_err_t sound_comm_slot_pitch_set(uint16_t slot, int8_t semi, int8_t cents);

/** Collect the pitch-save ack.  false = none pending. */
bool sound_comm_poll_slot_pitch_ack(uint16_t *slot, bool *ok);

/** Max buckets for the waveform envelope. */
#define SOUND_COMM_WF_MAX_BUCKETS 240

/** Request a min/max envelope for a slot (chunked responses; poll below). */
esp_err_t sound_comm_request_waveform(uint16_t slot, uint8_t buckets);

/** Read waveform assembly state.  `ready`/`failed` are level flags
 *  (a new request clears both; failed also latches on timeout).
 *  The arrays are valid when `ready`.  Returns ready||failed. */
bool sound_comm_waveform_poll(const int8_t **min, const int8_t **max,
                              uint8_t *buckets, bool *ready, bool *failed);

/** True while a waveform request is awaiting Board C's response (Board C
 *  scans the SD in its UART task and cannot answer heartbeats meanwhile). */
bool sound_comm_waveform_busy(void);

/** Save a trim range (frames; end 0 = to EOF) for a slot on Board C. */
esp_err_t sound_comm_trim_set(uint16_t slot, uint32_t start, uint32_t end);

/** Collect the trim-save ack.  false = none pending. */
bool sound_comm_poll_trim_ack(uint16_t *slot, bool *ok);

/** Set a slot's WAV file record on Board C (CMD_SLOT_SET).  Board C
 *  probes the file header only — no WAV bank is opened. */
esp_err_t sound_comm_slot_set(uint16_t slot, const char *filename);

/** Collect the slot-set ack.  false = none pending. */
bool sound_comm_poll_slot_set(uint16_t *slot, bool *ok);

/** One entry of Board C's populated slot list. */
typedef struct {
    uint16_t slot;
    char     name[21];
} sound_comm_slot_name_t;

/** Request Board C's populated slot file records (CMD_SLOT_LIST_REQ).
 *  load_info.json is the single source of truth for slot names. */
esp_err_t sound_comm_slot_list_req(void);

/** Once the slot list finished arriving: copies up to max_entries into
 *  `out` and returns the entry count (0 = empty list).  Returns -1 when
 *  nothing is pending.  `timed_out` reports a partial/timeout answer. */
int sound_comm_poll_slot_list(sound_comm_slot_name_t *out, int max_entries,
                              bool *timed_out);

/** Open a slot's file record into a WAV bank (CMD_SLOT_BANK_LOAD).
 *  Board C resolves the FULL file name from load_info.json — use this
 *  instead of sending a (20-char, possibly truncated) cached name. */
esp_err_t sound_comm_slot_bank_load(uint16_t slot, uint8_t bank);

/** Collect the slot-bank-load ack.  false = none pending. */
bool sound_comm_poll_slot_bank_load(uint16_t *slot, uint8_t *bank, bool *ok);

/** Arm the slot's WAV as a polyphonic PCM patch on Board C
 *  (CMD_SLOT_PATCH_ARM): the file is decoded into a RAM preset and
 *  wrapped in user patch 1024 on a dedicated synth — AMY's voice
 *  allocator then renders every key (true multi-note playback). */
esp_err_t sound_comm_slot_patch_arm(uint16_t slot);

/** Collect the patch-arm ack (slot + ok).  false = none pending. */
bool sound_comm_poll_slot_patch_arm(uint16_t *slot, bool *ok);

/** Read the persisted key→slot kit from Board C's SD manifest
 *  (CMD_KIT_GET).  `ok` reports a pre-restore answer (false). */
esp_err_t sound_comm_kit_get(void);

/** Once a kit-get answer arrives: copies 13 slot values and returns true.
 *  Check `ok` — false means Board C had not finished booting (retry). */
bool sound_comm_poll_kit_get(uint16_t out[13], bool *ok);

/** Persist the key→slot kit into the SD manifest (CMD_KIT_SET). */
esp_err_t sound_comm_kit_set(const uint16_t *slots);

/** Collect the kit-save ack.  false = none pending. */
bool sound_comm_poll_kit_set(bool *ok);

/* ── USB mic recorder (CMD_MIC_REC/RESP) ── */

/* State codes — mirror of Board C's MIC_ST_* in mic_recorder.h. */
#define MIC_ST_IDLE    0   /* mic ready, not recording */
#define MIC_ST_REC     1   /* recording */
#define MIC_ST_NO_MIC  2   /* no compatible USB mic streaming */
#define MIC_ST_SAVED   3   /* take saved (name valid) */
#define MIC_ST_ERROR   4   /* file error */
#define MIC_ST_SAVING  5   /* stop requested, finalizing */
#define MIC_NAME_MAX   32

/** USB mic recorder control: action 1=start, 0=stop, 2=status,
 *  3=clear saved result, 4=cancel+delete the take.  Board C always
 *  answers with a status snapshot — collect it with poll_mic(). */
esp_err_t sound_comm_mic_cmd(uint8_t action);

/** Collect a mic status snapshot.  false = none pending. */
bool sound_comm_poll_mic(uint8_t *state, uint8_t *level, uint8_t *peak,
                         uint16_t *secs, char *name, size_t name_len);

/**
 * Request Board C to list presets in an SF2 file.
 * Response arrives via CMD_SD_LIST_PRESETS_RESP.
 *
 * @param filename  SF2 file name
 * @return ESP_OK if request sent
 */
esp_err_t sound_comm_sd_list_presets(const char *filename);

/**
 * Poll for pending SD response frames (CMD_SD_LIST_RESP and CMD_SD_LOAD_RESP).
 * Called from the main loop.
 *
 * @param entries     Output array for file list entries (may be NULL)
 * @param max_entries Max entries size
 * @param out_count   Entries in the finished folder listing this batch:
 *                    >= 0 when a whole folder was copied (0 = empty
 *                    folder / no card), -1 when no listing came (e.g. the
 *                    next page is still on its way or only a load ack was
 *                    in this batch)
 * @param out_loaded_bank  Bank that was loaded (0xFF = none)
 * @param out_loaded_name  Name of loaded file (may be NULL)
 * @param out_loaded_ok    True if load succeeded
 * @param out_loaded_preset_count  Number of presets in loaded SF2 (0 for WAV)
 * @param out_loaded_preset_names  Array of 4 preset name strings [4][21] (may be NULL)
 * @param out_preset_count  Number of presets from CMD_SD_LIST_PRESETS_RESP
 * @param out_preset_idx    File-order indices for each sorted preset [4]
 * @param out_preset_names  Sorted preset names [4][21] from CMD_SD_LIST_PRESETS_RESP
 * @return true if any SD response was processed this cycle
 */
bool sound_comm_poll_sd_response(sd_file_info_t *entries, int max_entries,
                                  int *out_count,
                                  uint8_t *out_loaded_bank,
                                  char *out_loaded_name, int name_max,
                                  bool *out_loaded_ok,
                                  uint8_t *out_loaded_preset_count,
                                  char (*out_loaded_preset_names)[21],
                                  uint8_t *out_preset_count,
                                  uint8_t *out_preset_idx,
                                  char (*out_preset_names)[21]);

/* ── Drum & Sequencer Commands ───────────────── */

/** Set the global tempo on Board C. */
esp_err_t sound_comm_set_bpm(uint16_t bpm);

/** Start/stop the AMY sequencer. */
esp_err_t sound_comm_sequencer_run(bool on);

/** Set the beat-hook pattern length on Board C (steps per cycle). */
esp_err_t sound_comm_set_pattern_len(uint8_t len, uint8_t step_ticks);

/** Clear all scheduled sequencer events. */
esp_err_t sound_comm_sequencer_clear(void);

/** Schedule a drum hit at a specific step in the pattern.
 *  @param step          0-based step index
 *  @param pattern_len   total steps in pattern (e.g. 16)
 *  @param drum_note     MIDI drum note (35=Kick, 42=Closed HH, etc.)
 *  @param velocity      0-127
 *  @param tag           unique tag for this event (to clear/replace later) */
esp_err_t sound_comm_schedule_drum(uint8_t step, uint8_t pattern_len,
                                    uint8_t drum_note, uint8_t velocity,
                                    uint8_t tag);

/** Schedule a Sequencer-page note/drum on Board C's AMY sequencer.
 *  @param step        16th-note step within the pattern (0-15)
 *  @param pattern_len pattern length in steps (period = len×12 ticks)
 *  @param note        MIDI note (melodic) or GM drum note (target 0)
 *  @param velocity    1-127
 *  @param dur_steps   note length in steps; 0 = no note-off (drums)
 *  @param target      0 = GM drums, 1 = current melodic synth,
 *                     2 = WAV patch sampler (user slot playback)
 *  @param tag         tag for the note-on event
 *  @param tag_off     SEPARATE tag for the note-off event — AMY replaces
 *                     all events of an existing tag, so reusing `tag`
 *                     would erase the note-on (note never plays)   */
esp_err_t sound_comm_seq_note(uint8_t step, uint8_t pattern_len,
                               uint8_t note, uint8_t velocity,
                               uint8_t dur_steps, uint8_t target,
                               uint8_t tag, uint8_t tag_off);

/* ── Sequencer track channels (4-track sequencer) ── */

/** Configure a track channel: type (SEQ_TRACK_NOTES / SEQ_TRACK_SAMPLER)
 *  and, for NOTES, the factory patch number (0-257). */
esp_err_t sound_comm_seq_track_setup(uint8_t track, uint8_t type,
                                     uint16_t patch);

/** Per-key sampler map for a track: 13 entries of
 *  {kind: SEQ_KIT_*, val: WAV slot / drum note, bank}. */
typedef struct __attribute__((packed)) {
    uint8_t  kind;   /* SEQ_KIT_NONE / SEQ_KIT_WAV / SEQ_KIT_DRUM */
    uint16_t val;    /* user WAV slot (258-359) or GM drum note  */
    uint8_t  bank;   /* loaded WAV bank (SEQ_KIT_WAV)             */
} sound_comm_seq_kit_t;

esp_err_t sound_comm_seq_track_kit(uint8_t track,
                                   const sound_comm_seq_kit_t kit[13]);

/** Note on/off on a track channel (note 60+k addresses sampler key k). */
esp_err_t sound_comm_seq_track_note(uint8_t track, bool on, uint8_t note,
                                    uint8_t velocity);

/** Per-track FX value (SEQ_TRK_PARAM_ATK/LPF/HPF/REL/PAN, 0-127). */
esp_err_t sound_comm_seq_track_param(uint8_t track, uint8_t param,
                                     uint8_t value);

/** Drum Looper voice hit on its own Board C drum synth (so the voice has
 *  per-synth pitch and pan). */
esp_err_t sound_comm_looper_note(uint8_t voice, uint8_t drum_note,
                                 uint8_t velocity);

/** Drum Looper per-voice mixer: pan 0..127 (64 = centre), pitch in semitones
 *  -12..+12.  Board C applies them to that voice's drum synth and to its WAV
 *  voices.  voice 0xFF = page ownership flag (pan byte 1/0). */
esp_err_t sound_comm_looper_voice_fx(uint8_t voice, uint8_t pan, int8_t pitch);

/** Play a one-shot drum note (immediate, not scheduled). */
esp_err_t sound_comm_drum_note(uint8_t drum_note, uint8_t velocity);

/** Silence all drum voices on synth 10 immediately. */
esp_err_t sound_comm_drums_off(void);

/** Restore drum voice allocation on Board C (after drums_off). */
esp_err_t sound_comm_drums_on(void);

/* ── MIDI / USB Out ──────────────────────────────── */
/** Transport state as reported by Board C. */
typedef struct {
    bool ble_enabled;
    bool usb_enabled;
    bool ble_advertising;
    bool ble_connected;
    bool usb_mounted;
    uint8_t channel;
    uint16_t notes_sent;
    uint8_t ble_stage;      /* Board C BLE bring-up progress */
    uint8_t ble_error;      /* last esp_err_t / GATT status  */
} sound_comm_midi_status_t;

/** Enable/disable the MIDI transports on Board C (bit0 BLE, bit1 USB) and
 *  set the MIDI channel (1..16). Enabling USB reboots Board C into USB-device
 *  mode, which the page warns about. */
esp_err_t sound_comm_midi_cfg(uint8_t flags, uint8_t channel);

/** Send a MIDI control-change to whichever transports Board C has enabled. */
esp_err_t sound_comm_midi_cc(uint8_t cc, uint8_t value);

/** Send a MIDI Program Change the same way. */
esp_err_t sound_comm_midi_program(uint8_t program);

/** Send a MIDI Pitch Bend (14 bits, 8192 = centre) the same way.  Only for
 *  the unit's own bend control: a bend a host sent must not go back to it. */
esp_err_t sound_comm_midi_bend(uint16_t value);

/** Relative knob motion to Board C for the HID transport.
 *  kind 0 = wheel/pan scroll, 1 = pointer move. */
esp_err_t sound_comm_midi_hid(uint8_t kind, int8_t dx, int8_t dy);

/** Ask Board C for a fresh transport snapshot. */
esp_err_t sound_comm_midi_request_status(void);

/** Read the cached snapshot; `generation` bumps on every new frame. */
void sound_comm_get_midi_status(sound_comm_midi_status_t *status,
                                uint32_t *generation);

/** UART packet loss test: send a numbered packet to Board C. */
esp_err_t sound_comm_test_send_c(uint16_t seq, uint8_t payload_len);
void sound_comm_test_stats_c(uint32_t *sent, uint32_t *recv);

#ifdef __cplusplus
}
#endif