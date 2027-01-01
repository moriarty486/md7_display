/*
 * synthesizer_app.c — Multi-ESP32 Synthesizer Application (Board A)
 *
 * Refactored from main/lvgl.c. Integrates:
 *   - NV3007 LCD via SPI (verified working init from lvgl.c)
 *   - LVGL v9 display with custom flush callback
 *   - WS2812 LED strip
 *   - I²C master bus (to motor/audio boards)
 *   - I²C connection monitor (Board B & C status)
 *   - Piano keyboard scanner
 *
 * LCD / NV3007 code copied verbatim from lvgl.c — do not modify.
 */
#include "core/synthesizer_app.h"
#include "core/fw_version.h"
#include "core/pin_config_a.h"
#include "md7_protocol.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "hw/power_in_midi.h"
#include "comm/i2c_connection_monitor.h"
#include "comm/motor_comm.h"
#include "comm/sound_comm.h"
#include "modes/mode_chord.h"
#include "modes/mode_freeplay.h"
#include "modes/mode_beat_sampler.h"
#include "modes/mode_settings.h"
#include "modes/mode_diag.h"
#include "modes/mode_fw_page.h"
#include "modes/mode_sfx.h"
#include "modes/mode_drum_looper.h"
#include "modes/mode_dj_mixer.h"
#include "modes/mode_midi.h"
#include "modes/midi_in.h"
#include "modes/midi_clock.h"
#include "modes/mode_sequencer.h"
#include "ui/ui_sfx.h"
#include "ui/ui_drum_looper.h"
#include "ui/ui_chord_mode.h"
#include "ui/ui_mode_nav.h"
#include "ui/ui_sequencer_mode.h"
#include "ui/ui_dj_mixer.h"
#include "ui/ui_dj_browser.h"
#include "ui/ui_midi_page.h"
#include "ui/ui_sd_browser.h"
#include "ui/ui_beat_sampler.h"
#include "ui/ui_trim.h"
#include "ui/ui_mic.h"
#include "modes/host_link.h"
#include "modes/host_params.h"
#include "mirror/screen_mirror.h"
#include "state/synth_state.h"
#include "input/piano_keyboard.h"
#include "ui/ui_components.h"
#include "ui/ui_main_screen.h"
#include "ui_src/include/ui_main_big_screen.h"
#include "hw/screen_capture.h"
#include "hw/board_led.h"
#include "hw/lcd_nv3007.h"

/* Per-mode forward declarations (must precede motor_table.h) */
static void mode_freeplay_angles(float m0, float m1, int8_t oct);
static void mode_freeplay_notches(uint8_t m0n, uint8_t m1n);
static void mode_chord_angles(float m0, float m1, int8_t oct);
static void mode_chord_notches(uint8_t m0n, uint8_t m1n);
static void mode_beat_sampler_notches(uint8_t m0n, uint8_t m1n);
static void mode_settings_angles(float m0, float m1, int8_t oct);
static void mode_settings_notches(uint8_t m0n, uint8_t m1n);

#include "core/motor_table.h"

/* Applied from the AUX2 SFX-exit path (defined further below) */
static const mode_motor_table_t *apply_motor_table(synth_mode_t mode);
static void restore_motor_runtime_state(void);

/* Custom fonts */
LV_FONT_DECLARE(md7_boot);

/* ESP-IDF */
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "rom/ets_sys.h"
#include <stdatomic.h>

/* LVGL */
#include "lvgl.h"
#include "src/drivers/display/lcd/lv_lcd_generic_mipi.h"

/* Espressif LVGL port (handles lv_tick + lv_timer_handler task) */
#include "esp_lvgl_port.h"
#include "esp_memory_utils.h"

/* WS2812 LED strip */
#include "led_strip.h"
#include <math.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "SYNTH";

/* ── UI objects for cross-task updates ─────────── */
static lv_obj_t *s_status_bar = NULL;

/* Counts flushes so the console can report the real paint rate — the
 * refresh-period and UI-tick settings only matter if this actually
 * rises with them. */
static volatile uint32_t s_flush_count;

/* TEST HOOK: console "tfn"/"tfu" press/release Fn through the real path. */
static volatile int s_sim_fn_req = 0;
/* 'tfh' keeps Fn down until 'tfu': a simulated press is consumed by the very
 * next poll (the GPIO read overwrites it), which is too short to screenshot
 * the nav overlay. */
static volatile bool s_sim_fn_hold = false;

/* ── Per-key octave tracking for LED colours ───── */
int8_t s_key_octave[NUM_KEYS];  /* non-static for board_led.c */

/* ── Boot logo label ── */
static lv_obj_t *s_boot_logo = NULL;
static lv_obj_t *s_boot_bar  = NULL;
static lv_obj_t *s_boot_err  = NULL;
static lv_timer_t *s_boot_bar_timer = NULL;
static int s_boot_bar_value = 0;
static uint8_t s_boot_bar_slow = 0;

#define BOOT_ERR_BOARD_B  1   /* Board B missing or FOC init failed */
#define BOOT_ERR_BOARD_C  2   /* Board C missing / not responding */
#define BOOT_ERR_BOTH     3   /* both links down */

static const char *boot_error_text(int code)
{
    switch (code) {
    case BOOT_ERR_BOARD_B: return "E01  BOARD B / FOC";
    case BOOT_ERR_BOARD_C: return "E02  BOARD C";
    case BOOT_ERR_BOTH:    return "E03  BOARD B + C";
    default:               return "E99  BOOT FAIL";
    }
}

static void boot_show_error(int code)
{
    ESP_LOGE(TAG, "BOOT ERROR %s", boot_error_text(code));
    if (!lvgl_port_lock(0)) return;
    if (s_boot_bar_timer) lv_timer_pause(s_boot_bar_timer);
    if (s_boot_bar) lv_obj_add_flag(s_boot_bar, LV_OBJ_FLAG_HIDDEN);
    if (s_boot_logo) lv_obj_add_flag(s_boot_logo, LV_OBJ_FLAG_HIDDEN);
    if (s_boot_err) {
        lv_label_set_text(s_boot_err, boot_error_text(code));
        lv_obj_align(s_boot_err, LV_ALIGN_CENTER, 0, 0);
        lv_obj_remove_flag(s_boot_err, LV_OBJ_FLAG_HIDDEN);
    }
    lvgl_port_unlock();
}

/* Smooth 1%-step boot bar animation (runs in the LVGL task). */
static void boot_bar_anim_cb(lv_timer_t *t)
{
    if (!s_boot_bar) return;
    if (s_boot_bar_value < 90) {
        s_boot_bar_value++;
    } else if (s_boot_bar_value < 99) {
        if (++s_boot_bar_slow < 10) return;
        s_boot_bar_slow = 0;
        s_boot_bar_value++;
    } else {
        lv_timer_pause(t);
        return;
    }
    lv_bar_set_value(s_boot_bar, s_boot_bar_value, LV_ANIM_OFF);
}

/* ── Global synthesis state ────────────────────── */
synth_state_t s_synth_state;

/* Put Free Play's M0 octave knob back on the octave selected by M1 on the
 * SFX browser.  Leaving the motor at the browse angle would let Board B
 * re-derive an unrelated octave once the 5-detent knob mode returns.
 * The snap hold is released after transit so Board B can re-sync its own
 * octave detector from the knob's resting detent. */
#define SFX_M0_SYNC_SETTLE_MS        800
#define SFX_M0_SYNC_RETRY_MS         150
#define SFX_M0_SYNC_RELEASE_GUARD_MS 350
static bool     s_sfx_m0_sync_pending = false;
static bool     s_sfx_m0_sync_released = false;
static uint32_t s_sfx_m0_sync_start_ms = 0;
static uint32_t s_sfx_m0_sync_release_ms = 0;
static uint32_t s_sfx_m0_sync_last_send_ms = 0;
static uint16_t s_sfx_m0_sync_cd = 0;

static void sfx_exit_sync_freeplay_octave(void)
{
    int8_t oct = s_synth_state.current_octave;
    if (oct < -2) oct = -2;
    else if (oct > 2) oct = 2;
    uint16_t cd = (uint16_t)(((int32_t)oct * 7200 + 36000) % 36000);
    motor_comm_clear_octave_update();
    s_sfx_m0_sync_cd = cd;
    s_sfx_m0_sync_pending = true;
    s_sfx_m0_sync_released = false;
    s_sfx_m0_sync_start_ms = esp_timer_get_time() / 1000;
    s_sfx_m0_sync_last_send_ms = s_sfx_m0_sync_start_ms;
    motor_comm_set_angle(0, cd);
}

/* ── Mode & page state (Phase 0.3) ─────────────── */
synth_mode_t     s_current_mode = SYNTH_MODE_FREE_PLAY;  /* non-static for led_strip.c */
static lv_obj_t        *s_page_objs[PAGE_COUNT] = { NULL };
static synthesizer_page_t s_current_page = PAGE_MAIN;
static atomic_bool s_app_init_complete = false;

/* ── Fn key mode navigation ────────────────────── */
#define FN_COOLDOWN_MS       300   /* debounce after a mode switch */
static uint32_t s_mode_switch_cooldown_ms = 0;
static uint8_t  s_nav_last_m1_notch    = 0xFF;  /* 0xFF = unset */
static uint8_t  s_nav_shown_output     = 0xFF;
static int      s_nav_vol_mode         = -1;    /* mode whose volume is displayed */

/* Home angle of a mode inside the nav menu.  The disc jumps here on nav
 * open and returns here on nav close.  Board B reports
 * notch = round(angle / (360 / detents)), so menu row N must sit exactly on
 * notch N of the menu's detent grid — the count comes from the menu, which
 * may hide modes (see s_nav_modes[] in ui_mode_nav.c). */
static uint16_t nav_m0_home_cd(synth_mode_t mode)
{
    int8_t idx = mode_nav_index_of(mode);
    if (idx < 0) return 0;
    return (uint16_t)((uint32_t)idx * 36000u / mode_nav_visible_count());
}

/* M0 snap-on-open and restore-on-close state. */
#define NAV_SNAP_RETRY_MS    150   /* re-send SET_ANGLE while a snap is in flight */
static uint16_t s_nav_m0_orig_centideg     = 0;  /* captured at Fn press */
static bool     s_nav_m0_snap_pending      = false;
static uint32_t s_nav_m0_snap_start_ms     = 0;
static uint16_t s_nav_m0_snap_target_cd    = 0;
static uint32_t s_nav_m0_snap_last_send_ms = 0;
static bool     s_nav_m0_restore_pending   = false;
static uint32_t s_nav_m0_restore_start_ms  = 0;
static uint32_t s_nav_m0_restore_last_send_ms = 0;

/* M1 snap-once-then-release: SET_ANGLE spring-holds the disc toward the
 * volume angle; re-sending DETENT mode after transit clears the hold so
 * the user can turn the knob freely from there. */
#define NAV_SNAP_SETTLE_MS   800
static bool     s_nav_m1_snap_pending  = false;
static uint32_t s_nav_m1_snap_start_ms = 0;

/* Modes with a dedicated volume knob (Settings excluded — it has its own
 * menu; Sequencer included so FN-nav shows and edits its volume) */
static bool mode_has_volume(synth_mode_t m)
{
    return m == SYNTH_MODE_FREE_PLAY ||
           m == SYNTH_MODE_CHORD ||
           m == SYNTH_MODE_LOOPER ||
           m == SYNTH_MODE_BEAT_SAMPLER ||
           m == SYNTH_MODE_SEQUENCER ||
           m == SYNTH_MODE_DJ_MIXER;
}

static nav_volume_kind_t nav_active_volume_kind(void)
{
    if (sound_comm_usb_audio_is_streaming()) return NAV_VOLUME_USB;
    return s_hp_plugged ? NAV_VOLUME_HP : NAV_VOLUME_SPK;
}

/* Composite key of what the nav volume readout shows: the active output
 * plus a "USB device detected, stream still loading" bit.  While loading the
 * output kind is still Speaker/Headphones (the USB stream has not started),
 * so the poll task watches this key to redraw the Loading... state. */
#define NAV_SHOWN_USB_LOADING 0x80U

static uint8_t nav_shown_key(nav_volume_kind_t output)
{
    return (uint8_t)output |
           (sound_comm_usb_audio_is_loading() ? NAV_SHOWN_USB_LOADING : 0U);
}

static uint8_t nav_mode_volume(synth_mode_t mode, nav_volume_kind_t kind)
{
    if (kind == NAV_VOLUME_USB) return s_synth_state.mode_usb_vol[mode];
    if (kind == NAV_VOLUME_HP) return s_synth_state.mode_hp_vol[mode];
    return s_synth_state.mode_spk_vol[mode];
}

/* ── Per-source output levels ────────────────────
 * Board C's codec/UAC output stage runs at full scale; each mode's volume is
 * applied in the AMY mixer as a linear Q15 gain:
 *   synth buses 0-3  ← the active synth mode's volume
 *   Turntable deck   ← the Turntable mode's volume (even in the background)
 * That keeps a background WAV at its own Turntable level while another
 * mode's volume knob is turned. */
static synth_mode_t s_synth_vol_mode = SYNTH_MODE_FREE_PLAY;
static uint8_t s_sent_synth_gain_pct = 0xFF;
static uint8_t s_sent_synth_gain_out = 0xFF;
static uint8_t s_sent_deck_gain_pct  = 0xFF;
static uint8_t s_sent_deck_gain_out  = 0xFF;
static bool    s_c_audio_provisioned = false;

/* Linear amplitude for a 0-100 mode volume, matching the dB taper the old
 * codec/UAC hardware volume applied: speaker quadratic over 19 dB,
 * headphones 1.5 dB per register step over 49.5 dB, USB -60 dB full range.
 * Q15 result, 0x7FFF = unity. */
static uint16_t output_volume_to_gain_q15(uint8_t pct, nav_volume_kind_t kind)
{
    if (pct == 0) return 0;
    if (pct > 100) pct = 100;
    float db;
    switch (kind) {
    case NAV_VOLUME_USB:
        db = -60.0f * (100.0f - (float)pct) / 100.0f;
        break;
    case NAV_VOLUME_HP: {
        int step = (pct * 33 + 50) / 100;
        db = (float)step * 1.5f - 49.5f;
        break;
    }
    default: {
        float left = 100.0f - (float)pct;
        db = -(left * left * 19.0f) / 10000.0f;
        break;
    }
    }
    float lin = powf(10.0f, db / 20.0f);
    if (lin <= 0.0f) return 0;
    if (lin >= 1.0f) return 0x7FFFu;
    int32_t q = (int32_t)lroundf(lin * 32767.0f);
    if (q < 0) q = 0;
    if (q > 0x7FFF) q = 0x7FFF;
    return (uint16_t)q;
}

static void source_gain_send(uint8_t source, uint8_t pct, nav_volume_kind_t out,
                             bool force)
{
    uint8_t *last_pct = (source == SRC_GAIN_DECK)
                            ? &s_sent_deck_gain_pct : &s_sent_synth_gain_pct;
    uint8_t *last_out = (source == SRC_GAIN_DECK)
                            ? &s_sent_deck_gain_out : &s_sent_synth_gain_out;
    if (!force && *last_pct == pct && *last_out == (uint8_t)out) return;
    if (sound_comm_set_source_gain(source,
                                   output_volume_to_gain_q15(pct, out)) == ESP_OK) {
        *last_pct = pct;
        *last_out = (uint8_t)out;
    }
}

static void apply_source_gains(bool force)
{
    nav_volume_kind_t out = nav_active_volume_kind();
    source_gain_send(SRC_GAIN_SYNTH, nav_mode_volume(s_synth_vol_mode, out),
                     out, force);
    source_gain_send(SRC_GAIN_DECK, nav_mode_volume(SYNTH_MODE_DJ_MIXER, out),
                     out, force);
}

/* Mode whose USB volume the inline headset volume buttons adjust.  Board C
 * only reports the stepped percentage; Board A turns it into this mode's
 * source gain. */
static synth_mode_t usb_button_mode(void)
{
    if (mode_nav_is_active()) {
        synth_mode_t sel = mode_nav_get_selection();
        if (mode_has_volume(sel)) return sel;
    }
    if (mode_has_volume(s_current_mode)) return s_current_mode;
    return s_synth_vol_mode;
}

static void board_c_sync_usb_button_volume(void)
{
    synth_mode_t m = usb_button_mode();
    /* Board C's UAC hardware volume is fixed at 100; this value is only the
     * baseline the inline headset buttons step and report. */
    sound_comm_set_usb_vol(nav_mode_volume(m, NAV_VOLUME_USB));
}

static void board_c_audio_provision(void)
{
    /* The codec/USB output stages stay at full scale; user levels are the
     * AMY per-source gains.  Re-sent after a Board C reboot too. */
    sound_comm_set_speaker_vol(100);
    sound_comm_set_hp_vol(100);
    board_c_sync_usb_button_volume();
    apply_source_gains(true);
    sound_comm_set_mic_vol(s_synth_state.mic_vol);
    sound_comm_set_dual_out(s_synth_state.dual_out_enabled);
    s_c_audio_provisioned = true;
}

void synthesizer_app_set_usb_headset_volume(uint8_t volume)
{
    if (volume > 100) volume = 100;
    synth_mode_t target_mode = mode_nav_is_active()
                               ? mode_nav_get_selection()
                               : s_current_mode;
    s_synth_state.usb_vol = volume;
    if (mode_has_volume(target_mode)) {
        s_synth_state.mode_usb_vol[target_mode] = volume;
        synth_state_save_hw_settings(&s_synth_state);
        if (target_mode == SYNTH_MODE_DJ_MIXER) {
            source_gain_send(SRC_GAIN_DECK, volume, NAV_VOLUME_USB, false);
        } else {
            if (!mode_nav_is_active() && target_mode == s_current_mode)
                s_synth_vol_mode = target_mode;
            source_gain_send(SRC_GAIN_SYNTH, volume, NAV_VOLUME_USB, false);
        }
    }
    if (mode_nav_is_active() && mode_has_volume(target_mode)) {
        mode_nav_update_volume(volume, NAV_VOLUME_USB);
    }
    ESP_LOGI(TAG, "Inline USB volume [%s]: %u%%",
             synthesizer_app_mode_name(target_mode), volume);
}

/* Volume (0-100) of the current mode for the active output — exactly the
 * value the mode-navigation menu's M1 knob edits (USB while streaming,
 * headphone when plugged, speaker otherwise). Free Play's VOL knob and
 * its readout mirror this. */
uint8_t synthesizer_app_current_nav_volume(void)
{
    return nav_mode_volume(s_current_mode, nav_active_volume_kind());
}

/* Active output kind: 0 = speaker, 1 = headphone, 2 = USB. */
uint8_t synthesizer_app_current_nav_output(void)
{
    return (uint8_t)nav_active_volume_kind();
}

/* The SysEx editor's volumes: the mode showing, one per output (0 speaker,
 * 1 headphone, 2 USB).  Settings has no volume of its own, so the mirrors are
 * what the unit is playing at. */
uint8_t synthesizer_app_get_output_vol(uint8_t output)
{
    if (output == 2) return s_synth_state.usb_vol;
    return output == 1 ? s_synth_state.hp_vol : s_synth_state.speaker_vol;
}

void synthesizer_app_set_output_vol(uint8_t output, uint8_t vol)
{
    /* The mode menu is editing a mode's volume with M1. */
    if (vol > 100 || output > 2 || !mode_has_volume(s_current_mode) ||
        mode_nav_is_active()) {
        return;
    }
    if (output == 2) {
        s_synth_state.usb_vol = vol;
        s_synth_state.mode_usb_vol[s_current_mode] = vol;
        sound_comm_set_usb_vol(vol);
    } else if (output == 1) {
        s_synth_state.hp_vol = vol;
        s_synth_state.mode_hp_vol[s_current_mode] = vol;
    } else {
        s_synth_state.speaker_vol = vol;
        s_synth_state.mode_spk_vol[s_current_mode] = vol;
    }
    if (s_current_mode != SYNTH_MODE_DJ_MIXER)
        s_synth_vol_mode = s_current_mode;
    apply_source_gains(false);
    synthesizer_app_save_hw_deferred();
}

/* ── USB mic input gain (mic page M1 knob) ── */
uint8_t synthesizer_app_get_mic_vol(void)
{
    return s_synth_state.mic_vol;
}

void synthesizer_app_set_mic_vol(uint8_t vol)
{
    if (vol > 100) vol = 100;
    if (vol == s_synth_state.mic_vol) return;
    s_synth_state.mic_vol = vol;
    synthesizer_app_save_hw_deferred();
    sound_comm_set_mic_vol(vol);
    ESP_LOGI(TAG, "Mic input vol → %u%%", (unsigned)vol);
}

/* ── Debounced hardware-settings save ────────────────────────────
 * Values driven by a knob change once per detent, and a commit is nine NVS
 * keys plus a possible page erase — tens of milliseconds of stall, several
 * times per turn, plus flash wear.  Mark the state dirty and let the poll
 * task write it once the knob has been still for HW_SAVE_SETTLE_MS. */
#define HW_SAVE_SETTLE_MS 600
static volatile bool    s_hw_dirty    = false;
static volatile int64_t s_hw_dirty_us = 0;

void synthesizer_app_save_hw_deferred(void)
{
    s_hw_dirty    = true;
    s_hw_dirty_us = esp_timer_get_time();
}

/* Write now if a deferred save is still pending (mode changes, shutdown). */
void synthesizer_app_save_hw_flush(void)
{
    if (!s_hw_dirty) return;
    s_hw_dirty = false;
    synth_state_save_hw_settings(&s_synth_state);
}

/* Called from the 50 Hz poll task. */
static void hw_save_poll(void)
{
    if (!s_hw_dirty) return;
    if (esp_timer_get_time() - s_hw_dirty_us <
        (int64_t)HW_SAVE_SETTLE_MS * 1000) return;
    synthesizer_app_save_hw_flush();
}

/* M1's volume scale runs 0 % at 0° to 100 % at 356°.  The ends are enforced on
 * Board B: it springs the disc back whenever it is pushed past either limit, at
 * 1 kHz, on its own unwrapped position — the only place the direction past the
 * 0/360 seam is unambiguous.  Board A just hands over the boundaries, so the
 * value here stays a plain notch read and cannot wrap. */
/* 101 detents put the end centres at 0° and 356.4°.  The upper limit sits a
 * hair past the last centre so the detent law can still settle on it — right
 * at 356° the spring and the detent fight each other and the notch settles a
 * fraction short, reading 99 % at full volume. */
#define NAV_M1_LIMIT_LO_CD   0
#define NAV_M1_LIMIT_HI_CD   35700

static uint8_t  s_nav_m1_vol = 0;      /* last value applied */

/* Persisting on every notch made a fast M1 turn stutter: a volume step wrote
 * nine NVS keys plus a commit, and a commit that has to erase a page blocks
 * for tens of milliseconds.  The level itself is applied live (so audio and
 * the dial follow the knob immediately); the flash write waits until the knob
 * has been still for NAV_VOL_SAVE_MS, or until nav closes. */
#define NAV_VOL_SAVE_MS  600
static bool     s_nav_vol_dirty    = false;
static uint32_t s_nav_vol_dirty_ms = 0;

static void nav_vol_save_now(void)
{
    if (!s_nav_vol_dirty) return;
    s_nav_vol_dirty = false;
    synth_state_save_hw_settings(&s_synth_state);
}

static void nav_m1_limits_enable(bool on)
{
    motor_comm_set_limits(1, on ? NAV_M1_LIMIT_LO_CD : 0,
                             on ? NAV_M1_LIMIT_HI_CD : 0);
}

/* Apply a volume to the highlighted mode's active output. */
static void nav_m1_apply_volume(uint8_t v)
{
    synth_mode_t sel = mode_nav_get_selection();
    if (!mode_has_volume(sel)) return;
    nav_volume_kind_t output = nav_active_volume_kind();
    if (output == NAV_VOLUME_USB) {
        s_synth_state.mode_usb_vol[sel] = v;
        if (sel == s_current_mode) s_synth_state.usb_vol = v;
        sound_comm_set_usb_vol(v);
    } else if (output == NAV_VOLUME_HP) {
        s_synth_state.mode_hp_vol[sel] = v;
        if (sel == s_current_mode) s_synth_state.hp_vol = v;
    } else {
        s_synth_state.mode_spk_vol[sel] = v;
        if (sel == s_current_mode) s_synth_state.speaker_vol = v;
    }
    /* Only the highlighted mode's own source moves: the Turntable deck has
     * its own gain, separate from every synth/sampler/looper bus. */
    if (sel == SYNTH_MODE_DJ_MIXER) {
        source_gain_send(SRC_GAIN_DECK, v, output, false);
    } else {
        source_gain_send(SRC_GAIN_SYNTH, v, output, false);
    }
    s_nav_vol_dirty    = true;
    s_nav_vol_dirty_ms = esp_timer_get_time() / 1000;
    mode_nav_update_volume(v, output);
    s_nav_m1_vol       = v;
    s_nav_shown_output = nav_shown_key(output);
    /* DEBUG only: this runs once per M1 notch while the knob is turned, and
     * two INFO lines per notch (~8 ms of 115200-baud console) visibly
     * stuttered the overlay.  Same reason as the note path above. */
    ESP_LOGD(TAG, "Nav volume [%s]: %s → %u%%",
             synthesizer_app_mode_name(sel),
             output == NAV_VOLUME_USB ? "USB" :
             (output == NAV_VOLUME_HP ? "HP" : "SPK"), v);
}

/* Snap M1 once toward vol% and arm the release timer. */
static void nav_m1_snap(uint8_t vol)
{
    motor_comm_set_angle(1, (uint16_t)((uint32_t)vol * 356));
    s_nav_m1_snap_pending  = true;
    s_nav_m1_snap_start_ms = esp_timer_get_time() / 1000;
    s_nav_last_m1_notch    = 0xFF;  /* discard in-flight notch frames */
    s_nav_m1_vol           = vol;
}

/* Snap M0 once toward the given angle and arm the release timer. */
static void nav_m0_snap(uint16_t centideg)
{
    motor_comm_set_angle(0, centideg);
    s_nav_m0_snap_target_cd    = centideg;
    s_nav_m0_snap_pending      = true;
    s_nav_m0_snap_start_ms     = esp_timer_get_time() / 1000;
    s_nav_m0_snap_last_send_ms = s_nav_m0_snap_start_ms;
}

/* ── Forward declarations ────────────────────────── */
static void create_ui(lv_display_t *disp);
static void kb_note_handler(uint8_t note, uint8_t velocity, bool on, void *user_data);
static void synth_octave_poll_task(void *pvParameters);

/* Phase 0.3 forward declarations */
static void fn_key_state_update(bool pressed);
static void fn_key_poll(void);
static void uart_test_run(void);

/* ================================================================ */
/*  Power supply pin initialization  (from lvgl.c)                  */
/* ================================================================ */
/*  Hardware reset  (from lvgl.c)                                   */
/* ================================================================ */

/* ================================================================ */
/*  UI creation                                                     */
/* ================================================================ */

/* ── Screen capture (debug hook, kept permanently) ───────────────
 * Send "cap" + Enter on the console — the USB port the Mac talks to
 * (USB-Serial-JTAG, registered by the secondary console as
 * /dev/secondary) — and the current page is dumped as BMP strips of up
 * to DRAW_BUF_LINES rows (hex between <<<BMP_START>>>/<<<BMP_END>>>).
 * Host helper: scripts/capture_now.py (stacks the strips in order).
 * The dump runs in LVGL context from a poll timer because the active
 * draw buffer only ever holds the last flushed chunk. */
static volatile bool s_capture_req = false;

/* Scrolling labels are an animation, and lv_refr_now() advances animations
 * (lv_display_refr_timer -> lv_anim_refr_now).  Every strip refresh would
 * therefore shift the marquee, invalidate its own area, and leave THAT in
 * the draw buffer instead of the strip.  Pin them to CLIP for the dump. */
#define CAPTURE_MAX_PINNED 8

typedef struct {
    lv_obj_t *obj[CAPTURE_MAX_PINNED];
    lv_label_long_mode_t mode[CAPTURE_MAX_PINNED];
    int count;
} capture_pinned_t;

static lv_obj_tree_walk_res_t capture_pin_cb(lv_obj_t *obj, void *user)
{
    capture_pinned_t *pinned = user;
    if (!lv_obj_check_type(obj, &lv_label_class)) {
        return LV_OBJ_TREE_WALK_NEXT;
    }
    lv_label_long_mode_t mode = lv_label_get_long_mode(obj);
    if (mode != LV_LABEL_LONG_SCROLL && mode != LV_LABEL_LONG_SCROLL_CIRCULAR) {
        return LV_OBJ_TREE_WALK_NEXT;
    }
    if (pinned->count >= CAPTURE_MAX_PINNED) return LV_OBJ_TREE_WALK_END;
    pinned->obj[pinned->count] = obj;
    pinned->mode[pinned->count] = mode;
    pinned->count++;
    lv_label_set_long_mode(obj, LV_LABEL_LONG_CLIP);
    return LV_OBJ_TREE_WALK_NEXT;
}

static void screen_capture_dump(void)
{
    /* Hold the LVGL lock for the WHOLE dump: while the strips stream
     * (~seconds), the app task must not touch labels — a pending small
     * invalidation would merge into a strip render and corrupt the
     * captured chunk (draw-buffer header follows the last render). */
    if (!lvgl_port_lock(0)) return;
    lv_obj_t *scr = lv_screen_active();

    capture_pinned_t pinned = { 0 };
    uint16_t anims_before = lv_anim_count_running();
    lv_obj_tree_walk(scr, capture_pin_cb, &pinned);
    ESP_LOGI(TAG, "capture: pinned %d scrolling label(s), anims %u->%u",
             pinned.count, (unsigned)anims_before,
             (unsigned)lv_anim_count_running());

    /* Settle: two full refreshes so any pending dirty areas are flushed
     * BEFORE the chunks are flopped through the single draw buffer. */
    lv_obj_invalidate(scr);
    lv_refr_now(NULL);
    lv_obj_invalidate(scr);
    lv_refr_now(NULL);

    /* Silence other tasks' logging for the duration.  The strips stream as a
     * bare hex run between two markers, and any ESP_LOGI landing inside one
     * (a motor update, a looper save) corrupts it — measured as a hex decode
     * error part-way through the last strip, every time. */
    esp_log_level_set("*", ESP_LOG_NONE);

    /* Dump chunk-by-chunk: each invalidation area is at most
     * DRAW_BUF_LINES tall, so after the refresh the active draw buffer
     * holds exactly that strip.  The host stacks the strips in order. */
    for (int y = 0; y < LCD_V_RES; y += DRAW_BUF_LINES) {
        int y2 = y + DRAW_BUF_LINES - 1;
        if (y2 > LCD_V_RES - 1) y2 = LCD_V_RES - 1;
        lv_area_t area = { 0, y, LCD_H_RES - 1, y2 };
        lv_obj_invalidate(scr);
        lv_refr_now(NULL);               /* consume stray invalidations */
        lv_obj_invalidate_area(scr, &area);
        lv_refr_now(NULL);               /* strip -> draw buffer        */
        screen_capture();
    }
    esp_log_level_set("*", ESP_LOG_INFO);
    for (int i = 0; i < pinned.count; i++) {
        lv_label_set_long_mode(pinned.obj[i], pinned.mode[i]);
    }
    lvgl_port_unlock();
}

/* ── UI tree export (debug hook, kept permanently) ───────────────
 * "tre" prints the live LVGL tree as one record per object:
 *
 *   #O|idx|parent|cls|x1|y1|x2|y2|rad|bw|bc|bopa|bg|bgopa|opa|font|tcol|talign|extras|text
 *
 * cls is O=obj L=label N=line A=arc B=bar; numbers are decimal, colours
 * RRGGBB.  "extras" is comma-separated and class-specific:
 *   N: npt,x0,y0,x1,y1,...   A: ast,aen,bast,baen,awd,acol
 *   B: val,min,max,incol
 * Records are emitted parent-first, which is also LVGL's paint order, so a
 * host script can rebuild the page as vectors with real text instead of
 * tracing a screenshot.  Geometry is absolute screen space. */
static volatile bool s_tree_req = false;

static void tree_uart(const char *s)
{
    write(1, s, strlen(s));
}

static const char *tree_font_name(const lv_font_t *f)
{
#if LV_FONT_MONTSERRAT_10
    if (f == &lv_font_montserrat_10) return "m10";
#endif
#if LV_FONT_MONTSERRAT_12
    if (f == &lv_font_montserrat_12) return "m12";
#endif
#if LV_FONT_MONTSERRAT_14
    if (f == &lv_font_montserrat_14) return "m14";
#endif
#if LV_FONT_MONTSERRAT_16
    if (f == &lv_font_montserrat_16) return "m16";
#endif
#if LV_FONT_MONTSERRAT_18
    if (f == &lv_font_montserrat_18) return "m18";
#endif
#if LV_FONT_MONTSERRAT_20
    if (f == &lv_font_montserrat_20) return "m20";
#endif
#if LV_FONT_MONTSERRAT_22
    if (f == &lv_font_montserrat_22) return "m22";
#endif
#if LV_FONT_MONTSERRAT_24
    if (f == &lv_font_montserrat_24) return "m24";
#endif
#if LV_FONT_MONTSERRAT_28
    if (f == &lv_font_montserrat_28) return "m28";
#endif
    return "?";
}

static uint32_t tree_rgb(lv_color_t c)
{
    return ((uint32_t)c.red << 16) | ((uint32_t)c.green << 8) | (uint32_t)c.blue;
}

/* Label text can hold any byte; keep the record parseable. */
static void tree_text(char *dst, size_t n, const char *src)
{
    size_t i = 0;
    if (!src) src = "";
    for (; src[i] && i + 1 < n; i++) {
        char c = src[i];
        dst[i] = (c == '|' || c == '\n' || c == '\r') ? ' ' : c;
    }
    dst[i] = '\0';
}

static void tree_emit(int idx, int parent, lv_obj_t *o)
{
    lv_area_t a;
    lv_obj_get_coords(o, &a);

    char cls = 'O';
    if (lv_obj_has_class(o, &lv_label_class))      cls = 'L';
    else if (lv_obj_has_class(o, &lv_line_class))  cls = 'N';
    else if (lv_obj_has_class(o, &lv_arc_class))   cls = 'A';
    else if (lv_obj_has_class(o, &lv_bar_class))   cls = 'B';

    const lv_font_t *f = lv_obj_get_style_text_font(o, LV_PART_MAIN);
    char extras[512] = "";
    char text[256]   = "";

    if (cls == 'N') {
        uint32_t npt = lv_line_get_point_count(o);
        snprintf(extras, sizeof(extras), "%u,%d,%06lx,%d,%d",
                 (unsigned)npt,
                 (int)lv_obj_get_style_line_width(o, LV_PART_MAIN),
                 (unsigned long)tree_rgb(lv_obj_get_style_line_color(o, LV_PART_MAIN)),
                 (int)lv_obj_get_style_line_rounded(o, LV_PART_MAIN),
                 (int)lv_obj_get_style_line_opa(o, LV_PART_MAIN));
    } else if (cls == 'A') {
        snprintf(extras, sizeof(extras), "%d,%d,%d,%d,%d,%d,%06lx,%d,%d,%06lx,%d",
                 (int)lv_arc_get_angle_start(o), (int)lv_arc_get_angle_end(o),
                 (int)lv_arc_get_bg_angle_start(o), (int)lv_arc_get_bg_angle_end(o),
                 (int)lv_arc_get_rotation(o),
                 (int)lv_obj_get_style_arc_width(o, LV_PART_INDICATOR),
                 (unsigned long)tree_rgb(lv_obj_get_style_arc_color(o, LV_PART_INDICATOR)),
                 (int)lv_obj_get_style_arc_opa(o, LV_PART_INDICATOR),
                 (int)lv_obj_get_style_arc_width(o, LV_PART_MAIN),
                 (unsigned long)tree_rgb(lv_obj_get_style_arc_color(o, LV_PART_MAIN)),
                 (int)lv_obj_get_style_arc_opa(o, LV_PART_MAIN));
    } else if (cls == 'B') {
        snprintf(extras, sizeof(extras), "%d,%d,%d,%06lx",
                 (int)lv_bar_get_value(o),
                 (int)lv_bar_get_min_value(o), (int)lv_bar_get_max_value(o),
                 (unsigned long)tree_rgb(lv_obj_get_style_bg_color(o, LV_PART_INDICATOR)));
        if (lv_bar_get_mode(o) == LV_BAR_MODE_SYMMETRICAL) {
            size_t l = strlen(extras);
            snprintf(extras + l, sizeof(extras) - l, ",sym");
        }
    } else if (cls == 'L') {
        tree_text(text, sizeof(text), lv_label_get_text(o));
    }

    char line[1024];
    snprintf(line, sizeof(line),
             "#O|%d|%d|%c|%d|%d|%d|%d|%d|%d|%06lx|%d|%06lx|%d|%d|%s|%06lx|%d|%d|%s|%s\n",
             idx, parent, cls,
             (int)a.x1, (int)a.y1, (int)a.x2, (int)a.y2,
             (int)lv_obj_get_style_radius(o, LV_PART_MAIN),
             (int)lv_obj_get_style_border_width(o, LV_PART_MAIN),
             (unsigned long)tree_rgb(lv_obj_get_style_border_color(o, LV_PART_MAIN)),
             (int)lv_obj_get_style_border_opa(o, LV_PART_MAIN),
             (unsigned long)tree_rgb(lv_obj_get_style_bg_color(o, LV_PART_MAIN)),
             (int)lv_obj_get_style_bg_opa(o, LV_PART_MAIN),
             (int)lv_obj_get_style_opa(o, LV_PART_MAIN),
             tree_font_name(f),
             (unsigned long)tree_rgb(lv_obj_get_style_text_color(o, LV_PART_MAIN)),
             (int)lv_obj_get_style_text_align(o, LV_PART_MAIN),
             /* clip_corner: children are cropped to this object's rounded
              * corners (the VU meter relies on it for its lit fill). */
             (int)lv_obj_get_style_clip_corner(o, LV_PART_MAIN),
             extras, text);
    tree_uart(line);

    /* Polyline points ride in their own records so the per-record buffer
     * stays small (the scope trace is ~45 points). */
    if (cls == 'N') {
        const lv_point_precise_t *pt = lv_line_get_points(o);
        uint32_t npt = lv_line_get_point_count(o);
        for (uint32_t i = 0; pt && i < npt; i += 12) {
            char pl[512];
            int pos = snprintf(pl, sizeof(pl), "#P|%d", idx);
            for (uint32_t k = i; k < npt && k < i + 12; k++) {
                pos += snprintf(pl + pos, sizeof(pl) - pos, ",%d,%d",
                                (int)pt[k].x, (int)pt[k].y);
            }
            snprintf(pl + pos, sizeof(pl) - pos, "\n");
            tree_uart(pl);
        }
    }
}

static void tree_walk(lv_obj_t *o, int parent, int *idx)
{
    if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return;
    int me = (*idx)++;
    tree_emit(me, parent, o);
    uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < n; i++) {
        tree_walk(lv_obj_get_child(o, (int32_t)i), me, idx);
    }
}

static void ui_tree_dump(void)
{
    if (!lvgl_port_lock(0)) return;
    int idx = 0;
    tree_uart("\n#TREE\n");
    tree_walk(lv_screen_active(), -1, &idx);
    char tail[48];
    snprintf(tail, sizeof(tail), "#ENDTREE %d\n", idx);
    tree_uart(tail);
    lvgl_port_unlock();
}

static void screen_capture_poll_cb(lv_timer_t *t)
{
    (void)t;
    if (s_tree_req) {
        s_tree_req = false;
        ui_tree_dump();
        return;
    }
    if (!s_capture_req) return;
    s_capture_req = false;
    screen_capture_dump();
}

/* Button/task state defined later in this file (used by the debug "bs?" command) */
extern bool s_btn_aux1_pressed;
extern bool s_btn_aux2_pressed;
extern bool s_btn_aux3_pressed;
extern bool s_btn_fn_pressed;
extern volatile uint32_t s_oct_poll_count;

/* Watches the USB console for "cap" + newline and raises the request. */
/* Remote-test VU probe: armed by "vb", sampled by the octave poll task,
 * read (and disarmed) by "vr?".  Catches short notes that an instant
 * read misses. */
static volatile uint8_t s_vu_probe_max    = 0;
static volatile bool    s_vu_probe_active = false;
static int64_t          s_vu_probe_start_us = 0;

/* Firmware updater handshake.  The website sends "md7id? <token>" on the
 * USB console and waits for "MD7ID:A:<version>:<token>"; Board C answers
 * the same command with "C".  The token lets the page ignore stale log
 * lines and answers from an earlier attempt.  Both the USB-Serial-JTAG
 * console and the Power In CDC control console answer: the page identifies
 * Board A on the CDC port, releases it with "umd0", then flashes the
 * USB-Serial-JTAG console that appears. */
static bool updater_identify_command(const char *line)
{
    if (strncmp(line, "md7id?", 6) != 0) return false;

    char token[17] = "";
    if (line[6] == ' ') {
        const char *arg = line + 7;
        size_t len = strlen(arg);
        if (len == 0 || len >= sizeof(token)) return false;
        for (size_t i = 0; i < len; i++) {
            const char c = arg[i];
            if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
                  (c >= 'a' && c <= 'z') || c == '-' || c == '_')) {
                return false;
            }
        }
        memcpy(token, arg, len + 1);
    } else if (line[6] != '\0') {
        return false;
    }

    if (token[0] != '\0') {
        ESP_LOGI(TAG, "MD7ID:A:%s:%s", FW_VERSION_STRING, token);
    } else {
        ESP_LOGI(TAG, "MD7ID:A:%s", FW_VERSION_STRING);
    }
    return true;
}

static void screen_capture_cmd_task(void *arg)
{
    (void)arg;
    /* Not waiting: with a computer connected, a read would otherwise not
     * return until something is typed, and this task also runs Power In MIDI. */
    int fd = open("/dev/secondary", O_RDONLY | O_NONBLOCK);
    if (fd < 0) {
        ESP_LOGW(TAG, "capture: /dev/secondary unavailable (%d)", errno);
        vTaskDelete(NULL);
        return;
    }
    char line[48];   /* room for longer test commands */
    int  n = 0;
    bool used = false;           /* something was typed */
    for (;;) {
        char c;
        bool midi = power_in_midi_poll(used);
        bool got;
        if (midi) {
            /* USB MIDI owns the Power In port: the composite carries a CDC
             * control console for input. */
            got = power_in_midi_console_read(&c);
        } else {
            got = read(fd, &c, 1) == 1;
        }
        if (!got) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        used = true;
        if (c == '\r' || c == '\n') {
            line[n] = '\0';
            if (updater_identify_command(line)) {
                n = 0;
                continue;
            }
            /* umd0 = stop USB MIDI now (serial console returns);
             * umd1 = start USB MIDI on Power In now (the console goes). */
            if (strcmp(line, "umd0") == 0) {
                ESP_LOGI(TAG, "SIM: USB MIDI on Power In OFF");
                power_in_midi_hold(true);
            }
            else if (strcmp(line, "umd1") == 0) { power_in_midi_hold(false); }
            /* Control console (CDC): on by default alongside USB MIDI on the
             * Power In composite; dbg0 stores the opt-out, dbg1 turns it back
             * on.  Takes effect at next MIDI start (umd0 stops, umd1 starts). */
            else if (strcmp(line, "dbg1") == 0) {
                power_in_midi_set_debug_console(true);
            }
            else if (strcmp(line, "dbg0") == 0) {
                power_in_midi_set_debug_console(false);
            }
            else if (strcmp(line, "dbg?") == 0) {
                ESP_LOGI(TAG, "CDC console %s, Debug Mode %s, USB MIDI %s",
                         power_in_midi_debug_console_enabled() ? "ON" : "OFF",
                         power_in_midi_debug_mode_enabled() ? "ON" : "OFF",
                         power_in_midi_connected() ? "running" : "off");
            }
            else if (strcmp(line, "cap") == 0) {
                if (esp_timer_get_time() > 8000000) {      /* UI settled */
                    s_capture_req = true;
                    ESP_LOGI(TAG, "capture: dumping current page");
                } else {
                    ESP_LOGI(TAG, "capture: too early, try again");
                }
            }
            /* tre = dump the live LVGL tree (host: scripts/ui_svg.py) */
            else if (strcmp(line, "tre") == 0) {
                s_tree_req = true;
                ESP_LOGI(TAG, "SIM: dump UI tree");
            }
            /* DEBUG commands (kept for remote testing): k1/k2/k3 simulate
             * the Beat & Sampler AUX buttons, bs? probes state, sdb dumps
             * the SD-browser labels, j3 jumps the FX slot for tests. */
            else if (strcmp(line, "k1") == 0) { ESP_LOGI(TAG, "SIM: AUX1"); beat_sampler_handle_aux1(); }
            else if (strcmp(line, "k2") == 0) { ESP_LOGI(TAG, "SIM: AUX2"); beat_sampler_handle_aux2(); }
            else if (strcmp(line, "k3") == 0) { ESP_LOGI(TAG, "SIM: AUX3"); beat_sampler_handle_aux3(); }
            else if (strcmp(line, "bm") == 0) { ESP_LOGI(TAG, "SIM: mode -> BEAT_SAMPLER"); synthesizer_app_set_mode(SYNTH_MODE_BEAT_SAMPLER); }
            /* Sequencer remote-test commands (same paths as the buttons) */
            else if (strcmp(line, "sq") == 0) { ESP_LOGI(TAG, "SIM: mode -> SEQUENCER"); synthesizer_app_set_mode(SYNTH_MODE_SEQUENCER); }
            else if (strcmp(line, "sj1") == 0) { ESP_LOGI(TAG, "SIM: SEQ AUX1"); seq_aux1_press(); }
            else if (strcmp(line, "sj2") == 0) { ESP_LOGI(TAG, "SIM: SEQ AUX2"); seq_aux2_press(); }
            else if (strcmp(line, "sj3") == 0) { ESP_LOGI(TAG, "SIM: SEQ AUX3"); seq_aux3_press(); }
            else if (strcmp(line, "lp") == 0) { ESP_LOGI(TAG, "SIM: mode -> LOOPER"); synthesizer_app_set_mode(SYNTH_MODE_LOOPER); }
            else if (strcmp(line, "tt") == 0) { ESP_LOGI(TAG, "SIM: mode -> TURNTABLE"); synthesizer_app_set_mode(SYNTH_MODE_DJ_MIXER); }
            /* Turntable remote-test commands (same paths as the buttons) */
            else if (strcmp(line, "tj1") == 0) { ESP_LOGI(TAG, "SIM: TURNTABLE AUX1"); dj_mode_handle_aux1(); }
            else if (strcmp(line, "tj2") == 0) { ESP_LOGI(TAG, "SIM: TURNTABLE AUX2"); dj_mode_handle_aux2(); }
            else if (strcmp(line, "tj3") == 0) { ESP_LOGI(TAG, "SIM: TURNTABLE AUX3"); dj_mode_handle_aux3(); }
            else if (strcmp(line, "tfn") == 0) { ESP_LOGI(TAG, "SIM: Fn DOWN"); s_sim_fn_req = 1; }
            else if (strcmp(line, "tfh") == 0) { ESP_LOGI(TAG, "SIM: Fn HOLD"); s_sim_fn_hold = true; s_sim_fn_req = 1; }
            else if (strcmp(line, "tfu") == 0) { ESP_LOGI(TAG, "SIM: Fn UP"); s_sim_fn_hold = false; s_sim_fn_req = 2; }
            /* MIDI / USB Out page hooks */
            else if (strcmp(line, "tfp") == 0) { ESP_LOGI(TAG, "SIM: mode -> FREE_PLAY"); synthesizer_app_set_mode(SYNTH_MODE_FREE_PLAY); }
            else if (strcmp(line, "tm") == 0) { ESP_LOGI(TAG, "SIM: mode -> MIDI"); synthesizer_app_set_mode(SYNTH_MODE_MIDI); }
            else if (strcmp(line, "tma1") == 0) { ESP_LOGI(TAG, "SIM: MIDI AUX1 (test note)"); midi_mode_handle_aux1(); }
            else if (strcmp(line, "tma3") == 0) { ESP_LOGI(TAG, "SIM: MIDI AUX3 (toggle)"); midi_mode_handle_aux3(); }
            else if (strcmp(line, "tmn") == 0) { ESP_LOGI(TAG, "SIM: MIDI row down"); midi_mode_handle_aux1(); }
            else if (strcmp(line, "tmu") == 0) { ESP_LOGI(TAG, "SIM: MIDI row up"); midi_mode_handle_aux2(); }
            else if (strcmp(line, "tmu1") == 0) { ESP_LOGW(TAG, "SIM: MIDI USB ON (reboots Board C)"); midi_mode_set_usb(true); }
            else if (strcmp(line, "tmu0") == 0) { ESP_LOGW(TAG, "SIM: MIDI USB OFF"); midi_mode_set_usb(false); }
            else if (strcmp(line, "tmc") == 0) { ESP_LOGI(TAG, "MIDI cursor=%d", midi_mode_cursor()); }
            else if (strcmp(line, "tms") == 0) {
                sound_comm_midi_status_t st; uint32_t gen = 0;
                sound_comm_get_midi_status(&st, &gen);
                ESP_LOGI(TAG, "MIDI status: ble=%d usb=%d adv=%d conn=%d "
                         "mounted=%d ch=%u notes=%u stage=%u err=%u gen=%lu",
                         st.ble_enabled, st.usb_enabled, st.ble_advertising,
                         st.ble_connected, st.usb_mounted, st.channel,
                         st.notes_sent, st.ble_stage, st.ble_error,
                         (unsigned long)gen);
            }
            else if (strcmp(line, "la3") == 0) {
                ESP_LOGI(TAG, "SIM: LOOPER AUX3 (deferred to app task)");
                /* looper_handle_aux3() routes to the sound menu by itself */
                looper_request_aux(3);
            }
            /* la1 / la2 = looper AUX1 (sound picker) and AUX2 (preset tap) */
            else if (strcmp(line, "la1") == 0) { ESP_LOGI(TAG, "SIM: LOOPER AUX1 (deferred)"); looper_request_aux(1); }
            /* lv<n> = toggle voice n in the current step (deferred: it
             * refreshes the grid, which must happen on the app task). */
            else if (strncmp(line, "lv", 2) == 0 && line[2] >= '0' && line[2] <= '6') {
                ESP_LOGI(TAG, "SIM: LOOPER voice %c", line[2]);
                looper_request_sim_voice((uint8_t)(line[2] - '0'));
            }
            /* lmx = AUX2 inside the sound menu (PITCH/PAN page toggle) */
            else if (strcmp(line, "lmx") == 0) {
                ESP_LOGI(TAG, "SIM: LOOPER AUX2 in menu");
                looper_debug_mix_toggle();
            }
            else if (strcmp(line, "la2") == 0) { ESP_LOGI(TAG, "SIM: LOOPER AUX2 tap (deferred)"); looper_request_aux(2); }
            /* le0 / le1 = BPM editor off/on (AUX2 hold without a finger) */
            else if (strcmp(line, "le0") == 0 || strcmp(line, "le1") == 0) {
                ESP_LOGI(TAG, "SIM: BPM edit %s", line[2] == '1' ? "ON" : "OFF");
                looper_debug_bpm_edit(line[2] == '1');
            }
            /* lps0/lps1 = force looper PAUSE/PLAY (idempotent, for tests) */
            else if (line[0] == 'l' && line[1] == 'p' && line[2] == 's' &&
                     (line[3] == '0' || line[3] == '1') && line[4] == '\0') {
                bool want = (line[3] == '1');
                ESP_LOGI(TAG, "SIM: LOOPER %s", want ? "PLAY" : "PAUSE");
                if (looper_is_playing() != want) looper_handle_aux3();
            }
            else if (strcmp(line, "lt") == 0) { looper_debug_trace(); }
            /* kn<note> = inject a key press through kb_note_handler, the same
             * path the key matrix uses, so routing can be tested remotely.
             * kh<note> / kx<note> hold and release it, so a capture can be
             * taken while the note is still sounding (waveform + VU).
             * <note> is a MIDI note (1-3 digits): 60 = C4, 72 = C_HIGH. */
            else if (line[0] == 'k' && (line[1] == 'n' || line[1] == 'h' ||
                                        line[1] == 'x') &&
                     line[2] >= '0' && line[2] <= '9') {
                int kn = atoi(&line[2]);
                if (kn > 127) kn = 127;
                bool down = (line[1] != 'x');
                if (line[1] == 'n') {
                    ESP_LOGI(TAG, "SIM: key %d", kn);
                    synthesizer_app_simulate_key((uint8_t)kn, 100, true);
                    vTaskDelay(pdMS_TO_TICKS(80));
                    synthesizer_app_simulate_key((uint8_t)kn, 100, false);
                } else {
                    ESP_LOGI(TAG, "SIM: key %d %s", kn, down ? "DOWN" : "UP");
                    synthesizer_app_simulate_key((uint8_t)kn, 100, down);
                }
            }
            /* lh0/lh1 = replay Board B's M0 grip edge (hold end / hold start)
             * so the pause/resume path can be exercised from the console. */
            else if (line[0] == 'l' && line[1] == 'h' &&
                     (line[2] == '0' || line[2] == '1') && line[3] == '\0') {
                ESP_LOGI(TAG, "SIM: M0 hold %s", line[2] == '1' ? "START" : "END");
                looper_on_m0_hold(line[2] == '1');
            }
            /* lq = quick looper state (notches + step) */
            /* wvp = peak of the latest left-channel wave frame (pan probe) */
            else if (strcmp(line, "wvp") == 0) {
                sound_comm_set_wave_stream(true);
                int peak = 0;
                for (int i = 0; i < 12; i++) {
                    vTaskDelay(pdMS_TO_TICKS(30));
                    int8_t w[128];
                    uint8_t n = sound_comm_get_waveform(w, sizeof(w));
                    for (uint8_t k = 0; k < n; k++) {
                        int a = (int)w[k];
                        if (a < 0) a = -a;
                        if (a > peak) peak = a;
                    }
                }
                sound_comm_set_wave_stream(false);
                ESP_LOGI(TAG, "wvp left peak = %d", peak);
            }
            else if (strcmp(line, "lq") == 0) {
                float a0 = 0.0f, a1 = 0.0f;
                motor_comm_get_angle_f(0, &a0);
                motor_comm_get_angle_f(1, &a1);
                ESP_LOGI(TAG, "LQ m0=%.1f m1=%.1f step=%u playing=%d",
                         (double)a0, (double)a1,
                         (unsigned)looper_get_cur_step(),
                         (int)looper_is_playing());
            }
            /* oc<n> = global octave (-2..+2) — same CMD the Beat & Sampler
             * page's octave knob sends; oc0 clears a leftover bend. */
            else if (line[0] == 'o' && line[1] == 'c' &&
                     ((line[2] >= '0' && line[2] <= '9') || line[2] == '-')) {
                int8_t oct = (int8_t)atoi(&line[2]);
                ESP_LOGI(TAG, "SIM: global octave -> %d", (int)oct);
                sound_comm_send_fast(CMD_SET_OCTAVE, (const uint8_t *)&oct, 1);
            }
            else if (strcmp(line, "sk") == 0) { ESP_LOGI(TAG, "SIM: SEQ key C4"); seq_key_event(60, 100, true); vTaskDelay(pdMS_TO_TICKS(150)); seq_key_event(60, 100, false); }
            else if (strcmp(line, "sh") == 0) { ESP_LOGI(TAG, "SIM: SEQ C-HIGH key"); seq_key_event(72, 100, true); vTaskDelay(pdMS_TO_TICKS(150)); seq_key_event(72, 100, false); }
            else if (line[0] == 's' && line[1] == 'n' &&
                     line[2] >= '0' && line[2] <= '9') {
                int key = atoi(&line[2]);            /* sn0 = C4 … sn12 = C5 */
                ESP_LOGI(TAG, "SIM: SEQ key %d", key);
                seq_key_event((uint8_t)(60 + key), 100, true);
                vTaskDelay(pdMS_TO_TICKS(120));
                seq_key_event((uint8_t)(60 + key), 100, false);
            }
            else if (line[0] == 's' && line[1] == 'o' &&
                     line[2] >= '0' && line[2] <= '3' && line[3] == '\0') {
                ESP_LOGI(TAG, "SIM: open popup %c", line[2]);
                seq_debug_open_popup((uint8_t)(line[2] - '0'));
            }
            else if (strcmp(line, "sq?") == 0) { ESP_LOGI(TAG, "sq? transport=%d armed=%d track=%u head=%u/%u bars=%u bpm=%u popup=%d", (int)seq_get_transport(), seq_rec_is_armed() ? 1 : 0, (unsigned)seq_get_selected_track(), (unsigned)seq_get_track_head(seq_get_selected_track()), (unsigned)seq_get_track_loop_steps(seq_get_selected_track()), (unsigned)seq_get_track_bars(seq_get_selected_track()), (unsigned)seq_get_bpm(), (int)seq_get_popup()); }
            else if (strcmp(line, "sL") == 0) { ESP_LOGI(TAG, "SIM: cycle loop bars"); seq_debug_cycle_bars(); }
            else if (strcmp(line, "sc") == 0) { ESP_LOGI(TAG, "SIM: clear all tracks"); seq_debug_clear_all(); }
            else if (strcmp(line, "rf") == 0) {
                uint32_t c, d, g, b, sec[5];
                seq_ui_section_stats(&sec);      /* read before the reset */
                seq_ui_stats(&c, &d, &g, &b, true);
                ESP_LOGI(TAG, "RF ui=%u defer=%u maxgap=%ums busy=%ums"
                              " | hdr=%u rows=%u str=%u read=%u pop=%u (us)"
                              " | m1cmd=%u m1mode=%u",
                         (unsigned)c, (unsigned)d, (unsigned)g, (unsigned)b,
                         (unsigned)sec[0], (unsigned)sec[1], (unsigned)sec[2],
                         (unsigned)sec[3], (unsigned)sec[4],
                         (unsigned)motor_comm_m1_cmds(),
                         (unsigned)motor_comm_m1_mode_cmds());
            }
            else if (strcmp(line, "mem") == 0) {                lv_mem_monitor_t mon; lv_mem_monitor(&mon);
                ESP_LOGI(TAG, "LVGL pool: %u%% used, %u bytes free, biggest %u, frag %u%%",
                         (unsigned)mon.used_pct, (unsigned)mon.free_size,
                         (unsigned)mon.free_biggest_size, (unsigned)mon.frag_pct);
                ESP_LOGI(TAG, "reset reason: %d", (int)esp_reset_reason());
                ESP_LOGI(TAG, "heap: internal %u B free (largest %u)",
                         (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                         (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
                ESP_LOGI(TAG, "PSRAM: %u KB free of %u KB",
                         (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
                         (unsigned)(heap_caps_get_total_size(MALLOC_CAP_SPIRAM) / 1024));
            }
            else if (strcmp(line, "sl") == 0) {
                for (uint16_t sl = 258; sl < 360; sl++) {
                    const char *nm = beat_sampler_slot_name_ro(sl);
                    if (nm && nm[0]) ESP_LOGI(TAG, "SLOT %u = %s", (unsigned)sl, nm);
                }
                ESP_LOGI(TAG, "SLOT list done");
            }
            else if (strcmp(line, "sdt") == 0) {
                ESP_LOGI(TAG, "SIM: SD make test files");
                sound_comm_send(CMD_SD_MAKE_TEST, NULL, 0);
            }
            else if (strcmp(line, "bs?") == 0) {
                ESP_LOGI(TAG, "SIM: browser dump");
                beat_sampler_debug_browser();
            }
            else if (line[0] == 's' && line[1] == 'b' &&
                     line[2] >= '0' && line[2] <= '9' && line[3] == '\0') {
                int r = line[2] - '0';
                ESP_LOGI(TAG, "SIM: picker cursor %d", r);
                beat_sampler_debug_cursor(r);
            }
            else if (strcmp(line, "st?") == 0) { seq_debug_dump_tracks(); }
            else if (strcmp(line, "lx") == 0) {
                uint16_t lit = 0, grey = 0;
                ESP_LOGI(TAG, "SIM: LED dump");
                seq_head_key_masks(false, &lit, &grey);
                ESP_LOGI(TAG, "SIM: seq step keys sel=0x%03X mute=0x%03X tr=%d",
                         (unsigned)lit, (unsigned)grey,
                         (int)seq_get_transport());
                seq_head_key_masks(true, &lit, &grey);
                ESP_LOGI(TAG, "SIM: seq step keys all=0x%03X mute=0x%03X",
                         (unsigned)lit, (unsigned)grey);
                board_led_debug_dump();
            }
            else if (strcmp(line, "mw") == 0) {
                /* Bench probe: sample both motors at Board B's ~20 ms status
                 * cadence for 4 s and report the peak-to-peak sway and how
                 * often the direction flips — a ringing detent shows up as a
                 * large pp with many reversals. */
                uint32_t gen = motor_comm_get_status_generation();
                float mn[2] = { 1e9f, 1e9f }, mx[2] = { -1e9f, -1e9f };
                float first[2] = { 0.0f, 0.0f }, last[2] = { 0.0f, 0.0f };
                bool  seeded[2] = { false, false };
                int   n = 0, rev[2] = { 0, 0 }, dir[2] = { 0, 0 };
                int64_t t0 = esp_timer_get_time();
                while ((esp_timer_get_time() - t0) < 4000000) {
                    uint32_t g = motor_comm_get_status_generation();
                    if (g != gen) {
                        gen = g;
                        n++;
                        for (uint8_t m = 0; m < 2; m++) {
                            float a;
                            if (motor_comm_get_angle_f(m, &a) != ESP_OK) continue;
                            if (!seeded[m]) {
                                seeded[m] = true;
                                first[m]  = last[m] = a;
                            }
                            float rel = a - first[m];
                            while (rel > 180.0f) rel -= 360.0f;
                            while (rel < -180.0f) rel += 360.0f;
                            if (rel < mn[m]) mn[m] = rel;
                            if (rel > mx[m]) mx[m] = rel;
                            float d = rel - last[m];
                            if (d > 0.15f || d < -0.15f) {
                                int nd = (d > 0.0f) ? 1 : -1;
                                if (dir[m] && nd != dir[m]) rev[m]++;
                                dir[m] = nd;
                                last[m] = rel;
                            }
                        }
                    }
                    vTaskDelay(pdMS_TO_TICKS(1));
                }
                ESP_LOGI(TAG, "MW n=%d M0 pp=%.2f rev=%d (~%.1fHz) | "
                              "M1 pp=%.2f rev=%d (~%.1fHz)",
                         n, mx[0] - mn[0], rev[0], rev[0] / 8.0f,
                         mx[1] - mn[1], rev[1], rev[1] / 8.0f);
            }
            else if (line[0] == 'b' && line[1] >= '0' && line[1] <= '9') {
                ESP_LOGI(TAG, "SIM: set loop bars -> %d", atoi(&line[1]));
                seq_debug_set_bars(atoi(&line[1]));
            }
            else if (line[0] == 'v' && line[1] >= '1' && line[1] <= '4' &&
                     line[2] >= '0' && line[2] <= '9') {
                ESP_LOGI(TAG, "SIM: T%c volume -> %d", line[1], atoi(&line[2]));
                seq_debug_set_volume((uint8_t)(line[1] - '1'),
                                     (uint8_t)atoi(&line[2]));
            }
            else if (line[0] == 'm' && line[1] == 'u' &&
                     line[2] >= '1' && line[2] <= '4') {
                ESP_LOGI(TAG, "SIM: T%c mute toggle", line[2]);
                seq_toggle_track_mute((uint8_t)(line[2] - '1'));
            }
            else if (line[0] == 'w' && ((line[1] >= '0' && line[1] <= '9') ||
                                       ((line[1] == '-' || line[1] == '+') &&
                                        line[2] >= '0' && line[2] <= '9'))) {
                bool rel = (line[1] == '-' || line[1] == '+');
                ESP_LOGI(TAG, "SIM: M1 notch %s%d", rel ? "rel " : "",
                         atoi(&line[1]));
                seq_debug_notch(atoi(&line[1]), rel);
            }
            else if (line[0] == 'm' && ((line[1] >= '0' && line[1] <= '9') ||
                                        ((line[1] == '-' || line[1] == '+') &&
                                         line[2] >= '0' && line[2] <= '9'))) {
                bool rel = (line[1] == '-' || line[1] == '+');
                ESP_LOGI(TAG, "SIM: M0 notch %s%d", rel ? "rel " : "",
                         atoi(&line[1]));
                seq_debug_m0_notch(atoi(&line[1]), rel);
            }
            else if (strcmp(line, "pb") == 0) { ESP_LOGI(TAG, "SIM: log next 20 pulses"); seq_debug_log_pulses(20); }
            else if (strcmp(line, "nb") == 0) { ESP_LOGI(TAG, "SIM: log next 30 notch frames"); seq_debug_log_notches(30); }
            else if (strcmp(line, "ev") == 0) { ESP_LOGI(TAG, "SIM: log next 40 sequencer events"); seq_debug_log_events(40); }
            else if (line[0] == 'i' && ((line[1] >= '0' && line[1] <= '9') ||
                                        (line[1] == '-' && line[2] >= '0' && line[2] <= '9'))) {
                ESP_LOGI(TAG, "SIM: inject M1 frame %d", atoi(&line[1]));
                seq_debug_inject_m1(atoi(&line[1]));
            }
            else if (line[0] == 'j' && ((line[1] >= '0' && line[1] <= '9') ||
                                        (line[1] == '-' && line[2] >= '0' && line[2] <= '9'))) {
                ESP_LOGI(TAG, "SIM: inject M0 frame %d", atoi(&line[1]));
                seq_debug_inject_m0(atoi(&line[1]));
            }
            else if (strcmp(line, "ch") == 0) {
                ESP_LOGI(TAG, "SIM: chord C4 E4 G4");
                seq_key_event(60, 100, true);
                seq_key_event(64, 100, true);
                seq_key_event(67, 100, true);
                vTaskDelay(pdMS_TO_TICKS(400));
                seq_key_event(60, 100, false);
                seq_key_event(64, 100, false);
                seq_key_event(67, 100, false);
            }
            else if (strcmp(line, "fq") == 0) {
                ESP_LOGI(TAG, "SIM: fast sequence C4 E4 G4 C5");
                seq_key_event(60, 100, true); vTaskDelay(pdMS_TO_TICKS(25)); seq_key_event(60, 100, false);
                seq_key_event(64, 100, true); vTaskDelay(pdMS_TO_TICKS(25)); seq_key_event(64, 100, false);
                seq_key_event(67, 100, true); vTaskDelay(pdMS_TO_TICKS(25)); seq_key_event(67, 100, false);
                seq_key_event(72, 100, true); vTaskDelay(pdMS_TO_TICKS(25)); seq_key_event(72, 100, false);
            }
            else if (strcmp(line, "sp?") == 0) { ESP_LOGI(TAG, "SIM: pattern dump"); seq_debug_dump_pattern(); }
            else if (strcmp(line, "mi?") == 0) { ESP_LOGI(TAG, "SIM: mic status request"); sound_comm_mic_cmd(2); }
            else if (strcmp(line, "mv0") == 0)   { ESP_LOGI(TAG, "SIM: mic vol -> 0");   synthesizer_app_set_mic_vol(0); }
            else if (strcmp(line, "mv25") == 0)  { ESP_LOGI(TAG, "SIM: mic vol -> 25");  synthesizer_app_set_mic_vol(25); }
            else if (strcmp(line, "mv50") == 0)  { ESP_LOGI(TAG, "SIM: mic vol -> 50");  synthesizer_app_set_mic_vol(50); }
            else if (strcmp(line, "mv100") == 0) { ESP_LOGI(TAG, "SIM: mic vol -> 100"); synthesizer_app_set_mic_vol(100); }
            else if (strcmp(line, "vu") == 0) { sound_comm_set_vu_stream(true); ESP_LOGI(TAG, "SIM: VU stream ON"); }
            else if (strcmp(line, "vu?") == 0) { ESP_LOGI(TAG, "vu? level=%u", (unsigned)sound_comm_get_vu_level()); }
            /* vo<N> = set the current mode's volume on all three outputs at
             * once (remote-test equivalent of the nav M1 knob).  Used to check
             * the post-fader VU/scope at a known gain. */
            else if (strncmp(line, "vo", 2) == 0 && line[2] >= '0' && line[2] <= '9') {
                uint8_t v = (uint8_t)atoi(&line[2]);
                if (v > 100) v = 100;
                synth_mode_t m = s_current_mode;
                s_synth_state.mode_spk_vol[m] = v;
                s_synth_state.mode_hp_vol[m]  = v;
                s_synth_state.mode_usb_vol[m] = v;
                s_synth_state.speaker_vol = v;
                s_synth_state.hp_vol = v;
                s_synth_state.usb_vol = v;
                if (m != SYNTH_MODE_DJ_MIXER) s_synth_vol_mode = m;
                sound_comm_set_usb_vol(v);
                apply_source_gains(true);
                ESP_LOGI(TAG, "SIM: volume [%s] = %u%% (nav reads %u%%)",
                         synthesizer_app_mode_name(m), (unsigned)v,
                         (unsigned)synthesizer_app_current_nav_volume());
            }
            /* lk? = A<->C link health: pong freshness, wave frames, csum errors */
            else if (strcmp(line, "lk?") == 0) {
                ESP_LOGI(TAG, "lk? alive=%d wave_gen=%lu csum_err=%lu vu=%u hp=%d",
                         (int)sound_comm_is_alive(),
                         (unsigned long)sound_comm_get_wave_gen(),
                         (unsigned long)sound_comm_get_csum_errors(),
                         (unsigned)sound_comm_get_vu_level(),
                         (int)s_hp_plugged);
            }
            /* an? = running LVGL animations (a scrolling label keeps one
             * alive; 0 on a page where nothing is animating) plus the real
             * paint rate, measured over 500 ms. */
            else if (strcmp(line, "an?") == 0) {
                uint32_t f0 = s_flush_count;
                int64_t  t0 = esp_timer_get_time();
                vTaskDelay(pdMS_TO_TICKS(500));
                int64_t  dt_us = esp_timer_get_time() - t0;
                uint32_t flushes = s_flush_count - f0;
                ESP_LOGI(TAG, "an? running=%u flush=%lu/s",
                         (unsigned)lv_anim_count_running(),
                         (unsigned long)(dt_us > 0
                             ? (uint32_t)((uint64_t)flushes * 1000000ULL
                                          / (uint64_t)dt_us)
                             : 0U));
            }
            /* sf? = fast shaft telemetry health: frame rate from Board B and
             * how fresh the last absolute angle is.  Verifies the Turntable's
             * 2 ms path end to end. */
            else if (strcmp(line, "sf?") == 0) {
                uint32_t g0 = motor_comm_shaft_generation();
                uint32_t p0 = sound_comm_get_dj_shaft_count();
                int64_t  t0 = esp_timer_get_time();
                vTaskDelay(pdMS_TO_TICKS(500));
                uint32_t g1 = motor_comm_shaft_generation();
                uint32_t p1 = sound_comm_get_dj_shaft_count();
                int64_t  dt_us = esp_timer_get_time() - t0;
                float m1_deg = 0.0f, m1_rate = 0.0f;
                motor_comm_get_shaft(1, &m1_deg, &m1_rate);
                uint32_t frames = g1 - g0;
                ESP_LOGI(TAG, "sf? shaft=%lu/%lldms (%.0f Hz) "
                              "dj_shaft=%lu (%.0f Hz) M1=%.2fdeg %.1fdeg/s",
                         (unsigned long)frames, (long long)(dt_us / 1000),
                         dt_us > 0 ? 1000000.0f * (float)frames / (float)dt_us
                                   : 0.0f,
                         (unsigned long)(p1 - p0),
                         dt_us > 0 ? 1000000.0f * (float)(p1 - p0) / (float)dt_us
                                   : 0.0f,
                         (double)m1_deg, (double)m1_rate);
            }
            /* vuf<n> = pin the VU meter at n bars (0 = live audio) */
            else if (line[0] == 'v' && line[1] == 'u' && line[2] == 'f') {
                int n = atoi(&line[3]);
                if (n < 0) n = 0;
                if (n > 22) n = 22;
                freeplay_debug_force_vu((uint8_t)n);
                ESP_LOGI(TAG, "SIM: VU forced to %d bars", n);
            }
            else if (strcmp(line, "vb") == 0) { s_vu_probe_max = 0; s_vu_probe_start_us = esp_timer_get_time(); s_vu_probe_active = true; ESP_LOGI(TAG, "SIM: VU probe armed (5s)"); }
            else if (strcmp(line, "vr?") == 0) { s_vu_probe_active = false; ESP_LOGI(TAG, "vu probe max=%u", (unsigned)s_vu_probe_max); }
            /* ut = toggle Board C USB-Audio role (same path as the
             * Settings C# key) — lets the host role be flipped remotely
             * so Board C can be flashed without touching the panel. */
            else if (strcmp(line, "ut") == 0) {
                s_synth_state.usb_audio_enabled = !s_synth_state.usb_audio_enabled;
                synth_state_save_hw_settings(&s_synth_state);
                sound_comm_set_usb_audio(s_synth_state.usb_audio_enabled);
                ESP_LOGI(TAG, "SIM: USB-Audio -> %s; Board C reboot requested",
                         s_synth_state.usb_audio_enabled ? "ON" : "OFF");
            }
            /* TEMP DEBUG — state probe + slot jump for remote diagnosis */
            else if (strcmp(line, "bs?") == 0) {
                ESP_LOGI(TAG, "bs? btns=%d%d%d%d mode=%d sfx=%d fileexp=%d "
                         "fx=%u user=%d oct#=%u",
                         s_btn_aux1_pressed, s_btn_aux2_pressed,
                         s_btn_aux3_pressed, s_btn_fn_pressed,
                         (int)synthesizer_app_get_mode(), sfx_mode_is_active(),
                         beat_sampler_is_file_explorer_active(),
                         (unsigned)sfx_get_current_fx(),
                         (int)beat_sampler_slot_is_user(sfx_get_current_fx()),
                         (unsigned)s_oct_poll_count);
            }
            else if (strcmp(line, "j3") == 0) { sfx_mode_set_fx(300); ESP_LOGI(TAG, "jump fx=300"); }
            else if (strcmp(line, "sdb") == 0) { sd_browser_debug_dump(); }
            /* DEBUG — Waveform Trim remote testing */
            else if (strcmp(line, "t1") == 0) { ESP_LOGI(TAG, "SIM: TRIM enter"); beat_sampler_debug_trim_enter(); }
            else if (strcmp(line, "t2") == 0) { ESP_LOGI(TAG, "SIM: TRIM start +2%%"); beat_sampler_debug_trim_nudge(0, 2.0f); }
            else if (strcmp(line, "t3") == 0) { ESP_LOGI(TAG, "SIM: TRIM end -2%%"); beat_sampler_debug_trim_nudge(1, 2.0f); }
            else if (strcmp(line, "n1") == 0) { ESP_LOGI(TAG, "SIM: key C press"); sound_comm_send_keypress_bits(0x0001); vTaskDelay(pdMS_TO_TICKS(200)); sound_comm_send_keypress_bits(0x0000); }
            else if (strncmp(line, "kb", 2) == 0 && line[2] != '\0') {
                /* kb<hex> = hold that key bitmask for 3 s (SIM). */
                const uint32_t mask = (uint32_t)strtoul(line + 2, NULL, 16);
                ESP_LOGI(TAG, "SIM: key bits 0x%04x hold", (unsigned)mask);
                /* Board C diffs consecutive masks: the first frame after a
                 * gap is adopted as the baseline, so prime it with "no keys"
                 * or the whole hold looks like "no change". */
                sound_comm_send_keypress_bits(0);
                vTaskDelay(pdMS_TO_TICKS(60));
                for (int i = 0; i < 40; i++) {
                    sound_comm_send_keypress_bits((uint16_t)mask);
                    vTaskDelay(pdMS_TO_TICKS(100));
                }
                sound_comm_send_keypress_bits(0);
                vTaskDelay(pdMS_TO_TICKS(100));
                sound_comm_send_keypress_bits(0);
            }
            else if (strcmp(line, "nf") == 0) {
                /* Fn tap: opens the mode-nav overlay, releasing jumps to the
                 * highlighted mode.  Call the edge handler directly — the GPIO
                 * scan would overwrite the global on the next poll. */
                ESP_LOGI(TAG, "SIM: Fn tap (nav)");
                fn_key_state_update(true);
                vTaskDelay(pdMS_TO_TICKS(300));
                fn_key_state_update(false);
                vTaskDelay(pdMS_TO_TICKS(600));
            }
            /* ma<deg> = command M0 to an absolute angle (0..359), centideg
             * resolution — lets the harness sweep the disc and check that
             * the menu bar tracks it between detents. */
            else if (line[0] == 'm' && line[1] == 'a' && line[2] >= '0' &&
                     line[2] <= '9') {
                int deg = atoi(&line[2]);
                if (deg >= 0 && deg < 360) {
                    ESP_LOGI(TAG, "SIM: M0 -> %d.00 deg", deg);
                    motor_comm_set_angle(0, (uint16_t)(deg * 100));
                }
            }
            /* mb<deg> = M1 to an absolute angle (harness nudge, like ma) */
            else if (line[0] == 'm' && line[1] == 'b' && line[2] >= '0' &&
                     line[2] <= '9') {
                int deg = atoi(&line[2]);
                if (deg >= 0 && deg < 360) {
                    ESP_LOGI(TAG, "SIM: M1 -> %d.00 deg", deg);
                    motor_comm_set_angle(1, (uint16_t)(deg * 100));
                }
            }
            /* fxs / fxx = open / close the Sound FX browser (Free Play AUX2) */
            else if (strcmp(line, "fxs") == 0) {
                ESP_LOGI(TAG, "SIM: SFX browser open");
                sfx_mode_enter();
                synthesizer_app_show_page(PAGE_SFX);
            }
            else if (strcmp(line, "fxx") == 0) {
                ESP_LOGI(TAG, "SIM: SFX browser close");
                sfx_mode_exit();
                if (s_current_mode == SYNTH_MODE_FREE_PLAY ||
                    s_current_mode == SYNTH_MODE_CHORD) {
                    freeplay_set_patch(sfx_get_current_fx());
                }
                apply_motor_table(s_current_mode);
                if (s_current_mode == SYNTH_MODE_FREE_PLAY) {
                    freeplay_restore_motor_state();
                    sfx_exit_sync_freeplay_octave();
                }
                synthesizer_app_show_page(PAGE_MAIN);
            }
            /* sfx<N> = apply factory FX N directly on Board C, bypassing the
             * browser.  Lets a specific patch be tested without spinning M0
             * through hundreds of detents (e.g. sfx256, the 100-osc piano). */
            else if (strncmp(line, "sfx", 3) == 0 && line[3] >= '0' &&
                     line[3] <= '9') {
                int fx = atoi(&line[3]);
                ESP_LOGI(TAG, "SIM: apply FX %d", fx);
                sound_comm_set_sound_fx((uint16_t)fx);
            }
            /* ng = trace the mode-nav selection bar (60 samples) */
            else if (strcmp(line, "ng") == 0) {
                ESP_LOGI(TAG, "SIM: trace menu bar");
                mode_nav_debug_glide(60);
            }
            /* nl<n> = log n needle ticks (interval + angle), for framerate work */
            else if (line[0] == 'n' && line[1] == 'l' &&
                     line[2] >= '0' && line[2] <= '9') {
                int n = atoi(&line[2]);
                ESP_LOGI(TAG, "SIM: trace needle (%d samples)", n);
                mode_nav_debug_needle((uint16_t)(n > 0 ? n : 1));
            }
            /* nv<n> = simulate M0 picking menu row n (bar still follows
             * the disc, so this only changes the mode Fn-up selects) */
            else if (line[0] == 'n' && line[1] == 'v' &&
                     line[2] >= '0' && line[2] <= '9' && line[3] == '\0') {
                uint8_t row = (uint8_t)(line[2] - '0');
                if (row < mode_nav_visible_count()) {
                    ESP_LOGI(TAG, "SIM: nav row %u (%s)", (unsigned)row,
                             synthesizer_app_mode_name(mode_nav_mode_at(row)));
                    mode_nav_set_selection(mode_nav_mode_at(row));
                    mode_nav_debug_glide(40);
                }
            }
            else if (strcmp(line, "nf0") == 0) { ESP_LOGI(TAG, "SIM: Fn DOWN"); fn_key_state_update(true); }
            else if (strcmp(line, "nf1") == 0) { ESP_LOGI(TAG, "SIM: Fn UP");   fn_key_state_update(false); }
            /* sx1 = the Settings page's AUX1 action on the highlighted row
             * (inside Developer it changes the highlighted row's value) */
            else if (strcmp(line, "sx?") == 0) {
                settings_debug_dump();
            }
            else if (strcmp(line, "sx1") == 0) {
                ESP_LOGI(TAG, "SIM: SETTINGS AUX1 (row %d)", s_settings_cursor);
                settings_handle_aux1();
            }
            /* dev = toggle the Settings → Developer sub-page (harness) */
            else if (strcmp(line, "dev") == 0) {
                if (s_current_mode != SYNTH_MODE_SETTINGS) {
                    ESP_LOGI(TAG, "SIM: open developer page");
                    synthesizer_app_set_mode(SYNTH_MODE_SETTINGS);
                    settings_developer_open();
                } else if (settings_developer_is_active()) {
                    ESP_LOGI(TAG, "SIM: close developer page");
                    settings_developer_close();
                } else {
                    ESP_LOGI(TAG, "SIM: open developer page");
                    settings_developer_open();
                }
            }
            /* dv0 / dv1 = move M0 to that Developer row (harness) */
            else if (settings_developer_is_active() &&
                     (strcmp(line, "dv0") == 0 || strcmp(line, "dv1") == 0)) {
                int row = line[2] - '0';
                ESP_LOGI(TAG, "SIM: developer row %d", row);
                motor_comm_set_angle(0, (uint16_t)(row * 18000));
            }
            /* sm0..sm6 = move M0 to that Settings row (harness) */
            else if (line[0] == 's' && line[1] == 'm' &&
                     line[2] >= '0' && line[2] <= '9' && line[3] == '\0') {
                int row = line[2] - '0';
                if (row < SETTINGS_ITEM_COUNT) {
                    ESP_LOGI(TAG, "SIM: settings row %d", row);
                    motor_comm_set_angle(0, (uint16_t)((uint32_t)row * 36000u /
                                                       SETTINGS_ITEM_COUNT));
                }
            }
            /* ── Factory diag harness (host-driven self-test) ──
             * diag  — switch to Settings and open the Diagnostics page
             * dfake — simulated first self-test (12 keys) + record result
             * dauto — auto-run ALL steps (injected inputs, patterns,
             *         links/codec/speaker/motors) + record each result
             * sfx<N> — apply factory FX N on Board C (test hook)
 * bg?   — background Turntable deck state; bgs = stop it
 * fw    — toggle the Firmware page (enters Settings when elsewhere)
 * dgoN  — park the page on step N (0-8) and run that step
             * dch   — simulate one C-High press (run/rerun current check)
             * dkeyN — simulate piano key N (0-9 → C..A)
             * dfn   — simulate one Fn press (cycles to the next check)
             * dres  — re-print the last recorded results
             * tt    — switch to Turntable (tj1/tj2/tj3 = its AUX buttons)
             * tfn/tfu — press/release Fn outside the diag page
             * tfh   — hold Fn down (keeps the nav overlay up for a capture)
             * tm/tma1/tma2/tma3/tmn/tmu/tms/tmc — MIDI / USB Out page:
             *                   enter, AUX1/AUX2/AUX3, row down/up,
             *                   status dump, cursor readout
             * tfp           — switch to Free Play (mode-switch testing)
             * mem   — LVGL pool + reset reason                         */
            else if (strcmp(line, "diag") == 0) {
                ESP_LOGI(TAG, "DIAG: open requested by harness");
                diag_harness_open();
            }
            /* fw — switch to Settings and open the Firmware page (same idea
             * as "diag": the knobs may not be reachable on a bare board). */
            /* bg? = background deck state; bgs = stop it (the deck keeps
             * playing after the Turntable page is left). */
            else if (strcmp(line, "bg?") == 0) {
                ESP_LOGI(TAG, "bg? background=%d",
                         dj_mode_bg_playing() ? 1 : 0);
            }
            else if (strcmp(line, "bgs") == 0) {
                ESP_LOGI(TAG, "SIM: stop background deck");
                dj_mode_stop_background();
            }
            else if (strcmp(line, "fw") == 0) {
                if (s_current_mode != SYNTH_MODE_SETTINGS) {
                    ESP_LOGI(TAG, "SIM: open firmware page");
                    synthesizer_app_set_mode(SYNTH_MODE_SETTINGS);
                    fw_page_open();
                } else if (fw_page_is_active()) {
                    ESP_LOGI(TAG, "SIM: close firmware page");
                    fw_page_close();
                } else {
                    ESP_LOGI(TAG, "SIM: open firmware page");
                    fw_page_open();
                }
            }
            else if (strcmp(line, "dfake") == 0) {
                ESP_LOGI(TAG, "DIAG: fake self-test requested by harness");
                diag_harness_fake_keys();
            }
            else if (strcmp(line, "dauto") == 0) {
                ESP_LOGI(TAG, "DIAG: full auto self-test requested by harness");
                diag_harness_auto_all();
            }
            else if (strcmp(line, "dch") == 0) {
                ESP_LOGI(TAG, "DIAG: C-High press requested by harness");
                diag_harness_chigh();
            }
            else if (line[0] == 'd' && line[1] == 'k' && line[2] == 'e' &&
                     line[3] == 'y' && line[4] >= '0' && line[4] <= '9' &&
                     line[5] == '\0') {
                ESP_LOGI(TAG, "DIAG: key %c requested by harness", line[4]);
                diag_harness_key((uint8_t)(60 + (line[4] - '0')));
            }
            else if (strcmp(line, "dfn") == 0) {
                ESP_LOGI(TAG, "DIAG: Fn press requested by harness");
                diag_harness_fn();
            }
            else if (line[0] == 'd' && line[1] == 'g' && line[2] == 'o' &&
                     line[3] >= '0' && line[3] <= '9' && line[4] == '\0') {
                ESP_LOGI(TAG, "DIAG: goto step %c requested by harness",
                         line[3]);
                diag_harness_goto((uint8_t)(line[3] - '0'));
            }
            else if (strcmp(line, "dres") == 0) {
                diag_harness_report();
            }
            n = 0;
        } else {
            if (n >= (int)sizeof(line) - 1) {       /* keep last chars */
                memmove(line, line + 1, sizeof(line) - 2);
                n = sizeof(line) - 2;
            }
            line[n++] = c;
        }
    }
}

/* TEMPORARY: 1 px white strip on the four screen edges.  Lives on the top
 * layer so it stays visible over every page.  Delete edge_strips_create()
 * (and its call below) to remove it. */
static void edge_strips_create(void)
{
    static const lv_area_t edges[4] = {
        { 0, 0, LCD_H_RES - 1, 0 },                        /* top    */
        { 0, LCD_V_RES - 1, LCD_H_RES - 1, LCD_V_RES - 1 }, /* bottom */
        { 0, 0, 0, LCD_V_RES - 1 },                        /* left   */
        { LCD_H_RES - 1, 0, LCD_H_RES - 1, LCD_V_RES - 1 }, /* right  */
    };
    lv_obj_t *top = lv_layer_top();
    for (int i = 0; i < 4; i++) {
        lv_obj_t *o = lv_obj_create(top);
        lv_obj_set_pos(o, edges[i].x1, edges[i].y1);
        lv_obj_set_size(o, edges[i].x2 - edges[i].x1 + 1,
                        edges[i].y2 - edges[i].y1 + 1);
        lv_obj_set_style_bg_color(o, lv_color_white(), 0);
        lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(o, 0, 0);
        lv_obj_set_style_outline_width(o, 0, 0);
        lv_obj_set_style_radius(o, 0, 0);
        lv_obj_set_style_pad_all(o, 0, 0);
        lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    }
    ESP_LOGI(TAG, "edge strips: 1 px white frame on all four edges");
}

static void create_ui(lv_display_t *disp) {
    (void)disp;

    /* Synth panel from Figma MD-1 design (PAGE_MAIN) */
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0a0a0e), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(scr, 0, 0);

    /* PAGE_BOOT — splash screen shown during init */
    s_page_objs[PAGE_BOOT] = lv_obj_create(scr);
    lv_obj_set_size(s_page_objs[PAGE_BOOT], LCD_H_RES, LCD_V_RES);
    lv_obj_set_pos(s_page_objs[PAGE_BOOT], 0, 0);
    lv_obj_set_style_bg_color(s_page_objs[PAGE_BOOT], lv_color_hex(0x0a0a0e), 0);
    lv_obj_set_style_bg_opa(s_page_objs[PAGE_BOOT], LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_page_objs[PAGE_BOOT], 0, 0);
    lv_obj_set_style_pad_all(s_page_objs[PAGE_BOOT], 0, 0);
    lv_obj_set_scrollbar_mode(s_page_objs[PAGE_BOOT], LV_SCROLLBAR_MODE_OFF);
    {
        s_boot_logo = lv_label_create(s_page_objs[PAGE_BOOT]);
        lv_label_set_text(s_boot_logo, "MD-7");
        lv_obj_set_style_text_font(s_boot_logo, &md7_boot, 0);
        lv_obj_set_style_text_letter_space(s_boot_logo, 1, 0);
        lv_obj_set_style_text_color(s_boot_logo, lv_color_hex(0x00FFCC), 0);
        lv_obj_align(s_boot_logo, LV_ALIGN_CENTER, 0, -20);

        /* Progress bar below logo */
        s_boot_bar = lv_bar_create(s_page_objs[PAGE_BOOT]);
        lv_obj_set_size(s_boot_bar, 300, 6);
        lv_obj_align(s_boot_bar, LV_ALIGN_CENTER, 0, 22);
        lv_bar_set_range(s_boot_bar, 0, 100);
        lv_bar_set_value(s_boot_bar, 0, LV_ANIM_OFF);
        /* Visible empty-state: grey track, light fill, thin border */
        lv_obj_set_style_bg_color(s_boot_bar, lv_color_hex(0x333333), LV_PART_MAIN);
        lv_obj_set_style_bg_color(s_boot_bar, lv_color_hex(0xCCCCCC), LV_PART_INDICATOR);
        lv_obj_set_style_radius(s_boot_bar, LV_RADIUS_CIRCLE, LV_PART_MAIN);
        lv_obj_set_style_radius(s_boot_bar, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
        lv_obj_set_style_border_width(s_boot_bar, 1, 0);
        lv_obj_set_style_border_color(s_boot_bar, lv_color_hex(0x555555), 0);
        s_boot_bar_value = 0;
        s_boot_bar_slow = 0;
        s_boot_bar_timer = lv_timer_create(boot_bar_anim_cb, 20, NULL);

        /* Boot failure code (hidden until a board/FOC error occurs). */
        s_boot_err = lv_label_create(s_page_objs[PAGE_BOOT]);
        lv_obj_set_style_text_font(s_boot_err, &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(s_boot_err, lv_color_hex(0xFFFFFF), 0);
        lv_label_set_text(s_boot_err, "");
        lv_obj_align(s_boot_err, LV_ALIGN_CENTER, 0, 14);
        lv_obj_add_flag(s_boot_err, LV_OBJ_FLAG_HIDDEN);
    }
    ESP_LOGI(TAG, "create_ui: boot page");

    /* PAGE_MAIN — synth panel (hidden until init complete) */
    s_page_objs[PAGE_MAIN] = lv_obj_create(scr);
    lv_obj_set_size(s_page_objs[PAGE_MAIN], LCD_H_RES, LCD_V_RES);
    lv_obj_set_pos(s_page_objs[PAGE_MAIN], 0, 0);
    lv_obj_set_style_bg_opa(s_page_objs[PAGE_MAIN], LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_page_objs[PAGE_MAIN], 0, 0);
    lv_obj_set_style_pad_all(s_page_objs[PAGE_MAIN], 0, 0);
    lv_obj_set_scrollbar_mode(s_page_objs[PAGE_MAIN], LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(s_page_objs[PAGE_MAIN], LV_OBJ_FLAG_HIDDEN);  /* hidden until init done */

    /* Phase 1.2: Free Play dynamic overlay (vibrant UI) */
    freeplay_ui_create(s_page_objs[PAGE_MAIN]);
    ESP_LOGI(TAG, "create_ui: freeplay");

    /* Chord mode UI — own patch chip + centered chord display */
    chord_ui_create(s_page_objs[PAGE_MAIN]);
    ESP_LOGI(TAG, "create_ui: chord");

    /* PAGE_EFFECTS — effects config page */
    s_page_objs[PAGE_EFFECTS] = lv_obj_create(scr);
    lv_obj_set_size(s_page_objs[PAGE_EFFECTS], LCD_H_RES, LCD_V_RES);
    lv_obj_set_pos(s_page_objs[PAGE_EFFECTS], 0, 0);
    lv_obj_set_style_bg_color(s_page_objs[PAGE_EFFECTS], lv_color_hex(0x0a0a0e), 0);
    lv_obj_set_style_bg_opa(s_page_objs[PAGE_EFFECTS], LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_page_objs[PAGE_EFFECTS], 0, 0);
    lv_obj_set_scrollbar_mode(s_page_objs[PAGE_EFFECTS], LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(s_page_objs[PAGE_EFFECTS], LV_OBJ_FLAG_HIDDEN);
    {
        lv_obj_t *label = lv_label_create(s_page_objs[PAGE_EFFECTS]);
        lv_label_set_text(label, "Effects");
        lv_obj_set_style_text_color(label, lv_color_hex(0x00FFCC), 0);
        lv_obj_set_style_text_font(label, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_width(label, 70);
        lv_obj_set_pos(label, 341, -3);  /* same as PLAY/PAUSE in Drum Looper */
    }

    /* PAGE_MOTOR_ASSIGN — motor assignment page (placeholder) */
    s_page_objs[PAGE_MOTOR_ASSIGN] = lv_obj_create(scr);
    lv_obj_set_size(s_page_objs[PAGE_MOTOR_ASSIGN], LCD_H_RES, LCD_V_RES);
    lv_obj_set_pos(s_page_objs[PAGE_MOTOR_ASSIGN], 0, 0);
    lv_obj_set_style_bg_color(s_page_objs[PAGE_MOTOR_ASSIGN], lv_color_hex(0x0a0a0e), 0);
    lv_obj_set_style_bg_opa(s_page_objs[PAGE_MOTOR_ASSIGN], LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_page_objs[PAGE_MOTOR_ASSIGN], 0, 0);
    lv_obj_set_scrollbar_mode(s_page_objs[PAGE_MOTOR_ASSIGN], LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(s_page_objs[PAGE_MOTOR_ASSIGN], LV_OBJ_FLAG_HIDDEN);
    {
        lv_obj_t *label = lv_label_create(s_page_objs[PAGE_MOTOR_ASSIGN]);
        lv_label_set_text(label, "Motor Assign");
        lv_obj_set_style_text_color(label, lv_color_hex(0x00FFCC), 0);
        lv_obj_set_style_text_font(label, &lv_font_montserrat_14, 0);
        lv_obj_set_pos(label, 1, -3);
    }

    /* PAGE_SETTINGS — scrollable settings list (Phase 1.1) */
    s_page_objs[PAGE_SETTINGS] = lv_obj_create(scr);
    lv_obj_set_size(s_page_objs[PAGE_SETTINGS], LCD_H_RES, LCD_V_RES);
    lv_obj_set_pos(s_page_objs[PAGE_SETTINGS], 0, 0);
    lv_obj_set_style_bg_color(s_page_objs[PAGE_SETTINGS], lv_color_hex(0x0a0a0e), 0);
    lv_obj_set_style_bg_opa(s_page_objs[PAGE_SETTINGS], LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_page_objs[PAGE_SETTINGS], 0, 0);
    /* Square corners and no padding, like the Fn overlay: the default theme
     * rounds every object by 7 px (black arcs in the corners) and a 4 px pad
     * would shift every row off the panel edge. */
    lv_obj_set_style_radius(s_page_objs[PAGE_SETTINGS], 0, 0);
    lv_obj_set_style_pad_all(s_page_objs[PAGE_SETTINGS], 0, 0);
    lv_obj_set_scrollbar_mode(s_page_objs[PAGE_SETTINGS], LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(s_page_objs[PAGE_SETTINGS], LV_OBJ_FLAG_HIDDEN);
    settings_page_create(s_page_objs[PAGE_SETTINGS]);
    ESP_LOGI(TAG, "create_ui: settings");

    /* PAGE_SFX — Sound FX browser overlay */
    s_page_objs[PAGE_SFX] = lv_obj_create(scr);
    lv_obj_set_size(s_page_objs[PAGE_SFX], LCD_H_RES, LCD_V_RES);
    lv_obj_set_pos(s_page_objs[PAGE_SFX], 0, 0);
    lv_obj_set_style_bg_color(s_page_objs[PAGE_SFX], lv_color_hex(0x0a0a0e), 0);
    lv_obj_set_style_bg_opa(s_page_objs[PAGE_SFX], LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_page_objs[PAGE_SFX], 0, 0);
    lv_obj_set_style_pad_all(s_page_objs[PAGE_SFX], 0, 0);   /* full-bleed list */
    lv_obj_set_scrollbar_mode(s_page_objs[PAGE_SFX], LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(s_page_objs[PAGE_SFX], LV_OBJ_FLAG_HIDDEN);
    sfx_page_create(s_page_objs[PAGE_SFX]);
    ESP_LOGI(TAG, "create_ui: sfx");

    /* PAGE_LOOPER — Drum sequencer */
    s_page_objs[PAGE_LOOPER] = lv_obj_create(scr);
    lv_obj_set_size(s_page_objs[PAGE_LOOPER], LCD_H_RES, LCD_V_RES);
    lv_obj_set_pos(s_page_objs[PAGE_LOOPER], 0, 0);
    lv_obj_set_style_bg_color(s_page_objs[PAGE_LOOPER], lv_color_hex(0x0a0a0e), 0);
    lv_obj_set_style_bg_opa(s_page_objs[PAGE_LOOPER], LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_page_objs[PAGE_LOOPER], 0, 0);
    lv_obj_set_style_pad_all(s_page_objs[PAGE_LOOPER], 0, 0);
    lv_obj_set_scrollbar_mode(s_page_objs[PAGE_LOOPER], LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(s_page_objs[PAGE_LOOPER], LV_OBJ_FLAG_HIDDEN);
    sequencer_page_create(s_page_objs[PAGE_LOOPER]);
    ESP_LOGI(TAG, "create_ui: looper");

    /* PAGE_SEQUENCER — placeholder page */
    s_page_objs[PAGE_SEQUENCER] = lv_obj_create(scr);
    lv_obj_set_size(s_page_objs[PAGE_SEQUENCER], LCD_H_RES, LCD_V_RES);
    lv_obj_set_pos(s_page_objs[PAGE_SEQUENCER], 0, 0);
    lv_obj_set_style_bg_color(s_page_objs[PAGE_SEQUENCER], lv_color_hex(0x0a0a0e), 0);
    lv_obj_set_style_bg_opa(s_page_objs[PAGE_SEQUENCER], LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_page_objs[PAGE_SEQUENCER], 0, 0);
    lv_obj_set_style_pad_all(s_page_objs[PAGE_SEQUENCER], 0, 0);
    lv_obj_set_scrollbar_mode(s_page_objs[PAGE_SEQUENCER], LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(s_page_objs[PAGE_SEQUENCER], LV_OBJ_FLAG_HIDDEN);
    sequencer_mode_page_create(s_page_objs[PAGE_SEQUENCER]);
    ESP_LOGI(TAG, "create_ui: sequencer");

    /* PAGE_DJ_MIXER — Turntable (single WAV, M1 platter, M0 pitch) */
    s_page_objs[PAGE_DJ_MIXER] = lv_obj_create(scr);
    lv_obj_set_size(s_page_objs[PAGE_DJ_MIXER], LCD_H_RES, LCD_V_RES);
    lv_obj_set_pos(s_page_objs[PAGE_DJ_MIXER], 0, 0);
    lv_obj_set_style_bg_color(s_page_objs[PAGE_DJ_MIXER], lv_color_hex(0x0a0a0e), 0);
    lv_obj_set_style_bg_opa(s_page_objs[PAGE_DJ_MIXER], LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_page_objs[PAGE_DJ_MIXER], 0, 0);
    lv_obj_set_scrollbar_mode(s_page_objs[PAGE_DJ_MIXER], LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(s_page_objs[PAGE_DJ_MIXER], LV_OBJ_FLAG_HIDDEN);
    dj_mixer_page_create(s_page_objs[PAGE_DJ_MIXER]);
    ESP_LOGI(TAG, "create_ui: turntable");

    s_page_objs[PAGE_DJ_BROWSER] = lv_obj_create(scr);
    lv_obj_set_size(s_page_objs[PAGE_DJ_BROWSER], LCD_H_RES, LCD_V_RES);
    lv_obj_set_pos(s_page_objs[PAGE_DJ_BROWSER], 0, 0);
    lv_obj_set_style_bg_color(s_page_objs[PAGE_DJ_BROWSER], lv_color_hex(0x0a0a0e), 0);
    lv_obj_set_style_bg_opa(s_page_objs[PAGE_DJ_BROWSER], LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_page_objs[PAGE_DJ_BROWSER], 0, 0);
    lv_obj_set_style_pad_all(s_page_objs[PAGE_DJ_BROWSER], 0, 0);
    lv_obj_set_scrollbar_mode(s_page_objs[PAGE_DJ_BROWSER], LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(s_page_objs[PAGE_DJ_BROWSER], LV_OBJ_FLAG_HIDDEN);
    dj_browser_page_create(s_page_objs[PAGE_DJ_BROWSER]);
    ESP_LOGI(TAG, "create_ui: dj browser");

    /* PAGE_MIDI — MIDI / USB Out (transports + M0/M1 behaviour) */
    s_page_objs[PAGE_MIDI] = lv_obj_create(scr);
    lv_obj_set_size(s_page_objs[PAGE_MIDI], LCD_H_RES, LCD_V_RES);
    lv_obj_set_pos(s_page_objs[PAGE_MIDI], 0, 0);
    lv_obj_set_style_bg_color(s_page_objs[PAGE_MIDI], lv_color_hex(0x0a0a0e), 0);
    lv_obj_set_style_bg_opa(s_page_objs[PAGE_MIDI], LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_page_objs[PAGE_MIDI], 0, 0);
    lv_obj_set_style_pad_all(s_page_objs[PAGE_MIDI], 0, 0);
    lv_obj_set_scrollbar_mode(s_page_objs[PAGE_MIDI], LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(s_page_objs[PAGE_MIDI], LV_OBJ_FLAG_HIDDEN);
    midi_page_create(s_page_objs[PAGE_MIDI]);
    ESP_LOGI(TAG, "create_ui: midi/usb out");

    /* PAGE_BEAT_SAMPLER — 13-key kit map (Beat & Sampler) */
    s_page_objs[PAGE_BEAT_SAMPLER] = lv_obj_create(scr);
    lv_obj_set_size(s_page_objs[PAGE_BEAT_SAMPLER], LCD_H_RES, LCD_V_RES);
    lv_obj_set_pos(s_page_objs[PAGE_BEAT_SAMPLER], 0, 0);
    lv_obj_set_style_bg_color(s_page_objs[PAGE_BEAT_SAMPLER], lv_color_hex(0x0a0a0e), 0);
    lv_obj_set_style_bg_opa(s_page_objs[PAGE_BEAT_SAMPLER], LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_page_objs[PAGE_BEAT_SAMPLER], 0, 0);
    lv_obj_set_style_pad_all(s_page_objs[PAGE_BEAT_SAMPLER], 0, 0);
    lv_obj_set_scrollbar_mode(s_page_objs[PAGE_BEAT_SAMPLER], LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(s_page_objs[PAGE_BEAT_SAMPLER], LV_OBJ_FLAG_HIDDEN);
    beat_sampler_page_create(s_page_objs[PAGE_BEAT_SAMPLER]);

    /* PAGE_SD_BROWSER — single-list SD file browser (Beat & Sampler) */
    s_page_objs[PAGE_SD_BROWSER] = lv_obj_create(scr);
    lv_obj_set_size(s_page_objs[PAGE_SD_BROWSER], LCD_H_RES, LCD_V_RES);
    lv_obj_set_pos(s_page_objs[PAGE_SD_BROWSER], 0, 0);
    lv_obj_set_style_bg_color(s_page_objs[PAGE_SD_BROWSER], lv_color_hex(0x0a0a0e), 0);
    lv_obj_set_style_bg_opa(s_page_objs[PAGE_SD_BROWSER], LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_page_objs[PAGE_SD_BROWSER], 0, 0);
    lv_obj_set_style_pad_all(s_page_objs[PAGE_SD_BROWSER], 0, 0);
    lv_obj_set_scrollbar_mode(s_page_objs[PAGE_SD_BROWSER], LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(s_page_objs[PAGE_SD_BROWSER], LV_OBJ_FLAG_HIDDEN);
    sd_browser_page_create(s_page_objs[PAGE_SD_BROWSER]);

    /* PAGE_TRIM — Waveform Trim editor (Beat & Sampler · hold AUX1) */
    s_page_objs[PAGE_TRIM] = lv_obj_create(scr);
    lv_obj_set_size(s_page_objs[PAGE_TRIM], LCD_H_RES, LCD_V_RES);
    lv_obj_set_pos(s_page_objs[PAGE_TRIM], 0, 0);
    lv_obj_set_style_bg_color(s_page_objs[PAGE_TRIM], lv_color_hex(0x0a0a0e), 0);
    lv_obj_set_style_bg_opa(s_page_objs[PAGE_TRIM], LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_page_objs[PAGE_TRIM], 0, 0);
    lv_obj_set_style_pad_all(s_page_objs[PAGE_TRIM], 0, 0);
    lv_obj_set_scrollbar_mode(s_page_objs[PAGE_TRIM], LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(s_page_objs[PAGE_TRIM], LV_OBJ_FLAG_HIDDEN);
    trim_page_create(s_page_objs[PAGE_TRIM]);

    /* PAGE_MIC — USB mic recorder (Beat & Sampler · loader AUX3) */
    s_page_objs[PAGE_MIC] = lv_obj_create(scr);
    lv_obj_set_size(s_page_objs[PAGE_MIC], LCD_H_RES, LCD_V_RES);
    lv_obj_set_pos(s_page_objs[PAGE_MIC], 0, 0);
    lv_obj_set_style_bg_color(s_page_objs[PAGE_MIC], lv_color_hex(0x0a0a0e), 0);
    lv_obj_set_style_bg_opa(s_page_objs[PAGE_MIC], LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_page_objs[PAGE_MIC], 0, 0);
    lv_obj_set_style_pad_all(s_page_objs[PAGE_MIC], 0, 0);
    lv_obj_set_scrollbar_mode(s_page_objs[PAGE_MIC], LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(s_page_objs[PAGE_MIC], LV_OBJ_FLAG_HIDDEN);
    mic_page_create(s_page_objs[PAGE_MIC]);
    ESP_LOGI(TAG, "create_ui: beat sampler");

    /* PAGE_DIAGNOSE — factory self-test (Settings → Diagnostics) */
    s_page_objs[PAGE_DIAGNOSE] = lv_obj_create(scr);
    lv_obj_set_size(s_page_objs[PAGE_DIAGNOSE], LCD_H_RES, LCD_V_RES);
    lv_obj_set_pos(s_page_objs[PAGE_DIAGNOSE], 0, 0);
    lv_obj_set_style_bg_color(s_page_objs[PAGE_DIAGNOSE], lv_color_hex(0x0a0a0e), 0);
    lv_obj_set_style_bg_opa(s_page_objs[PAGE_DIAGNOSE], LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_page_objs[PAGE_DIAGNOSE], 0, 0);
    lv_obj_set_style_pad_all(s_page_objs[PAGE_DIAGNOSE], 0, 0);
    lv_obj_set_scrollbar_mode(s_page_objs[PAGE_DIAGNOSE], LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(s_page_objs[PAGE_DIAGNOSE], LV_OBJ_FLAG_HIDDEN);
    diag_page_create(s_page_objs[PAGE_DIAGNOSE]);
    ESP_LOGI(TAG, "create_ui: factory diag");

    /* PAGE_FIRMWARE — board build ids (Settings → Firmware) */
    s_page_objs[PAGE_FIRMWARE] = lv_obj_create(scr);
    lv_obj_set_size(s_page_objs[PAGE_FIRMWARE], LCD_H_RES, LCD_V_RES);
    lv_obj_set_pos(s_page_objs[PAGE_FIRMWARE], 0, 0);
    lv_obj_set_style_bg_color(s_page_objs[PAGE_FIRMWARE], lv_color_hex(0x0a0a0e), 0);
    lv_obj_set_style_bg_opa(s_page_objs[PAGE_FIRMWARE], LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_page_objs[PAGE_FIRMWARE], 0, 0);
    lv_obj_set_style_pad_all(s_page_objs[PAGE_FIRMWARE], 0, 0);
    lv_obj_set_scrollbar_mode(s_page_objs[PAGE_FIRMWARE], LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(s_page_objs[PAGE_FIRMWARE], LV_OBJ_FLAG_HIDDEN);
    fw_page_create(s_page_objs[PAGE_FIRMWARE]);
    ESP_LOGI(TAG, "create_ui: firmware");

    /* PAGE_MODE_NAV — Fn mode-navigation overlay (created last = top-most) */
    s_page_objs[PAGE_MODE_NAV] = lv_obj_create(scr);
    lv_obj_set_size(s_page_objs[PAGE_MODE_NAV], LCD_H_RES, LCD_V_RES);
    lv_obj_set_pos(s_page_objs[PAGE_MODE_NAV], 0, 0);
    /* Solid, not translucent: the overlay is a menu, not a HUD, and a fully
     * covered page also lets LVGL skip drawing what is behind it. */
    lv_obj_set_style_bg_color(s_page_objs[PAGE_MODE_NAV], lv_color_hex(0x1A1A1E), 0);
    lv_obj_set_style_bg_opa(s_page_objs[PAGE_MODE_NAV], LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_page_objs[PAGE_MODE_NAV], 0, 0);
    /* Square corners: the default theme rounds every object by 7 px, which
     * leaves a black arc in all four corners of a full-screen page — on this
     * overlay it reads as black padding around the menu. */
    lv_obj_set_style_radius(s_page_objs[PAGE_MODE_NAV], 0, 0);
    lv_obj_set_style_pad_all(s_page_objs[PAGE_MODE_NAV], 0, 0);
    lv_obj_set_scrollbar_mode(s_page_objs[PAGE_MODE_NAV], LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(s_page_objs[PAGE_MODE_NAV], LV_OBJ_FLAG_HIDDEN);
    mode_nav_page_create(s_page_objs[PAGE_MODE_NAV]);
    ESP_LOGI(TAG, "create_ui: mode nav");

    //edge_strips_create();             /* TEMPORARY edge frame */
    s_current_page = PAGE_BOOT;
    ESP_LOGI(TAG, "create_ui: done");
    {
        lv_mem_monitor_t mon;
        lv_mem_monitor(&mon);
        ESP_LOGI(TAG, "LVGL pool: %u%% used, %u bytes free",
                 (unsigned)mon.used_pct, (unsigned)mon.free_size);
    }

    /* Screen capture hook: 100 ms poll runs the dump in LVGL context;
     * the task feeds it "cap" commands from the USB console. */
    lv_timer_create(screen_capture_poll_cb, 100, NULL);
    /* 5 KB: the harness commands (diag/dfake) can run mode switches and
     * the diag self-test from this task. */
    xTaskCreate(screen_capture_cmd_task, "capture_cmd", 5120, NULL, 2, NULL);
}

/* ================================================================ */
/*  Keyboard callback                                               */
/*  Keypresses are transmitted to Board C via CMD_KEYPRESS_BITS     */
/*  bitmask at scan rate (10 ms) — see piano_keyboard_set_bitmask_  */
/*  sender() in synthesizer_app_init().                             */
/*  This callback is used for local UI / logging only.              */
/* ================================================================ */

/* Board C button state (updated by sound_comm RX task, read by fn_key_poll + board_led.c) */
bool s_btn_fn_pressed     = false;
bool s_btn_c_high_pressed = false;
bool s_btn_aux1_pressed   = false;
bool s_btn_aux2_pressed   = false;
bool s_btn_aux3_pressed   = false;

/* Debug: octave-poll task liveness counter (printed by the "bs?" console
 * command — a static count means the button-dispatch task is stuck). */
volatile uint32_t s_oct_poll_count = 0;
int8_t s_btn_c_high_octave = 0;

/* ── Held-note off bookkeeping ──────────────────
 * A key can be pressed before Fn opens the mode navigator and released while
 * it is up. The navigator suppresses key actions, but a note that already
 * sounded must still get its matching note-off — and ONLY that: a blanket
 * all-notes-off would cut background playback (Turntable deck, Looper,
 * Sequencer). These flags remember what the press started so the release can
 * finish it even if the navigator also switched modes. */
#define KB_KEY_C_HIGH   NUM_KEYS
#define KB_OFF_MIDI     0x01   /* CMD_NOTE_OFF with the saved MIDI note */
#define KB_OFF_FREEPLAY 0x02   /* freeplay_note_off (held-note set) */
#define KB_OFF_SEQ      0x04   /* seq_key_event(..., false) */
static uint8_t s_kb_off_flags[NUM_KEYS + 1];
static uint8_t s_kb_off_midi[NUM_KEYS + 1];

static void kb_note_off_finish(uint8_t key_index, uint8_t note)
{
    uint8_t flags = s_kb_off_flags[key_index];
    uint8_t midi = s_kb_off_midi[key_index];
    s_kb_off_flags[key_index] = 0;
    s_kb_off_midi[key_index] = 0;
    if (!flags) return;

    if (flags & KB_OFF_MIDI) {
        ESP_LOGD(TAG, "Note OFF: %d midi %d", note, midi);
        sound_comm_send_note(CMD_NOTE_OFF, midi, 0);
    }
    if (flags & KB_OFF_FREEPLAY) {
        freeplay_note_off(key_index);
    }
    if (flags & KB_OFF_SEQ) {
        if (s_current_mode == SYNTH_MODE_SEQUENCER) {
            seq_key_event(note, 0, false);
        }
    }
    if (note == 72) {
        s_btn_c_high_pressed = false;
        s_btn_c_high_octave = -99;
    } else if (key_index < NUM_KEYS) {
        s_key_octave[key_index] = -99;
    }
    led_refresh();
}

/* ── Keyboard callback ────────────────────────── */
static void kb_note_handler(uint8_t note, uint8_t velocity, bool on, void *user_data)
{
    (void)velocity;
    (void)user_data;

    if (host_link_swallow_key(note, on)) return;

    /* Factory diagnostics owns every key while its page is open (no sound,
     * no mode actions — the keys are simply part of the self-test). */
    if (diag_mode_is_active()) {
        diag_handle_key(note, on);
        led_refresh();
        return;
    }

    /* ── C_HIGH virtual key (note 72) ──
     * Scanned with the keyboard so it triggers as promptly as every
     * other key. In Chord mode it opens/closes the octave-range window
     * (M0 = MIN, M1 = MAX), in Sequencer it is the 13th key, and on the
     * Drum Looper it is inert (that page's seven voices are C4..B4), and on
     * MIDI / USB Out it is inert too (every key there is a page control).
     * Everywhere else it plays C5 (72 + octave) and, in Free Play, joins
     * the disc's held-note set like a normal key.
     * Scan sends velocity 100/0. */
    if (note == 72) {
        /* Release of a C_HIGH note started before nav opened: note-off only. */
        if (!on && s_kb_off_flags[KB_KEY_C_HIGH]) {
            kb_note_off_finish(KB_KEY_C_HIGH, 72);
            return;
        }
        if (mode_nav_is_active()) return;
        if (on) s_kb_off_flags[KB_KEY_C_HIGH] = 0;
        if (s_current_mode == SYNTH_MODE_CHORD) {
            /* C_HIGH toggles the octave-range window (press edge only) */
            if (on && !sfx_mode_is_active()) chord_handle_c_high();
            return;
        }
        if (s_current_mode == SYNTH_MODE_SEQUENCER && !sfx_mode_is_active()) {
            /* Sequencer: C_HIGH is the 13th playable key (note / CRASH) */
            seq_key_event(72, velocity, on);
            if (on) s_kb_off_flags[KB_KEY_C_HIGH] = KB_OFF_SEQ;
            led_refresh();
            return;
        }
        if (s_current_mode == SYNTH_MODE_LOOPER) {
            /* Looper: C_HIGH is outside the seven drum voices and the code
             * below sends a raw MIDI note — never leak a Free Play note. */
            s_btn_c_high_pressed = on;
            led_refresh();
            return;
        }
        if (s_current_mode == SYNTH_MODE_DJ_MIXER) {
            /* Turntable: C_HIGH mirrors C (play/stop) — never a MIDI note. */
            dj_mode_handle_key(72, on);
            led_refresh();
            return;
        }
        if (s_current_mode == SYNTH_MODE_MIDI) {
            /* MIDI / USB Out: every key is a page control, C_HIGH included —
             * falling through would send a raw C5 to the sound engine and it
             * would come out of the speaker and the 3.5 mm jack. */
            return;
        }
        s_btn_c_high_pressed = on;
        int8_t oct = on ? s_synth_state.current_octave : s_btn_c_high_octave;
        if (on) s_btn_c_high_octave = oct;  /* save for matching note-off */
        int midi_note = 72 + (int)oct * 12;
        if (midi_note > 127) midi_note = 127;
        sound_comm_send_note(on ? CMD_NOTE_ON : CMD_NOTE_OFF,
                             (uint8_t)midi_note, velocity);
        if (on && s_current_mode == SYNTH_MODE_SETTINGS) {
            settings_handle_c_high();
        } else if (s_current_mode == SYNTH_MODE_FREE_PLAY && !sfx_mode_is_active()) {
            if (on) freeplay_note_on(72, oct);
            else    freeplay_note_off(12);
        }
        if (on) {
            uint8_t flags = KB_OFF_MIDI;
            if (s_current_mode == SYNTH_MODE_FREE_PLAY && !sfx_mode_is_active())
                flags |= KB_OFF_FREEPLAY;
            s_kb_off_flags[KB_KEY_C_HIGH] = flags;
            s_kb_off_midi[KB_KEY_C_HIGH] = (uint8_t)midi_note;
        }
        led_refresh();
        return;
    }

    int idx = (int)note - 60;  /* C4=60 → index 0, B4=71 → index 11 */
    if (idx < 0 || idx >= NUM_KEYS) return;

    /* Release of a note started before nav opened: note-off only. */
    if (!on && s_kb_off_flags[idx]) {
        kb_note_off_finish((uint8_t)idx, note);
        return;
    }

    /* ── Mode navigation active (Fn held): suppress key actions ── */
    if (mode_nav_is_active()) return;
    if (on) {
        s_kb_off_flags[idx] = 0;
        s_kb_off_midi[idx] = 0;
    }

    /* ── Settings mode: keys muted, motors control menus ── */
    if (s_current_mode == SYNTH_MODE_SETTINGS) {
        if (on && note == 61) settings_handle_c_sharp();
        return;  /* no sound in settings */
    }

    /* ── Looper mode: keys toggle drum voices ── */
    if (s_current_mode == SYNTH_MODE_LOOPER) {
        if (on) {
            /* FN held + key = reassign voice */
            if (s_btn_fn_pressed) {
                /* Map white key to voice index */
                static const uint8_t s_white_keys[7] = {60,62,64,65,67,69,71};
                int voice = -1;
                for (int i = 0; i < 7; i++) {
                    if (note == s_white_keys[i]) { voice = i; break; }
                }
                if (voice >= 0) {
                    looper_reassign_voice((uint8_t)voice);
                }
            } else {
                looper_handle_note(note, true);
            }
        }
        led_refresh();
        return;
    }

    /* ── Chord mode: keys lock the chord root (SFX preview passes through) ── */
    if (s_current_mode == SYNTH_MODE_CHORD && !sfx_mode_is_active()) {
        chord_key_event(note, velocity, on);
        led_refresh();
        return;
    }

    /* ── MIDI / USB Out: keys play notes and leave the board as MIDI ── */
    if (s_current_mode == SYNTH_MODE_MIDI) {
        midi_mode_handle_key(note, on);
        led_refresh();
        return;
    }

    /* ── Turntable: keys mirror the transport / file / pitch controls ── */
    if (s_current_mode == SYNTH_MODE_DJ_MIXER) {
        dj_mode_handle_key(note, on);
        led_refresh();
        return;
    }

    /* ── Sequencer: keys = current M0-role instrument (recording inside) ── */
    if (s_current_mode == SYNTH_MODE_SEQUENCER && !sfx_mode_is_active()) {
        seq_key_event(note, velocity, on);
        if (on) {
            s_kb_off_flags[idx] = KB_OFF_SEQ;
            s_kb_off_midi[idx] = 0;
        }
        led_refresh();
        return;
    }

    /* ── Normal note handling (Free Play / Looper / Beat) ── */
    if (on) {
        int8_t oct = s_synth_state.current_octave;  /* read once, atomic */
        s_key_octave[idx] = oct;

        /* ── M0 note-tracking ── */
        int midi_note = (int)note + (int)oct * 12;
        if (midi_note < 0) midi_note = 0;
        if (midi_note > 127) midi_note = 127;

        /* DEBUG only — at INFO this blocks the key path ~5 ms/note at
         * 115200 baud and visibly stutters the UI while playing. */
        ESP_LOGD(TAG, "Note ON: %d vel %d oct=%d midi=%d ang=%.1f°",
                 note, velocity, oct, midi_note,
                 (double)(0 / 100.0));

        /* Free Play: send absolute MIDI note so held notes survive octave changes.
         * Other modes rely on bitmask + CMD_SET_OCTAVE for global shift.
         * During SFX browser: send sound for preview but skip M0 auto-position.
         * STRUM/ARP: keys sound normally AND fill the disc's held set —
         * the disc strums / arpeggiates the held notes on top. */
        uint8_t off_flags = 0;
        if (s_current_mode == SYNTH_MODE_FREE_PLAY || sfx_mode_is_active()) {
            sound_comm_send_note(CMD_NOTE_ON, (uint8_t)midi_note, velocity);
            off_flags |= KB_OFF_MIDI;
        }

        if (!sfx_mode_is_active()) {
            freeplay_note_on(note, oct);
            off_flags |= KB_OFF_FREEPLAY;
        }
        s_kb_off_flags[idx] = off_flags;
        s_kb_off_midi[idx] = (uint8_t)midi_note;

    } else {
        /* Presses started before nav/mode switches are finished by the
         * s_kb_off_flags path above; nothing else to release here. */
        s_kb_off_flags[idx] = 0;
        s_key_octave[idx] = -99;
    }
    led_refresh();
}

/* ── Host harness input injection ───────────────────
 * Same path a real key press takes (kb_note_handler), so remote tests
 * exercise the app's routing, not just the target module. */
void synthesizer_app_simulate_key(uint8_t note, uint8_t velocity, bool on)
{
    kb_note_handler(note, velocity, on, NULL);
}

/* ── Fn key poll: called from octave poll task ──────── */

/* ── AUX button guidance (extra LEDs 14-17) ────────
 * [14] AUX1 [15] AUX2 [16] AUX3 [17].  One place decides, per page and
 * overlay, which AUX buttons have an action and what it is doing:
 *   teal = tap available · breathing = hold available
 *   green = starts transport · red = stops/playing
 *   red blink = recording · amber blink = attention (error/loading)
 * board_led.c renders these on the four extra LEDs. */
static void aux_hints_poll(void)
{
    uint8_t h1 = LED_AUX_OFF, h2 = LED_AUX_OFF, h3 = LED_AUX_OFF;
    uint8_t hold = 0;

    /* Fn nav overlay + factory diagnostics own the buttons entirely */
    if (mode_nav_is_active() || diag_mode_is_active()) {
        led_aux_hints(h1, h2, h3, hold);
        return;
    }

    if (sfx_mode_is_active()) {
        if (s_current_mode == SYNTH_MODE_FREE_PLAY && sfx_tune_is_active()) {
            h1 = LED_AUX_TAP;                    /* save            */
            h2 = LED_AUX_TAP;                    /* back            */
            h3 = LED_AUX_TAP;                    /* SEMI/FINE       */
        } else if (s_current_mode == SYNTH_MODE_BEAT_SAMPLER) {
            uint8_t hb[3];
            beat_sampler_led_aux_hints(hb, &hold);
            h1 = hb[0];
            h2 = hb[1];
            h3 = hb[2];
        } else {
            h2 = LED_AUX_TAP;                    /* exit browser    */
            if (s_current_mode == SYNTH_MODE_FREE_PLAY &&
                sfx_get_current_fx() >= SFX_NUM_FX) {
                h3 = LED_AUX_TAP;                /* pitch tune      */
            }
        }
        led_aux_hints(h1, h2, h3, hold);
        return;
    }

    switch (s_current_mode) {
    case SYNTH_MODE_FREE_PLAY:
        h1 = LED_AUX_TAP;                        /* disc mode cycle */
        h2 = LED_AUX_TAP;                        /* SFX browser     */
        h3 = LED_AUX_TAP;                        /* M1 role menu    */
        break;
    case SYNTH_MODE_CHORD:
        h1 = LED_AUX_TAP;                        /* tap BPM         */
        hold |= 0x01;                            /* hold = arp mode */
        h2 = LED_AUX_TAP;                        /* SFX browser     */
        h3 = chord_auto_strum_active() ? LED_AUX_STOP   /* turn OFF  */
                                       : LED_AUX_GO;    /* turn ON   */
        break;
    case SYNTH_MODE_LOOPER:
        h1 = LED_AUX_TAP;                        /* sound picker    */
        h2 = LED_AUX_TAP;                        /* tap = preset    */
        hold |= 0x02;                            /* hold = BPM edit */
        h3 = looper_is_playing() ? LED_AUX_STOP : LED_AUX_GO;
        break;
    case SYNTH_MODE_BEAT_SAMPLER: {
        uint8_t hb[3];
        beat_sampler_led_aux_hints(hb, &hold);
        h1 = hb[0];
        h2 = hb[1];
        h3 = hb[2];
        break;
    }
    case SYNTH_MODE_SEQUENCER:
        h1 = LED_AUX_TAP;                        /* tap = M0 role   */
        hold |= 0x01;                            /* hold = length   */
        h2 = (seq_get_transport() == SEQ_TRANSPORT_PLAY) ? LED_AUX_STOP
                                                         : LED_AUX_GO;
        hold |= 0x02;                            /* hold = BPM      */
        if (seq_get_transport() == SEQ_TRANSPORT_REC) h3 = LED_AUX_REC;
        else if (seq_rec_is_armed())                  h3 = LED_AUX_ATTN;
        else                                          h3 = LED_AUX_TAP;
        hold |= 0x04;                            /* hold = clear    */
        break;
    case SYNTH_MODE_DJ_MIXER:
        if (dj_led_browser_active()) {
            h1 = LED_AUX_TAP;                    /* next file       */
            h2 = LED_AUX_TAP;                    /* close           */
            h3 = LED_AUX_TAP;                    /* load & play     */
        } else {
            h1 = LED_AUX_TAP;                    /* next WAV        */
            h2 = LED_AUX_TAP;                    /* browser         */
            h3 = dj_led_playing() ? LED_AUX_STOP : LED_AUX_GO;
        }
        break;
    case SYNTH_MODE_MIDI:
        h1 = LED_AUX_TAP;                        /* row down        */
        h2 = LED_AUX_TAP;                        /* row up          */
        h3 = LED_AUX_TAP;                        /* value +1        */
        break;
    case SYNTH_MODE_SETTINGS:
        if (fw_page_is_active()) {
            h2 = LED_AUX_BACK;                   /* both AUX2 flanks blink */
            break;
        }
        if (settings_developer_is_active()) {
            h1 = LED_AUX_TAP;                    /* AUX1: change the value */
            h2 = LED_AUX_BACK;                   /* AUX2: back to Settings */
            break;
        }
        /* Only rows with an AUX action light the button (USB-Audio 0,
         * Set Disc Zero Point 2, Diagnostics 3 — LED Bright is M1-only) */
        h1 = (s_settings_cursor == 0 || s_settings_cursor >= 2)
                 ? LED_AUX_TAP : LED_AUX_OFF;
        break;
    default:
        break;
    }

    led_aux_hints(h1, h2, h3, hold);
}

/* ── Read button GPIOs and update global state ── */
static void btn_gpio_poll(void) {
    static bool s_initialised = false;
    static const int s_pins[] = {
        PIN_BTN_FN,    PIN_BTN_AUX1,
        PIN_BTN_AUX2,  PIN_BTN_AUX3
    };
    #define N_BTNS (sizeof(s_pins) / sizeof(s_pins[0]))

    if (!s_initialised) {
        for (size_t i = 0; i < N_BTNS; i++) {
            gpio_set_direction((gpio_num_t)s_pins[i], GPIO_MODE_INPUT);
            gpio_set_pull_mode((gpio_num_t)s_pins[i], GPIO_PULLUP_ONLY);
        }
        s_initialised = true;
    }

    /* Read all 4 pins — active-low: 0 = pressed.
     * (C_HIGH is scanned by piano_keyboard.c instead.) */
    bool fn      = (gpio_get_level((gpio_num_t)PIN_BTN_FN)     == 0);
    bool aux1    = (gpio_get_level((gpio_num_t)PIN_BTN_AUX1)   == 0);
    bool aux2    = (gpio_get_level((gpio_num_t)PIN_BTN_AUX2)   == 0);
    bool aux3    = (gpio_get_level((gpio_num_t)PIN_BTN_AUX3)   == 0);

    /* During a card sync a button only cancels it. */
    if (host_link_swallow(fn || aux1 || aux2 || aux3)) {
        s_btn_fn_pressed     = false;
        s_btn_aux1_pressed   = false;
        s_btn_aux2_pressed   = false;
        s_btn_aux3_pressed   = false;
        return;
    }

    /* Factory diagnostics: buttons feed the self-test (and its exit
     * gesture) instead of the mode actions below. */
    if (diag_mode_is_active()) {
        diag_update_buttons(fn, aux1, aux2, aux3);
        s_btn_fn_pressed     = fn;
        s_btn_aux1_pressed   = aux1;
        s_btn_aux2_pressed   = aux2;
        s_btn_aux3_pressed   = aux3;
        return;
    }

    /* Settings → Firmware is read-only: its own page takes the buttons so
     * AUX2/Fn can go back instead of acting on the mode underneath. */
    if (fw_page_is_active()) {
        fw_page_update_buttons(fn, aux1, aux2, aux3);
        s_btn_fn_pressed     = fn;
        s_btn_aux1_pressed   = aux1;
        s_btn_aux2_pressed   = aux2;
        s_btn_aux3_pressed   = aux3;
        return;
    }

    /* Settings → Developer sub-page: AUX1 changes the highlighted row,
     * AUX2 or Fn goes back to the Settings list. */
    if (settings_developer_is_active() && !mode_nav_is_active()) {
        settings_developer_update_buttons(fn, aux1, aux2, aux3);
        s_btn_fn_pressed     = fn;
        s_btn_aux1_pressed   = aux1;
        s_btn_aux2_pressed   = aux2;
        s_btn_aux3_pressed   = aux3;
        return;
    }

    /* ── AUX1 press edge (was btn_dispatch_task) ── */
    if (aux1 && !s_btn_aux1_pressed && !mode_nav_is_active()) {
        int m = synthesizer_app_get_mode();
        if (sfx_mode_is_active()) {
            /* Beat & Sampler slot views (loader / assign picker) own AUX1 */
            if (m == SYNTH_MODE_BEAT_SAMPLER) beat_sampler_handle_aux1();
            /* Freeplay pitch-tune view owns AUX1 (save) */
            else if (m == SYNTH_MODE_FREE_PLAY && sfx_tune_is_active()) {
                sfx_tune_handle_aux1();
            }
        } else if (m == SYNTH_MODE_LOOPER)      looper_handle_aux1();
        else if (m == SYNTH_MODE_BEAT_SAMPLER) beat_sampler_handle_aux1();
        else if (m == SYNTH_MODE_SEQUENCER)    seq_aux1_press();   /* tap=role, hold=len */
        else if (m == SYNTH_MODE_DJ_MIXER) dj_mode_handle_aux1();
        else if (m == SYNTH_MODE_MIDI) midi_mode_handle_aux1();
        else if (m == SYNTH_MODE_CHORD)  chord_handle_aux1();
        else if (m == SYNTH_MODE_SETTINGS) settings_handle_aux1();
        else if (m == SYNTH_MODE_FREE_PLAY) freeplay_cycle_disc_mode();
    }

    /* ── AUX3 press edge (was btn_dispatch_task) ── */
    if (aux3 && !s_btn_aux3_pressed && !mode_nav_is_active()) {
        int m3 = synthesizer_app_get_mode();
        if (sfx_mode_is_active()) {
            /* Beat & Sampler assign picker: AUX3 clears the key */
            if (m3 == SYNTH_MODE_BEAT_SAMPLER) beat_sampler_handle_aux3();
            /* Freeplay: AUX3 opens the pitch-tune view on a user slot
             * (toggles SEMI/FINE while the view is open) */
            else if (m3 == SYNTH_MODE_FREE_PLAY) sfx_tune_handle_aux3();
        } else if (m3 == SYNTH_MODE_LOOPER) looper_handle_aux3();
        else if (m3 == SYNTH_MODE_SEQUENCER) seq_aux3_press();
        else if (m3 == SYNTH_MODE_CHORD) chord_handle_aux3();
        else if (m3 == SYNTH_MODE_DJ_MIXER) dj_mode_handle_aux3();
        else if (m3 == SYNTH_MODE_MIDI) midi_mode_handle_aux3();
        else if (m3 == SYNTH_MODE_BEAT_SAMPLER) beat_sampler_handle_aux3();
    }

    s_btn_fn_pressed     = fn;
    s_btn_aux1_pressed   = aux1;
    s_btn_aux2_pressed   = aux2;
    s_btn_aux3_pressed   = aux3;
    #undef N_BTNS
}

static void fn_key_poll(void) {
    /* ── Read GPIOs first so edge detection sees freshest state ── */
    btn_gpio_poll();
    aux_hints_poll();      /* AUX guidance LEDs 14-17 follow the page */

    int sim_fn = s_sim_fn_req;
    if (sim_fn) {
        s_sim_fn_req = 0;
        s_btn_fn_pressed = (sim_fn == 1);
    }
    if (s_sim_fn_hold) s_btn_fn_pressed = true;

    static bool s_prev_fn = false;

    /* Edge-triggered: press / release */
    if (s_btn_fn_pressed != s_prev_fn) {
        s_prev_fn = s_btn_fn_pressed;
        fn_key_state_update(s_btn_fn_pressed);
    }

    /* C_HIGH is scanned by piano_keyboard.c → kb_note_handler (note 72),
     * grouped with the other keys so it triggers just as promptly. */

    /* ── AUX2: mode-owned actions, then SFX on synth pages only ── */
    {
        static synth_mode_t s_sfx_prev_mode = SYNTH_MODE_FREE_PLAY;
        static bool s_prev_aux2_global = false;
        if (s_btn_aux2_pressed != s_prev_aux2_global) {
            s_prev_aux2_global = s_btn_aux2_pressed;
            if (s_btn_aux2_pressed && !mode_nav_is_active()) {
                if (sfx_mode_is_active()) {
                    if (s_current_mode == SYNTH_MODE_FREE_PLAY &&
                        sfx_tune_is_active()) {
                        /* Pitch-tune view: AUX2 backs out to the browser */
                        sfx_tune_handle_aux2();
                    } else {
                    /* Exit SFX browser → restore saved mode */
                    sfx_mode_exit();
                    if (s_current_mode == SYNTH_MODE_FREE_PLAY ||
                        s_current_mode == SYNTH_MODE_CHORD) {
                        freeplay_set_patch(sfx_get_current_fx());  /* sync freeplay */
                    }
                    if (s_current_mode == SYNTH_MODE_SEQUENCER) {
                        /* Sequencer: picked factory patch = melodic instrument
                         * (user WAV slots are armed via M0 in SAMPLE role). */
                        uint16_t seq_fx = sfx_get_current_fx();
                        if (seq_fx < 258) sound_comm_set_sound_fx(seq_fx);
                    }
                    /* Restore the previous mode's motor table (SFX set
                     * M0 to 360 detents). */
                    apply_motor_table(s_current_mode);
                    if (s_current_mode == SYNTH_MODE_FREE_PLAY) {
                        freeplay_restore_motor_state();
                        sfx_exit_sync_freeplay_octave();
                    }
                    if (s_current_mode == SYNTH_MODE_SEQUENCER) {
                        /* Table reset M0 to its default — re-apply the role
                         * config (SAMPLE detents / DRUM free-spin) next poll */
                        seq_request_motor_resync();
                    }
                    /* Show the owning mode's page (sampler keeps its own) */
                    synthesizer_app_show_page(
                        s_current_mode == SYNTH_MODE_BEAT_SAMPLER
                            ? PAGE_BEAT_SAMPLER
                            : (s_current_mode == SYNTH_MODE_SEQUENCER
                                   ? PAGE_SEQUENCER : PAGE_MAIN));
                    if (s_current_mode == SYNTH_MODE_FREE_PLAY) {
                        /* Update engine label with selected FX */
                        freeplay_set_engine_name(
                            sfx_get_patch_name(sfx_get_current_fx()));
                    }
                    if (s_current_mode == SYNTH_MODE_BEAT_SAMPLER) {
                        beat_sampler_on_sfx_closed();
                        beat_sampler_page_refresh();
                    }
                    /* Update UI with current FX */
                    sfx_page_update(sfx_get_current_fx(),
                                    sfx_get_patch_name(sfx_get_current_fx()));
                    }   /* end !pitch-tune-back path */
                } else if (s_current_mode == SYNTH_MODE_DJ_MIXER) {
                    dj_mode_handle_aux2();
                } else if (s_current_mode == SYNTH_MODE_MIDI) {
                    midi_mode_handle_aux2();
                } else if (s_current_mode == SYNTH_MODE_BEAT_SAMPLER) {
                    /* Kit page: open the assign picker ("Assign Patch to
                     * Keys"); SD picker: back to the loader */
                    beat_sampler_handle_aux2();
                } else if (s_current_mode == SYNTH_MODE_LOOPER) {
                    /* AUX2 tap/hold is owned by looper_poll(): short tap
                     * cycles presets, hold opens the BPM editor. */
                } else if (s_current_mode == SYNTH_MODE_SEQUENCER) {
                    /* AUX2 tap = play/stop, hold = BPM (seq handler) */
                    seq_aux2_press();
                } else if (s_current_mode == SYNTH_MODE_FREE_PLAY ||
                           s_current_mode == SYNTH_MODE_CHORD) {
                    /* Enter SFX browser from patch-based synth modes. */
                    s_sfx_prev_mode = s_current_mode;
                    sfx_mode_enter();
                    /* Hide owner page, show SFX page */
                    if (lvgl_port_lock(0)) {
                        lv_obj_t *owner = (s_current_mode == SYNTH_MODE_SEQUENCER)
                                              ? s_page_objs[PAGE_SEQUENCER]
                                              : s_page_objs[PAGE_MAIN];
                        if (owner)
                            lv_obj_add_flag(owner, LV_OBJ_FLAG_HIDDEN);
                        if (s_page_objs[PAGE_SFX])
                            lv_obj_remove_flag(s_page_objs[PAGE_SFX], LV_OBJ_FLAG_HIDDEN);
                        lvgl_port_unlock();
                    }
                    sfx_page_update(sfx_get_current_fx(),
                                    sfx_get_patch_name(sfx_get_current_fx()));
                }
            }
        }
    }

    /* ── AUX1 & AUX3: press-edge actions handled by btn_gpio_poll() ── */

    /* ── AUX3: Free Play settings menu (global: FREE/STRUM/ARP) ── */
    if (!sfx_mode_is_active() && s_current_mode == SYNTH_MODE_FREE_PLAY && !beat_sampler_is_file_explorer_active()) {
        static bool s_prev_aux3 = false;
        if (s_btn_aux3_pressed != s_prev_aux3) {
            s_prev_aux3 = s_btn_aux3_pressed;
            if (s_btn_aux3_pressed && !mode_nav_is_active()) {
                freeplay_menu_next();
            }
        }
    }
}

/* ═══════════════════════════════════════════════════════════
 *  Mode management (Phase 0.3)
 * ═══════════════════════════════════════════════════════════ */

synth_mode_t synthesizer_app_get_mode(void) {
    return s_current_mode;
}

const char *synthesizer_app_mode_name(synth_mode_t mode) {
    switch (mode) {
    case SYNTH_MODE_FREE_PLAY: return "Free Play";
    case SYNTH_MODE_CHORD:     return "Chord";
    case SYNTH_MODE_LOOPER:    return "Looper";
    case SYNTH_MODE_BEAT_SAMPLER: return "Beat & Sampler";
    case SYNTH_MODE_SEQUENCER: return "Sequencer";
    case SYNTH_MODE_DJ_MIXER:  return "Turntable";
    case SYNTH_MODE_MIDI: return "MIDI / USB";
    case SYNTH_MODE_SETTINGS:  return "Settings";
    default:                   return "Unknown";
    }
}

/* ── Apply motor config from the master table ─────
 *  Called on every mode switch.  Reads s_motor_table
 *  and sends the correct mode + detent count to Board B.
 *  Returns the entry pointer for use by poll handlers.   */
static const mode_motor_table_t *apply_motor_table(synth_mode_t mode)
{
    if (mode >= SYNTH_MODE_COUNT) return NULL;
    const mode_motor_table_t *tbl = &s_motor_table[mode];

    for (int i = 0; i < 2; i++) {
        const motor_slot_t *slot = &tbl->m[i];
        motor_mode_t b_mode;
        uint8_t detents = slot->detents;

        switch (slot->role) {
        case MOTOR_ROLE_DETENT_SELECTOR:
            b_mode = MOTOR_MODE_DETENT;
            break;
        case MOTOR_ROLE_SPRING_MOD:
        case MOTOR_ROLE_SPLIT_FX_MOD:
            b_mode = MOTOR_MODE_SPRING_RETURN;
            break;
        case MOTOR_ROLE_FREE_SPIN:
            b_mode = MOTOR_MODE_FREE_SPIN;
            break;
        default:
            b_mode = MOTOR_MODE_FREE_SPIN;
            break;
        }

        motor_comm_set_mode((uint8_t)i, b_mode);
        if (b_mode == MOTOR_MODE_DETENT) {
            motor_comm_set_detents((uint8_t)i, detents);
        }
        ESP_LOGI(TAG, "Motor %d (%s): role=%d → mode=%d det=%u snap=%d",
                 i, slot->label, (int)slot->role, (int)b_mode, detents, slot->snap_on_enter);
    }

    /* The Sequencer computes M1's detent count from the selected track's
     * loop, so the placeholder count above must not stick.  Boot, a nav
     * round trip, an SFX exit and Board B reconnecting all re-apply the
     * table while the sequencer is the current mode; asking it for a
     * resync here makes its poll claim the disc back. */
    if (mode == SYNTH_MODE_SEQUENCER) {
        seq_request_motor_resync();
    }

    return tbl;
}

/* Re-apply the current mode's motor table + special cases — used after an
 * overlay (SFX browser / Beat & Sampler slot views) took M0 over. */
void synthesizer_app_restore_mode_motors(void)
{
    apply_motor_table(s_current_mode);
    if (s_current_mode == SYNTH_MODE_DJ_MIXER) {
        dj_mode_restore_motors();
    } else if (s_current_mode == SYNTH_MODE_FREE_PLAY) {
        freeplay_restore_motor_state();
    }
}

bool synthesizer_app_nav_busy(void)
{
    return mode_nav_is_active() || s_nav_m0_restore_pending;
}

void synthesizer_app_set_mode(synth_mode_t mode) {
    if (mode == s_current_mode) return;
    if (mode >= SYNTH_MODE_COUNT) return;

    /* A knob may have left a deferred settings write pending — commit it
     * before the mode that owns it goes away. */
    synthesizer_app_save_hw_flush();

    /* SFX is an overlay, not a mode. It must release motor ownership before
     * any destination mode configures its own controls. */
    if (sfx_mode_is_active()) {
        sfx_mode_exit();
    }

    /* Exit cleanup for current mode */
    if (s_current_mode == SYNTH_MODE_SETTINGS) {
        if (diag_mode_is_active()) diag_mode_abort();
        fw_page_close();
        synth_state_save_presets(&s_synth_state);
        synth_state_set_mute(&s_synth_state, false);
        piano_keyboard_set_bitmask_sender(sound_comm_send_keypress_bits);
        led_refresh();  /* restore LED colours */
        ESP_LOGI(TAG, "Settings exit: motors restored, LEDs on");
    }
    if (s_current_mode == SYNTH_MODE_LOOPER && mode != SYNTH_MODE_LOOPER) {
        looper_mode_exit();  /* disable cascade, clear sequencer */
    }
    if (s_current_mode == SYNTH_MODE_FREE_PLAY && mode != SYNTH_MODE_FREE_PLAY) {
        /* Leaving Free Play — re-enable bitmask sender for other modes */
        piano_keyboard_set_bitmask_sender(sound_comm_send_keypress_bits);
        freeplay_ui_exit();
    }
    if (s_current_mode == SYNTH_MODE_CHORD && mode != SYNTH_MODE_CHORD) {
        chord_mode_exit();
    }
    if (s_current_mode == SYNTH_MODE_DJ_MIXER && mode != SYNTH_MODE_DJ_MIXER) {
        dj_mode_exit();   /* leaves a playing deck streaming in the background */
    }
    /* Beat & Sampler loads WAVs into the SAME SD presets the DJ deck streams
     * from, so it must not run on top of a background deck. */
    if (mode == SYNTH_MODE_BEAT_SAMPLER) dj_mode_stop_background();
    if (s_current_mode == SYNTH_MODE_MIDI && mode != SYNTH_MODE_MIDI) {
        midi_mode_exit();
        /* Hand the keyboard back to the sound engine for the next mode. */
        piano_keyboard_set_bitmask_sender(sound_comm_send_keypress_bits);
    }
    if (s_current_mode == SYNTH_MODE_SEQUENCER && mode != SYNTH_MODE_SEQUENCER) {
        seq_mode_exit();   /* stop clock, clear schedule */
        piano_keyboard_set_bitmask_sender(sound_comm_send_keypress_bits);
    }

    /* Close file explorer when leaving sampler mode */
    if (s_current_mode == SYNTH_MODE_BEAT_SAMPLER && mode != SYNTH_MODE_BEAT_SAMPLER) {
        beat_sampler_mode_exit();
    }

    ESP_LOGI(TAG, "Mode switch: %s → %s",
             synthesizer_app_mode_name(s_current_mode),
             synthesizer_app_mode_name(mode));

    s_current_mode = mode;
    s_mode_switch_cooldown_ms = esp_timer_get_time() / 1000;

    /* ── Apply motor config from master table ────
     * Skip when exiting Settings — keep user's zone customizations.
     * Modes that need specific motor setup (Looper, etc.) do it in their case. */
    bool exiting_settings = (s_current_mode == SYNTH_MODE_SETTINGS);
    const mode_motor_table_t *tbl = NULL;
    if (!exiting_settings) {
        tbl = apply_motor_table(mode);
    }

    /* ── Mode-specific init ────────────────────── */
    switch (mode) {
    case SYNTH_MODE_FREE_PLAY:
        synthesizer_app_show_page(PAGE_MAIN);
        freeplay_ui_enter();
        /* Free Play uses per-note CMD_NOTE_ON with absolute MIDI notes —
         * disable bitmask sender to avoid double-triggering Board C. */
        piano_keyboard_set_bitmask_sender(NULL);
        /* force patch re-send handled by freeplay_update */  /* force re-send */
        if (tbl && tbl->m[1].snap_on_enter) {
            uint8_t snap_mask = 0;
            if (tbl->m[0].snap_on_enter) snap_mask |= 0x01;
            if (tbl->m[1].snap_on_enter) snap_mask |= 0x02;
            motor_comm_snap_to_zero(snap_mask);
            vTaskDelay(pdMS_TO_TICKS(1000));
            apply_motor_table(mode);  /* re-apply after snap */
        }
        break;
    case SYNTH_MODE_CHORD:
        synthesizer_app_show_page(PAGE_MAIN);
        chord_mode_enter();
        if (tbl && (tbl->m[0].snap_on_enter || tbl->m[1].snap_on_enter)) {
            uint8_t snap_mask = 0;
            if (tbl->m[0].snap_on_enter) snap_mask |= 0x01;
            if (tbl->m[1].snap_on_enter) snap_mask |= 0x02;
            motor_comm_snap_to_zero(snap_mask);
            vTaskDelay(pdMS_TO_TICKS(1000));
            apply_motor_table(mode);
        }
        ESP_LOGI(TAG, "Chord mode: M0=%u det, M1=%u det",
                 tbl ? tbl->m[0].detents : 0, tbl ? tbl->m[1].detents : 0);
        break;
    case SYNTH_MODE_LOOPER:
        /* Show page FIRST — user sees UI instantly while motor setup runs */
        synthesizer_app_show_page(PAGE_LOOPER);
        sequencer_page_refresh();
        piano_keyboard_set_bitmask_sender(NULL);
        if (exiting_settings) {
            apply_motor_table(mode);
        }
        looper_mode_enter();
        break;
    case SYNTH_MODE_BEAT_SAMPLER:
        synthesizer_app_show_page(PAGE_BEAT_SAMPLER);
        beat_sampler_mode_enter();
        /* Snap M0 onto detent 0 (cursor = C) — same snap_on_enter
         * handling as chord/freeplay. */
        if (tbl && tbl->m[0].snap_on_enter) {
            motor_comm_snap_to_zero(0x01);
            vTaskDelay(pdMS_TO_TICKS(1000));
            apply_motor_table(mode);
        }
        break;
    case SYNTH_MODE_SEQUENCER:
        synthesizer_app_show_page(PAGE_SEQUENCER);
        piano_keyboard_set_bitmask_sender(NULL);  /* keys routed via kb_note_handler */
        seq_mode_enter();
        break;
    case SYNTH_MODE_DJ_MIXER:
        synthesizer_app_show_page(PAGE_DJ_MIXER);
        dj_mode_enter();
        break;
    case SYNTH_MODE_MIDI:
        synthesizer_app_show_page(PAGE_MIDI);
        /* The page is driven by the keys, so they must not also play notes:
         * drop the bitmask sender (Board C would otherwise sound them) and
         * route presses through kb_note_handler → midi_mode_handle_key. */
        piano_keyboard_set_bitmask_sender(NULL);
        midi_mode_enter();
        break;
    case SYNTH_MODE_SETTINGS:
        /* Show page FIRST so user sees the settings UI while motors snap */
        synthesizer_app_show_page(PAGE_SETTINGS);
        settings_refresh_ui();
        settings_mode_enter();
        piano_keyboard_set_bitmask_sender(NULL);
        synth_state_set_mute(&s_synth_state, true);
        led_strip_all_off();
        motor_comm_snap_to_zero(0x03);  /* both motors */
        vTaskDelay(pdMS_TO_TICKS(1000));
        apply_motor_table(mode);
        break;
    default:
        break;
    }

    /* Apply this mode's dedicated volume as a source gain on Board C (skip
     * Settings — it has its own menu).  Entering the Turntable never changes
     * the synth buses' gain, and entering a synth mode leaves the Turntable
     * deck's gain on its own mode volume. */
    if (mode_has_volume(mode)) {
        s_synth_state.speaker_vol = s_synth_state.mode_spk_vol[mode];
        s_synth_state.hp_vol      = s_synth_state.mode_hp_vol[mode];
        s_synth_state.usb_vol     = s_synth_state.mode_usb_vol[mode];
        if (mode != SYNTH_MODE_DJ_MIXER) s_synth_vol_mode = mode;
        apply_source_gains(true);
        board_c_sync_usb_button_volume();
        ESP_LOGI(TAG, "Mode volume [%s]: SPK=%u%% HP=%u%% USB=%u%%",
                 synthesizer_app_mode_name(mode),
                 s_synth_state.speaker_vol, s_synth_state.hp_vol,
                 s_synth_state.usb_vol);
    }

    /* Persist current mode to NVS */
    nvs_handle_t nvs_h;
    if (nvs_open("synth", NVS_READWRITE, &nvs_h) == ESP_OK) {
        nvs_set_u8(nvs_h, "cur_mode", (uint8_t)s_current_mode);
        nvs_commit(nvs_h);
        nvs_close(nvs_h);
    }
}

/* ── Fn key mode navigation ────────────────────────
 *  Press   → open mode-nav overlay, M0 becomes a 6-detent selector
 *  Release → jump to the highlighted mode               */
static void fn_key_state_update(bool pressed) {
    uint32_t now_ms = esp_timer_get_time() / 1000;

    /* While the factory diagnostics page is open, Fn is a test target —
     * the page has its own exit gesture (hold AUX2). */
    if (diag_mode_is_active()) return;
    /* The Developer sub-page handles Fn as its Back button in btn_gpio_poll. */
    if (settings_developer_is_active()) return;

    if (pressed) {
        /* Cooldown: ignore Fn for a short window after a mode switch */
        if ((now_ms - s_mode_switch_cooldown_ms) < FN_COOLDOWN_MS) {
            return;
        }

        /* Calibration confirm kept as-is: Fn saves the zero point */
        if (s_current_mode == SYNTH_MODE_SETTINGS && settings_is_calibrating()) {
            settings_handle_fn_short_press();
            apply_motor_table(SYNTH_MODE_SETTINGS);
            ESP_LOGI(TAG, "Calibration: saved → restored knob mode");
            settings_refresh_ui();
            return;
        }

        /* Seed the menu's live bar with where the disc is right now, so it
         * starts under the disc instead of at the highlighted row.  Before
         * mode_nav_open() so the bar is already placed when it appears. */
        {
            uint16_t m0_now = 0;
            motor_comm_get_angle(0, &m0_now);
            mode_nav_track_angle((float)m0_now);
        }

        /* Enter the navigation overlay */
        mode_nav_open(s_current_mode);

        /* Exit per-mode motor behaviours that would fight nav's M0/M1.
         * Drum Looper's M0→M1 cascade would drag M1 while M0 traverses. */
        if (s_current_mode == SYNTH_MODE_LOOPER) {
            motor_comm_set_looper_cascade(false);
            ESP_LOGI(TAG, "Nav open: looper cascade disabled");
        }

        /* M0 becomes a one-click-per-menu-entry traversal knob */
        motor_comm_set_mode(0, MOTOR_MODE_DETENT);
        motor_comm_set_detents(0, mode_nav_visible_count());

        /* M1 becomes a 101-detent volume knob (SPK or HP, auto by detect) */
        motor_comm_set_mode(1, MOTOR_MODE_DETENT);
        motor_comm_set_detents(1, 101);

        /* Capture the pre-nav angle ONLY when the disc is settled. If a
         * previous restore is still in flight, keep its target instead —
         * re-capturing a mid-flight angle would make the next restore
         * land on the wrong position/mode on rapid press cycles. */
        if (!s_nav_m0_restore_pending) {
            uint16_t m0_deg = 0;
            motor_comm_get_angle(0, &m0_deg);
            s_nav_m0_orig_centideg = (uint16_t)((uint32_t)m0_deg * 100);
        }
        s_nav_m0_restore_pending  = false;   /* cancelled — re-armed on release */
        s_nav_m0_restore_start_ms = 0;
        nav_m0_snap(nav_m0_home_cd(s_current_mode));

        s_nav_last_m1_notch = 0xFF;
        s_nav_vol_mode      = -1;
        nav_m1_limits_enable(true);   /* Board B owns the spring at each end */

        /* Show the current mode's volume + snap M1 once (then release) */
        if (mode_has_volume(s_current_mode)) {
            nav_volume_kind_t output = nav_active_volume_kind();
            uint8_t v0 = nav_mode_volume(s_current_mode, output);
            mode_nav_update_volume(v0, output);
            nav_m1_snap(v0);
            s_nav_shown_output = nav_shown_key(output);
        } else {
            mode_nav_update_volume_none();
            s_nav_shown_output = 0xFF;
        }
        s_nav_vol_mode  = (int)s_current_mode;
        ESP_LOGI(TAG, "Fn DOWN → mode nav (M0: %u det, M1: vol) "
                 "home=%s @%u cd",
                 (unsigned)mode_nav_visible_count(),
                 synthesizer_app_mode_name(s_current_mode),
                 (unsigned)nav_m0_home_cd(s_current_mode));
    } else {
        if (!mode_nav_is_active()) return;

        synth_mode_t sel = mode_nav_get_selection();

        bool switched = (sel != s_current_mode);

        /* Switch the underlying page FIRST, while the nav overlay still
         * covers it. show_page() hides all pages including the overlay,
         * so once the new page is shown we only then clear nav state.
         * Hiding the overlay first would let LVGL paint one frame of the
         * previous mode's content — the classic release flicker. */
        if (switched) {
            synthesizer_app_set_mode(sel);
        } else {
            /* Same mode — restore motor config manually */
            apply_motor_table(sel);

            /* Looper: nav disabled the M0→M1 cascade — re-enable it */
            if (sel == SYNTH_MODE_LOOPER) {
                motor_comm_set_looper_cascade(true);
            }

            /* SFX browser was open on top: exit it and restore main page */
            if (sfx_mode_is_active()) {
                sfx_mode_exit();
                if (lvgl_port_lock(0)) {
                    if (s_page_objs[PAGE_SFX])
                        lv_obj_add_flag(s_page_objs[PAGE_SFX], LV_OBJ_FLAG_HIDDEN);
                    if (s_page_objs[PAGE_MAIN])
                        lv_obj_remove_flag(s_page_objs[PAGE_MAIN], LV_OBJ_FLAG_HIDDEN);
                    lvgl_port_unlock();
                }
                /* Mirror the AUX2 exit: hand the selection over to Free
                 * Play (user slots arm the sampler, factory re-asserts). */
                if (sel == SYNTH_MODE_FREE_PLAY)
                    freeplay_set_patch(sfx_get_current_fx());
            }
        }

        /* Settings entry parks both discs on row 0 and resets its cursor.
         * Restoring the pre-nav M0 angle here would snap the disc to some
         * other 7-detent row while the cursor (text highlight + AUX1
         * target) stayed at row 0 — the bar/selection offset. */
        bool settings_entry = switched && sel == SYNTH_MODE_SETTINGS;

        /* Clear nav state last — new page is already in place underneath */
        nav_m1_limits_enable(false);   /* the knob is free again outside nav */
        nav_vol_save_now();            /* flush a volume still waiting to settle */
        if (settings_entry) {
            s_nav_m0_snap_pending    = false;
            s_nav_m1_snap_pending    = false;
            s_nav_m0_restore_pending = false;
        } else {
            /* Arm the restore BEFORE closing the overlay: closing clears
             * nav_busy, and a mode that reads a motor as a control (the
             * Turntable platter) must stay off it until the restore below has
             * re-seated the motor and re-armed its spin-up grace. */
            s_nav_m0_restore_pending   = true;
            s_nav_m0_restore_start_ms  = esp_timer_get_time() / 1000;
            s_nav_m0_restore_last_send_ms = s_nav_m0_restore_start_ms;
        }
        mode_nav_close();

        /* A previewed volume while the overlay was open may have belonged to
         * a mode that was not selected on release; re-assert the actual
         * current mode and Turntable deck levels. */
        apply_source_gains(true);
        board_c_sync_usb_button_volume();

        /* Restore M0 to the angle it had BEFORE entering nav: snap now,
         * release via poll task after transit. */
        if (!settings_entry) {
            motor_comm_set_angle(0, s_nav_m0_orig_centideg);
        }

        ESP_LOGI(TAG, "Fn UP → jump to %s", synthesizer_app_mode_name(sel));
    }
}

/* ── Freeplay state: patch browsing via buttons ── */
/* ── Chord mode update (Phase 2) ──────────────────
 *  Motors select root + quality; piano keys trigger playback. */

/* ================================================================ */
/*  LED strip refresh — called by key handler + octave poll         */
/*  LEDs 0‑11: per-key colour (locked at press-time octave)         */
/*  LEDs 12‑13: always show current octave (for new keys)           */
/* ================================================================ */

/* ═══════════════════════════════════════════════════════
 *  Mode callback wrappers — match motor_table signatures
 * ═══════════════════════════════════════════════════════ */

static void mode_freeplay_angles(float m0, float m1, int8_t oct) {
    freeplay_update(m0, m1, oct);
}

static void mode_freeplay_notches(uint8_t m0n, uint8_t m1n) {
    freeplay_disc_notches(m0n, m1n);
}

static void mode_chord_angles(float m0, float m1, int8_t oct) {
    (void)oct;
    chord_update_angles(m0, m1);
}

static void mode_chord_notches(uint8_t m0n, uint8_t m1n) {
    chord_update_notches(m0n, m1n);
}

static void mode_beat_sampler_notches(uint8_t m0n, uint8_t m1n) {
    beat_sampler_update_notches(m0n, m1n);
}

static void mode_settings_angles(float m0, float m1, int8_t oct) {
    (void)m1; (void)oct;
    settings_track_angle(m0);
}

static void mode_settings_notches(uint8_t m0n, uint8_t m1n) {
    settings_update_notches(m0n, m1n);
}

/* ================================================================ */
/*  Octave poll task — watches for Board B knob changes             */
/* ================================================================ */
static void synth_octave_poll_task(void *pvParameters)
{
    (void)pvParameters;
    ESP_LOGI(TAG, "Octave poll task started (10 ms interval)");

    /* Init per‑key state and set initial LED colours */
    for (int i = 0; i < NUM_KEYS; i++) s_key_octave[i] = -99;
    led_refresh();

    bool motor_was_alive = false;
    bool initial_motor_replay_done = false;

    for (;;) {
        s_oct_poll_count++;
        hw_save_poll();          /* commit a deferred NVS write once settled */
        /* Remote-test VU peak probe (5 s armed window) */
        if (s_vu_probe_active) {
            uint8_t v = sound_comm_get_vu_level();
            if (v > s_vu_probe_max) s_vu_probe_max = v;
            if (esp_timer_get_time() - s_vu_probe_start_us > 5000000) {
                s_vu_probe_active = false;
            }
        }
        bool motor_alive = motor_comm_is_alive();
        bool app_init_complete = atomic_load_explicit(
            &s_app_init_complete, memory_order_acquire);
        if (app_init_complete) {
            if (motor_alive && (!motor_was_alive || !initial_motor_replay_done)) {
                restore_motor_runtime_state();
                initial_motor_replay_done = true;
            }
            motor_was_alive = motor_alive;

            /* Board C resets its codec defaults on reboot (USB-audio role
             * toggle, etc.); re-assert fixed HW volume and source gains. */
            bool audio_alive = sound_comm_is_alive();
            if (audio_alive && !s_c_audio_provisioned) board_c_audio_provision();
            if (!audio_alive) s_c_audio_provisioned = false;
        } else {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }

        /* ── SFX exit: drive M0 onto the M1-selected Free Play octave,
         *    then release the hold so Board B resyncs its octave detector
         *    from the actual detent.  While this runs, ignore octave
         *    notifications from Board B (they still carry the pre-SFX
         *    octave until the release lands). ── */
        if (s_sfx_m0_sync_pending) {
            if (s_current_mode != SYNTH_MODE_FREE_PLAY ||
                sfx_mode_is_active() || mode_nav_is_active()) {
                s_sfx_m0_sync_pending = false;
                s_sfx_m0_sync_released = false;
            } else if (s_held_note_count > 0) {
                /* Key tracking took M0 back; don't fight its SET_ANGLE. */
                motor_comm_clear_octave_update();
                s_sfx_m0_sync_pending = false;
                s_sfx_m0_sync_released = false;
            } else {
                uint32_t sync_now = esp_timer_get_time() / 1000;
                if (!s_sfx_m0_sync_released) {
                    if ((sync_now - s_sfx_m0_sync_last_send_ms) >=
                        SFX_M0_SYNC_RETRY_MS) {
                        s_sfx_m0_sync_last_send_ms = sync_now;
                        motor_comm_set_angle(0, s_sfx_m0_sync_cd);
                    }
                    if ((sync_now - s_sfx_m0_sync_start_ms) >=
                        SFX_M0_SYNC_SETTLE_MS) {
                        s_sfx_m0_sync_released = true;
                        s_sfx_m0_sync_release_ms = sync_now;
                        motor_comm_set_mode(0, MOTOR_MODE_DETENT);
                        motor_comm_set_detents(0, 5);
                    }
                } else if ((sync_now - s_sfx_m0_sync_release_ms) >=
                           SFX_M0_SYNC_RELEASE_GUARD_MS) {
                    motor_comm_clear_octave_update();
                    s_sfx_m0_sync_pending = false;
                    s_sfx_m0_sync_released = false;
                }
            }
        }

        /* ── Read current mode table ────────────── */
        const mode_motor_table_t *tbl = &s_motor_table[s_current_mode];

        /* ── Octave tracking (only if mode uses it, skip during SFX/nav) ── */
        if (tbl->track_octave && !sfx_mode_is_active() && !mode_nav_is_active() &&
            !s_sfx_m0_sync_pending) {
            bool fwd = (s_current_mode != SYNTH_MODE_FREE_PLAY);
            synth_state_poll_octave(&s_synth_state, fwd);
        }
        /* Refresh every tick: the AUX guidance LEDs (14-17) breathe and
         * blink, so the strip cannot wait for octave-change events. */
        led_refresh();
        fn_key_poll();
        diag_tick();
        fw_page_tick();
        settings_developer_tick();
        midi_in_poll();          /* notes and controls from a MIDI host */
        midi_clock_poll();       /* the clock setting, for Board C */
        host_params_poll();      /* and values the SysEx editor asks about */

        /* Output route (SPK / HP / USB) can change at any time (jack plug,
         * USB host stream start/stop): move both source gains to that
         * output's per-mode volume table.  While nav is open the overlay
         * owns the preview (see the nav poll block). */
        if (s_c_audio_provisioned && !mode_nav_is_active())
            apply_source_gains(false);

        /* The editor is writing the card: no mode may load or play from
         * it, and the discs do nothing.  Keys cancel. */
        if (host_link_poll()) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }

        /* ── Deferred sequencer UI refresh (avoids LVGL calls from RX task) ── */
        sequencer_process_deferred();

        /* ── M0 cycling timer (Free Play only, runs at poll rate) ── */
        if (s_current_mode == SYNTH_MODE_FREE_PLAY && !sfx_mode_is_active() &&
            !mode_nav_is_active()) {
            freeplay_cycle_tick();
        }

        /* ── Settings mode: periodic detent re-send.
         * Do NOT re-send SET_MODE here: Board B's SET_MODE clears any
         * in-flight SET_ANGLE position spring, which aborted the M0/M1
         * snaps mid-travel (M0 overshot onto the wrong row and M1 was
         * cut loose with residual velocity, ringing for seconds).  The
         * detent count is idempotent and leaves the snaps alone.  The
         * factory diag page keeps its own motor layout while open. ── */
        static uint32_t s_last_mode_send_ms = 0;
        uint32_t now_ms = esp_timer_get_time() / 1000;
        if (s_current_mode == SYNTH_MODE_SETTINGS &&
            !settings_is_calibrating() &&
            !settings_developer_is_active() &&
            !settings_developer_snap_active() &&
            !sfx_mode_is_active() &&
            !mode_nav_is_active() &&
            !diag_mode_is_active() &&
            (now_ms - s_last_mode_send_ms) >= 500) {
            s_last_mode_send_ms = now_ms;
            motor_comm_set_detents(0, tbl->m[0].detents);
            motor_comm_set_detents(1, tbl->m[1].detents);
        }

        /* ── Notch routing: mode nav consumes M0+M1, else table callback ── */
        if (mode_nav_is_active()) {
            /* The selection bar follows the continuous M0 angle (~50 Hz),
             * so it tracks the disc between detents as well.  Own flag —
             * independent of whether a notch changed. */
            float m0_deg = 0.0f, m1_deg = 0.0f;
            if (motor_comm_poll_angles(&m0_deg, &m1_deg)) {
                mode_nav_track_angle(m0_deg);
                /* The volume needle rides M1's own angle, so it moves with
                 * the encoder instead of stepping once per whole notch. */
                mode_nav_track_volume_angle(m1_deg);
            }

            uint8_t m0_notch = 0, m1_notch = 0;
            if (motor_comm_poll_notches(&m0_notch, &m1_notch)) {
                /* ── M0: ABSOLUTE angle mapping — notch 0..6 = mode index ── */
                if (s_nav_m0_snap_pending) {
                    /* Disc is self-moving toward its home angle — ignore
                     * transient notch frames so modes don't flicker. */
                } else if (m0_notch < mode_nav_visible_count()) {
                    mode_nav_set_selection(mode_nav_mode_at(m0_notch));
                }

                /* ── M1: absolute volume knob for the highlighted mode ── */
                if (s_nav_m1_snap_pending) {
                    /* Disc is self-moving toward its snap target — only
                     * re-baseline so the first user turn reads cleanly. */
                    s_nav_last_m1_notch = m1_notch;
                } else if (m1_notch != s_nav_last_m1_notch) {
                    s_nav_last_m1_notch = m1_notch;
                    /* Board B keeps the disc inside 0..356°, so the notch
                     * never wraps and needs no decoding here. */
                    uint8_t v = m1_notch > 100 ? 100 : m1_notch;
                    nav_m1_apply_volume(v);
                }
            }

            /* ── Ends re-assert: Board B owns the spring, but it forgets the
             *  limits if it reboots, so refresh them while the page is up. ── */
            {
                static uint32_t s_last_limit_ms = 0;
                uint32_t now_lim = esp_timer_get_time() / 1000;
                if (now_lim - s_last_limit_ms >= 1000) {
                    s_last_limit_ms = now_lim;
                    nav_m1_limits_enable(
                        mode_has_volume(mode_nav_get_selection()));
                }
                /* Persist the volume once the knob has settled (see
                 * NAV_VOL_SAVE_MS). */
                if (s_nav_vol_dirty &&
                    now_lim - s_nav_vol_dirty_ms >= NAV_VOL_SAVE_MS) {
                    nav_vol_save_now();
                }
            }

            /* ── Snap release: after transit, drop back to detent mode
             *  so the spring-hold clears and the disc turns freely. ── */
            if (s_nav_m1_snap_pending &&
                (esp_timer_get_time() / 1000 - s_nav_m1_snap_start_ms) >= NAV_SNAP_SETTLE_MS) {
                s_nav_m1_snap_pending = false;
                motor_comm_set_mode(1, MOTOR_MODE_DETENT);
                motor_comm_set_detents(1, 101);
            }

            /* ── M0 snap: re-send every 150ms in case Board B dropped the
             *  first SET_ANGLE (manual-override cooldown). After transit,
             *  release the hold so the disc turns freely at home. ── */
            if (s_nav_m0_snap_pending) {
                uint32_t t_snap = esp_timer_get_time() / 1000;
                if (t_snap - s_nav_m0_snap_last_send_ms >= NAV_SNAP_RETRY_MS) {
                    s_nav_m0_snap_last_send_ms = t_snap;
                    motor_comm_set_angle(0, s_nav_m0_snap_target_cd);
                }
                if (t_snap - s_nav_m0_snap_start_ms >= NAV_SNAP_SETTLE_MS) {
                    s_nav_m0_snap_pending = false;
                    motor_comm_set_mode(0, MOTOR_MODE_DETENT);
                    motor_comm_set_detents(0, mode_nav_visible_count());
                }
            }

            /* ── Volume display tracks highlighted mode + HP plug state ──
             *  Same logic as settings brightness: the M1 disc stays free;
             *  turning it writes the value via absolute notch reads. */
            synth_mode_t sel_d = mode_nav_get_selection();
            nav_volume_kind_t output = nav_active_volume_kind();
            uint8_t shown = nav_shown_key(output);
            if ((int)sel_d != s_nav_vol_mode ||
                shown != s_nav_shown_output) {
                /* Re-snap the disc only when the mode or output changed —
                 * the USB loading flag alone just redraws the label. */
                bool sel_changed = ((int)sel_d != s_nav_vol_mode);
                bool out_changed = ((uint8_t)output !=
                                    (s_nav_shown_output & ~NAV_SHOWN_USB_LOADING));
                bool resnap = sel_changed || out_changed;
                s_nav_vol_mode = (int)sel_d;
                s_nav_shown_output = shown;
                if (mode_has_volume(sel_d)) {
                    uint8_t v = nav_mode_volume(sel_d, output);
                    mode_nav_update_volume(v, output);
                    if (resnap) nav_m1_snap(v);  /* sync disc, then release */
                    if (out_changed) {
                        /* The active output's dB curve changed while the
                         * overlay is open: both sources move to the new
                         * output's table; the highlighted synth mode follows
                         * the dial's current value. */
                        uint8_t syn_pct =
                            (sel_d != SYNTH_MODE_DJ_MIXER)
                                ? v : nav_mode_volume(s_synth_vol_mode, output);
                        source_gain_send(SRC_GAIN_DECK,
                                         nav_mode_volume(SYNTH_MODE_DJ_MIXER, output),
                                         output, false);
                        source_gain_send(SRC_GAIN_SYNTH, syn_pct, output, false);
                    }
                    if (sel_changed) board_c_sync_usb_button_volume();
                } else {
                    mode_nav_update_volume_none();
                    if (!mode_has_volume(mode_nav_get_selection()))
                        nav_m1_limits_enable(false);
                }
            }
        } else if (tbl->on_notches && !sfx_mode_is_active() &&
                   !s_nav_m0_restore_pending) {
            uint8_t m0_notch, m1_notch;
            if (motor_comm_poll_notches(&m0_notch, &m1_notch)) {
                tbl->on_notches(m0_notch, m1_notch);
            }
        }

        /* ── M0 restore-to-home after nav exit: re-send the snap every
         *  150ms in case Board B dropped it, then release the spring hold
         *  by re-applying the mode table after transit. ── */
        if (s_nav_m0_restore_pending && !mode_nav_is_active()) {
            uint32_t t_rest = esp_timer_get_time() / 1000;
            if (t_rest - s_nav_m0_restore_last_send_ms >= NAV_SNAP_RETRY_MS) {
                s_nav_m0_restore_last_send_ms = t_rest;
                motor_comm_set_angle(0, s_nav_m0_orig_centideg);
            }
            if (t_rest - s_nav_m0_restore_start_ms >= NAV_SNAP_SETTLE_MS) {
                apply_motor_table(s_current_mode);
                if (s_current_mode == SYNTH_MODE_DJ_MIXER) {
                    dj_mode_restore_motors();
                }
                /* Cleared last: nav_busy stays true through the motor
                 * re-apply and the DJ restore's fresh spin-up grace. */
                s_nav_m0_restore_pending = false;
            }
        }

        /* ── Dispatch angles via table callback (skip during SFX/nav) ── */
        if (!sfx_mode_is_active() && !mode_nav_is_active()) {
            float m0_deg, m1_deg;
            if (motor_comm_poll_angles(&m0_deg, &m1_deg)) {
                if (tbl->on_angles) {
                    tbl->on_angles(m0_deg, m1_deg, s_synth_state.current_octave);
                }
                /* M0/M1 as a PC scroll wheel / trackpad, in every mode. */
                midi_mode_hid_pump(m0_deg, m1_deg);
            }
        }

        /* ── Looper: refresh only on beat/deferred — not periodic */
#if 0
            static int looper_refresh_cnt = 0;
            if (++looper_refresh_cnt >= 1) {
                looper_refresh_cnt = 0;
                sequencer_page_refresh();
            }
#endif

        /* ── SFX browser poll (M0 angle → FX selection) ── */
        if (sfx_mode_is_active() && !mode_nav_is_active()) {
            sfx_mode_poll();
            static uint16_t s_last_sfx_disp = 0xFFFF;
            uint16_t fx = sfx_get_current_fx();
            if (fx != s_last_sfx_disp) {
                s_last_sfx_disp = fx;
                sfx_page_update(fx, sfx_get_patch_name(fx));
            }
        }

        /* ── Slot-name cache: at every startup, ask Board C for the
         * load_info.json slot names right away — long before any picker
         * opens.  The freeplay chip may show a restored user slot whose
         * name is not cached yet.  Board C stays silent until its ~2 s
         * JSON parse finishes, so timed-out answers are retried
         * (beat_sampler_slot_sync_poll).  Beat & Sampler runs its own
         * poll — skip there (the response queue is shared). ── */
        if (s_current_mode != SYNTH_MODE_BEAT_SAMPLER) {
            if (!beat_sampler_names_synced()) {
                static int64_t s_last_name_req_us = -3000000;  /* fire at boot */
                int64_t now_us = esp_timer_get_time();
                if (now_us - s_last_name_req_us > 2500000) {
                    s_last_name_req_us = now_us;
                    beat_sampler_request_names_sync();
                }
            }
            bool names_were_synced = beat_sampler_names_synced();
            beat_sampler_slot_sync_poll();
            if (!names_were_synced && beat_sampler_names_synced() &&
                s_current_mode == SYNTH_MODE_FREE_PLAY) {
                freeplay_refresh_sample_labels();   /* paint the real name */
            }
        }

        /* ── Poll the active SD-backed mode; the response queue is shared. ── */
        if (s_current_mode == SYNTH_MODE_DJ_MIXER) dj_mode_poll();
        else if (s_current_mode == SYNTH_MODE_MIDI) midi_mode_poll();
        else if (s_current_mode == SYNTH_MODE_CHORD) chord_mode_poll();
        else if (s_current_mode == SYNTH_MODE_BEAT_SAMPLER) beat_sampler_poll();
        else if (s_current_mode == SYNTH_MODE_SEQUENCER) seq_poll();
        else if (s_current_mode == SYNTH_MODE_LOOPER) looper_poll();

        /* CONFIG_FREERTOS_HZ=100 → 1 tick = 10 ms. Must stay ≥1 tick:
         * a 0-tick delay returns immediately and busy-loops this task,
         * starving IDLE0 and tripping the task watchdog. */
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

static void restore_motor_runtime_state(void)
{
    motor_comm_discard_updates();
    apply_motor_table(s_current_mode);

    if (mode_nav_is_active()) {
        synth_mode_t selection = mode_nav_get_selection();
        motor_comm_set_mode(0, MOTOR_MODE_DETENT);
        motor_comm_set_detents(0, mode_nav_visible_count());
        motor_comm_set_mode(1, MOTOR_MODE_DETENT);
        motor_comm_set_detents(1, 101);
        nav_m0_snap(nav_m0_home_cd(selection));
        if (mode_has_volume(selection)) {
            uint8_t volume = nav_mode_volume(selection,
                                             nav_active_volume_kind());
            nav_m1_snap(volume);
        }
    } else if (s_current_mode == SYNTH_MODE_SETTINGS &&
               settings_is_calibrating()) {
        motor_comm_set_mode(0, MOTOR_MODE_FREE_SPIN);
        motor_comm_set_mode(1, MOTOR_MODE_FREE_SPIN);
    } else if (sfx_mode_is_active()) {
        sfx_mode_restore_motor_state();
    } else if (s_current_mode == SYNTH_MODE_FREE_PLAY) {
        freeplay_restore_motor_state();
    } else if (s_current_mode == SYNTH_MODE_LOOPER) {
        motor_comm_set_looper_cascade(true);
    } else if (s_current_mode == SYNTH_MODE_SEQUENCER) {
        seq_mode_enter();   /* re-sync playhead + role + Board C clock */
    } else if (s_current_mode == SYNTH_MODE_DJ_MIXER) {
        dj_mode_restore_motors();
    }

    ESP_LOGI(TAG, "Board B state restored: mode=%s nav=%d sfx=%d",
             synthesizer_app_mode_name(s_current_mode),
             mode_nav_is_active(), sfx_mode_is_active());
}

/* ================================================================ */
/*  Public API                                                      */
/* ================================================================ */
synthesizer_page_t synthesizer_app_current_page(void)
{
    return s_current_page;
}

void synthesizer_app_show_page(synthesizer_page_t page) {
    ESP_LOGI(TAG, "show_page: %d (%s)", (int)page,
             page == PAGE_BOOT ? "Boot" :
             page == PAGE_MAIN ? "Main" :
             page == PAGE_EFFECTS ? "Effects" :
             page == PAGE_MOTOR_ASSIGN ? "MotorAssign" :
             page == PAGE_SETTINGS ? "Settings" :
             page == PAGE_SFX ? "SFX" :
             page == PAGE_LOOPER ? "Looper" :
             page == PAGE_SEQUENCER ? "Sequencer" :
             page == PAGE_DJ_MIXER ? "Turntable" :
             page == PAGE_DJ_BROWSER ? "Turntable Files" :
             page == PAGE_MIDI ? "MIDI / USB Out" :
             page == PAGE_BEAT_SAMPLER ? "Beat & Sampler" :
             page == PAGE_TRIM ? "Waveform Trim" :
             page == PAGE_MIC ? "USB Mic" :
             page == PAGE_DIAGNOSE ? "Factory Diag" :
             page == PAGE_FIRMWARE ? "Firmware" : "?");

    if (page >= PAGE_COUNT) return;
    s_current_page = page;

    /* Hide all pages, show selected one.
     * Flags are picked up by LVGL on its next render tick — no need to
     * call lv_timer_handler() here (blocks caller waiting for DMA flush). */
    if (lvgl_port_lock(0)) {
        for (int i = 0; i < PAGE_COUNT; i++) {
            if (s_page_objs[i] != NULL) {
                lv_obj_add_flag(s_page_objs[i], LV_OBJ_FLAG_HIDDEN);
            }
        }
        if (s_page_objs[page] != NULL) {
            lv_obj_remove_flag(s_page_objs[page], LV_OBJ_FLAG_HIDDEN);
        }
        /* Wake LVGL task so the page renders on the next tick — replaces
         * the removed lv_timer_handler() which blocked the caller. */
        lvgl_port_task_wake(LVGL_PORT_EVENT_DISPLAY, NULL);
        lvgl_port_unlock();
    }

    /* Force a full grid repaint when entering the sequencer page */
    if (page == PAGE_LOOPER) {
        sequencer_page_enter();
    }
}

void synthesizer_app_run(void) {
}

/* Blocking flush callback. Window commands and pixel data complete before
 * the draw buffer is released, so no asynchronous descriptor or buffer
 * lifetime crosses this function boundary. */
static void app_flush_cb(lv_display_t *disp, const lv_area_t *area,
                         uint8_t *px_map)
{
    s_flush_count++;
    uint16_t x1 = (uint16_t)area->x1;
    uint16_t x2 = (uint16_t)area->x2;
    /* MADCTL 0xA0: physical column = logical row + 12 offset (see driver) */
    uint16_t y1 = (uint16_t)(area->y1 + 12);
    uint16_t y2 = (uint16_t)(area->y2 + 12);

    /* Window commands batched into 2-byte-pair SPI transactions: each
     * polling transmit costs ~100s of µs on this bus, and the old
     * byte-at-a-time path (11 transactions per flush) was a measurable
     * chunk of every render pass. */
    uint8_t d[4];
    d[0] = x1 >> 8; d[1] = x1 & 0xFF; d[2] = x2 >> 8; d[3] = x2 & 0xFF;
    lcd_cmd4(0x2A, d);            /* SET_COLUMN_ADDRESS */
    d[0] = y1 >> 8; d[1] = y1 & 0xFF; d[2] = y2 >> 8; d[3] = y2 & 0xFF;
    lcd_cmd4(0x2B, d);            /* SET_PAGE_ADDRESS */
    lcd_cmd(0x2C);                /* WRITE_MEMORY_START */

    size_t len = (size_t)(area->x2 - area->x1 + 1) *
                 (size_t)(area->y2 - area->y1 + 1) * 2;
    uint8_t *ptr = px_map;
    while (len > 0) {
        size_t sz = (len > LCD_SPI_CHUNK_SIZE) ? LCD_SPI_CHUNK_SIZE : len;
        spi_transaction_t t = {
            .length = sz * 8,
            .tx_buffer = ptr,
            .user = (void *)1,   /* DC=1: pixel data */
        };
        ESP_ERROR_CHECK(spi_device_polling_transmit(lcd_spi_dev, &t));
        ptr += sz;
        len -= sz;
    }

    /* The editor's screen mirror, if one is open: a copy, nothing more. */
    screen_mirror_flush(area->x1, area->y1, area->x2, area->y2, px_map);
    lv_display_flush_ready(disp);
}

esp_err_t synthesizer_app_init(void) {
    esp_err_t ret;

    /* 1. Hardware reset (before power supply, as in lvgl.c) */
    ESP_LOGI(TAG, "Hardware reset");
    lcd_hw_reset();

    /* 2. Power supply */
    ESP_LOGI(TAG, "Initialising power supply pins");
    pwr_supply_init();

    /* 3. SPI */
    ESP_LOGI(TAG, "Initialising SPI bus @ %d Hz", LCD_SPI_CLK_HZ);
    lcd_spi_init();

    /* 4. LVGL port — Core 1 renders and flushes synchronously */
    ESP_LOGI(TAG, "Initialising LVGL port");
    lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    port_cfg.task_priority = 7;
    port_cfg.task_stack     = 16384;
    port_cfg.task_affinity  = 1;   /* LVGL on Core 1 — isolated from UI/main on Core 0 */
    port_cfg.task_max_sleep_ms = 5;  /* never idle-sleep long — responsive rendering */
    ESP_ERROR_CHECK(lvgl_port_init(&port_cfg));

    ESP_LOGI(TAG, "Creating LVGL display (428x142, single-buffer, PARTIAL, 80MHz SPI)");

    if (lvgl_port_lock(0)) {
        lcd_raw_init();
        lcd_cmd(0x36); lcd_data(0xA0);

        size_t buf_size = DRAW_BUF_SIZE;
        void *buf = heap_caps_malloc(buf_size, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        if (!buf) {
            ESP_LOGW(TAG, "Internal DMA alloc failed (%u B; internal free=%u, "
                     "largest=%u) — trying PSRAM (S3 GDMA can read it)",
                     (unsigned)buf_size,
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
            buf = heap_caps_malloc(buf_size, MALLOC_CAP_SPIRAM);
        }
        if (!buf) {
            ESP_LOGE(TAG, "Unable to allocate %u-byte LCD draw buffer", (unsigned)buf_size);
            lvgl_port_unlock();
            return ESP_ERR_NO_MEM;
        }
        ESP_LOGI(TAG, "Draw buffer: 1x%u KB in %s",
                 (unsigned)(buf_size / 1024),
                 esp_ptr_external_ram(buf) ? "PSRAM" : "internal DMA");

        lv_display_t *disp = lv_display_create(LCD_H_RES, LCD_V_RES);
        lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565_SWAPPED);
        lv_display_set_buffers(disp, buf, NULL, buf_size,
                               LV_DISPLAY_RENDER_MODE_PARTIAL);
        lv_display_set_flush_cb(disp, app_flush_cb);
        lv_display_set_rotation(disp, LV_DISPLAY_ROTATION_0);
        /* Paint faster than the Kconfig default (CONFIG_LV_DEF_REFR_PERIOD).
         * That 20 ms timer is pure latency on top of the app's own update
         * tick, and the Turntable needle is the only thing that animates
         * continuously — its dirty area is a small wedge, so the extra
         * refreshes cost a fraction of a full-screen flush. */
        lv_timer_t *refr = lv_display_get_refr_timer(disp);
        if (refr) {
            lv_timer_set_period(refr, 10);
            ESP_LOGI(TAG, "Refresh timer: 10 ms (was CONFIG_LV_DEF_REFR_PERIOD)");
        }
        ESP_LOGI(TAG, "Display config done — calling create_ui");

        create_ui(disp);
        lvgl_port_unlock();
    }

    ESP_LOGI(TAG, "create_ui returned");

    /* 4b. Start octave poll task IMMEDIATELY after LVGL —
     *     before any I2C/UART/NVS init that might crash.
     *     Pinned to CPU1: it must never busy-loop on CPU0 and
     *     starve IDLE0 into the task watchdog.  */
    xTaskCreatePinnedToCore(synth_octave_poll_task, "octave_poll", 8192, NULL,
                            4, NULL, 0);
    ESP_LOGI(TAG, "Octave poll task created (stack 8K, priority 4, CPU0)");

    /* 5. I²C master */

    /* 6. Sound engine comm (I²C → Board C) */
    ret = sound_comm_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Sound comm init failed: %s", esp_err_to_name(ret));
    }
    screen_mirror_init();

    /* 7. LED strip */
    led_strip_init();

    /* 8. Piano keyboard */
    ret = piano_keyboard_init(kb_note_handler, NULL);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "keyboard init failed: %s", esp_err_to_name(ret));
    }

    /* Register fire-and-forget bitmask sender for responsive keypress */
    piano_keyboard_set_bitmask_sender(sound_comm_send_keypress_bits);
    ESP_LOGI(TAG, "Keypress bitmask sender registered");

    /* 8. Motor comm (UART to Board B) */
    ret = motor_comm_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Motor comm init failed: %s", esp_err_to_name(ret));
    }

    /* Set motor modes: M0=detent knob, M1=detent (not free-spin) */
    motor_comm_set_mode(0, MOTOR_MODE_DETENT);
    motor_comm_set_mode(1, MOTOR_MODE_DETENT);
    ESP_LOGI(TAG, "Motor modes: M0=DETENT, M1=DETENT");

    /* 10. Connection monitor (UART→B, I²C→C) */
    ret = i2c_connection_monitor_init();

    /* 12. Initialise NVS flash for preset persistence (Phase 0.4) */
    esp_err_t nvs_err = nvs_flash_init();
    if (nvs_err == ESP_ERR_NVS_NO_FREE_PAGES ||
        nvs_err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS flash needs erase — erasing...");
        nvs_err = nvs_flash_erase();
        if (nvs_err == ESP_OK) nvs_err = nvs_flash_init();
    }
    if (nvs_err != ESP_OK) {
        ESP_LOGW(TAG, "NVS init: %s (presets use defaults)", esp_err_to_name(nvs_err));
    } else {
        ESP_LOGI(TAG, "NVS flash initialised");
    }

    /* 14. Initialise synth state */
    synth_state_init(&s_synth_state);
    ESP_LOGI(TAG, "Synth state initialised");

    /* Copy NVS-loaded hardware settings into runtime variables */
    led_strip_set_brightness(s_synth_state.led_brightness);
    s_setting_brightness = s_synth_state.led_brightness;
    ESP_LOGI(TAG, "HW settings from NVS: LED=%d%%, SPK=%d%%, HP=%d%%",
             s_synth_state.led_brightness, s_synth_state.speaker_vol, s_synth_state.hp_vol);

    /* Restore last mode from NVS */
    nvs_handle_t nvs_h;
    if (nvs_open("synth", NVS_READONLY, &nvs_h) == ESP_OK) {
        uint8_t mode_u8;
        if (nvs_get_u8(nvs_h, "cur_mode", &mode_u8) == ESP_OK &&
            mode_u8 < SYNTH_MODE_COUNT) {
            s_current_mode = (synth_mode_t)mode_u8;
            if (mode_nav_index_of(s_current_mode) < 0) {
                /* Mode was retired from the menu after it was saved. */
                ESP_LOGW(TAG, "NVS: mode %u is not in the nav menu — "
                              "falling back to Free Play", mode_u8);
                s_current_mode = SYNTH_MODE_FREE_PLAY;
            }
            ESP_LOGI(TAG, "NVS: restored mode → %s",
                     synthesizer_app_mode_name(s_current_mode));
        }
        nvs_close(nvs_h);
    }

    /* The synth buses keep the restored mode's gain when it is a synth
     * mode; the Turntable deck always uses the Turntable mode's volume. */
    s_synth_vol_mode =
        (mode_has_volume(s_current_mode) && s_current_mode != SYNTH_MODE_DJ_MIXER)
            ? s_current_mode : SYNTH_MODE_FREE_PLAY;

    /* Load persisted sound FX from NVS and apply to Board C */
    sfx_load_from_nvs();
    ESP_LOGI(TAG, "NVS: restored sound_fx=%d", sfx_get_current_fx());
    sound_comm_set_sound_fx(sfx_get_current_fx());
    freeplay_set_patch(sfx_get_current_fx());  /* sync freeplay module */

    /* Ask for the slot-name list (load_info.json) NOW — Board C is up or
     * about to be; the wait loop below consumes it before the UI is
     * shown, so the first Free Play paint already shows the restored
     * user-slot's real name instead of "- reserved -". */
    beat_sampler_request_names_sync();

    /* Wait for Boards B & C to be ready before showing synth UI */
    ESP_LOGI(TAG, "Waiting for Board B (motor) & Board C (sound)...");
    bool b_ready = false, c_ready = false;
    int wait_ms = 0;
    /* Parallel SimpleFOC alignment is ~5.2s; Board B now requires the
     * aluminum discs to remain settled at zero before advertising READY. */
    const int MAX_WAIT_MS = 15000;

    /* Send initial pings to wake up boards */
    motor_comm_ping();
    sound_comm_send(CMD_REQ_STATUS, NULL, 0);  /* request sound engine status */

    while ((!b_ready || !c_ready) && wait_ms < MAX_WAIT_MS) {
        vTaskDelay(pdMS_TO_TICKS(50));  /* smooth animation */
        wait_ms += 50;

        if (!b_ready) {
            /* The single pre-loop ping is usually sent before Board B's
             * UART is up — re-ping periodically or is_alive() never
             * becomes true and the motor table is never applied. */
            static uint32_t s_last_ping_ms = 0;
            uint32_t now_ms = esp_timer_get_time() / 1000;
            if (now_ms - s_last_ping_ms >= 500) {
                s_last_ping_ms = now_ms;
                motor_comm_ping();
            }
            b_ready = motor_comm_is_alive();
            if (b_ready) ESP_LOGI(TAG, "Board B ready after %d ms", wait_ms);
        }
        if (!c_ready) {
            i2c_connection_status_t status;
            i2c_connection_monitor_get_status(&status);
            c_ready = (status.audio_board == BOARD_STATUS_CONNECTED);
            if (c_ready) ESP_LOGI(TAG, "Board C ready after %d ms", wait_ms);
        }

        /* Consume the slot-name list while we wait (requested just above):
         * the retry watchdog inside tolerates Board C still booting its
         * ~2 s load_info.json parse.  The octave task has not started yet
         * — single consumer, no race. */
        if (!beat_sampler_names_synced()) {
            beat_sampler_slot_sync_poll();
        }
    }
    if (!b_ready) {
        ESP_LOGE(TAG, "Board B did not respond or FOC init failed (%d ms)",
                 MAX_WAIT_MS);
    }
    if (!c_ready) {
        ESP_LOGE(TAG, "Board C did not respond in %d ms", MAX_WAIT_MS);
    }
    if (!b_ready || !c_ready) {
        int err = (!b_ready && !c_ready) ? BOOT_ERR_BOTH
                : (!b_ready)              ? BOOT_ERR_BOARD_B
                                          : BOOT_ERR_BOARD_C;
        boot_show_error(err);
        return ESP_ERR_TIMEOUT;
    }

    /* Apply motor table for the restored mode — motors were configured
     * with defaults before Board B was online, so the detent counts
     * from the table were never sent. */
    if (b_ready) {
        apply_motor_table(s_current_mode);
        ESP_LOGI(TAG, "Boot: applied motor table for mode %s",
                 synthesizer_app_mode_name(s_current_mode));
        /* Board B advertises READY only after both motors have settled and
         * been group-validated at calibrated zero. SET_MODE above performs
         * the synchronized handoff; a second SNAP here would be redundant. */
        ESP_LOGI(TAG, "Boot: accepted Board B verified-zero handoff");
    }

    /* Fill bar to 100% and hold briefly so user sees completion */
    if (lvgl_port_lock(0)) {
        if (s_boot_bar_timer) lv_timer_pause(s_boot_bar_timer);
        if (s_boot_bar) lv_bar_set_value(s_boot_bar, 100, LV_ANIM_ON);
        if (s_boot_logo) lv_obj_set_style_text_color(s_boot_logo, lv_color_hex(0x00FFCC), 0);
        lvgl_port_unlock();
    }
    vTaskDelay(pdMS_TO_TICKS(300));  /* let 100% animation play */

    /* All subsystems ready — switch from boot logo to main UI */
    synthesizer_app_show_page(PAGE_MAIN);

    /* Run the mode-specific init that normally happens in
     * synthesizer_app_set_mode() — needed when the mode is restored from
     * NVS and no mode switch occurs.  Without this, the restored mode's
     * page/UI is never shown until the user manually switches modes. */
    if (b_ready && s_current_mode == SYNTH_MODE_BEAT_SAMPLER) {
        synthesizer_app_show_page(PAGE_BEAT_SAMPLER);
        beat_sampler_mode_enter();
        motor_comm_snap_to_zero(0x01);   /* M0 → detent 0 (cursor = C) */
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    switch (s_current_mode) {
    case SYNTH_MODE_FREE_PLAY:
        /* Free Play uses per-note CMD_NOTE_ON — suppress bitmask sender */
        piano_keyboard_set_bitmask_sender(NULL);
        /* Booted straight into Free Play (set_mode never ran) — show UI */
        freeplay_ui_enter();
        break;
    case SYNTH_MODE_CHORD:
        chord_mode_enter();
        /* Drive the M0 quality wheel onto detent 0 (MAJOR) — same
         * snap_on_enter behaviour as the set_mode() path. */
        if (b_ready) {
            motor_comm_snap_to_zero(0x01);
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
        break;
    case SYNTH_MODE_LOOPER:
        synthesizer_app_show_page(PAGE_LOOPER);
        sequencer_page_refresh();
        piano_keyboard_set_bitmask_sender(NULL);
        looper_mode_enter();
        break;
    case SYNTH_MODE_SEQUENCER:
        synthesizer_app_show_page(PAGE_SEQUENCER);
        piano_keyboard_set_bitmask_sender(NULL);
        seq_mode_enter();
        break;
    case SYNTH_MODE_DJ_MIXER:
        synthesizer_app_show_page(PAGE_DJ_MIXER);
        dj_mode_enter();
        break;
    case SYNTH_MODE_MIDI:
        synthesizer_app_show_page(PAGE_MIDI);
        /* The page is driven by the keys, so they must not also play notes:
         * drop the bitmask sender (Board C would otherwise sound them) and
         * route presses through kb_note_handler → midi_mode_handle_key. */
        piano_keyboard_set_bitmask_sender(NULL);
        midi_mode_enter();
        break;
    case SYNTH_MODE_SETTINGS:
        synthesizer_app_show_page(PAGE_SETTINGS);
        settings_refresh_ui();
        settings_mode_enter();
        piano_keyboard_set_bitmask_sender(NULL);
        synth_state_set_mute(&s_synth_state, true);
        led_strip_all_off();
        break;
    default:
        break;
    }

    /* Motor roles must follow the restored mode as well — the set_mode()
     * path applies the table on every entry; mirror that here after the
     * mode-specific init so the motors land on the page's roles even if
     * the early apply_motor_table() above was skipped (Board B not yet
     * responding).  Looper's table (M0=4, M1=16) matches the cascade
     * config, so this is safe for every mode. */
    if (b_ready) {
        apply_motor_table(s_current_mode);
        ESP_LOGI(TAG, "Boot: applied motor table for mode %s",
                 synthesizer_app_mode_name(s_current_mode));
    }

    /* Enable LED strip now that init is complete */
    led_strip_set_boot_done();
    led_refresh();

    /* Apply persisted audio settings to Board C: hardware output stages at
     * full scale, per-mode volumes as independent AMY source gains. */
    if (c_ready) {
        if (mode_has_volume(s_current_mode)) {
            s_synth_state.speaker_vol = s_synth_state.mode_spk_vol[s_current_mode];
            s_synth_state.hp_vol      = s_synth_state.mode_hp_vol[s_current_mode];
            s_synth_state.usb_vol     = s_synth_state.mode_usb_vol[s_current_mode];
        }
        ESP_LOGI(TAG, "Applying boot audio: HW=100%% %s source SPK=%u%% HP=%u%% USB=%u%% MIC=%u%%",
                 synthesizer_app_mode_name(s_synth_vol_mode),
                 s_synth_state.speaker_vol, s_synth_state.hp_vol,
                 s_synth_state.usb_vol, s_synth_state.mic_vol);
        sound_comm_set_usb_audio(s_synth_state.usb_audio_enabled);
        board_c_audio_provision();
    }

    ESP_LOGI(TAG, "========================================");
    ESP_LOGI(TAG, "  Synthesizer app initialised OK");
    ESP_LOGI(TAG, "========================================");

    atomic_store_explicit(&s_app_init_complete, true, memory_order_release);

    return ESP_OK;
}

/* ═══════════════════════════════════════════════
 *  UART Packet Loss Test
 * ═══════════════════════════════════════════════ */

void uart_test_run(void)
{
    ESP_LOGI("UART_TEST", "Waiting 5s for boards to boot...");
    vTaskDelay(pdMS_TO_TICKS(5000));

    ESP_LOGI("UART_TEST", "Stress test: max rate PINGs (no delay)...");

    uint32_t sent_b = 0, recv_b = 0;
    uint32_t sent_c = 0, recv_c = 0;
    int64_t last_report_us = esp_timer_get_time();

    for (;;) {
        motor_comm_ping(); sent_b++;
        sound_comm_ping(); sent_c++;

        if (motor_comm_is_alive()) recv_b++;
        if (sound_comm_is_alive()) recv_c++;

        /* Only check stats every 2000 iterations to avoid overhead */
        if ((sent_b % 2000) == 0) {
            int64_t now = esp_timer_get_time();
            if ((now - last_report_us) >= 2000000) {
                last_report_us = now;
                ESP_LOGI("UART_TEST", "B: s=%lu r=%lu loss=%.1f%% | C: s=%lu r=%lu loss=%.1f%%",
                         (unsigned long)sent_b, (unsigned long)recv_b,
                         sent_b ? 100.0f*(float)(sent_b-recv_b)/(float)sent_b : 0.0f,
                         (unsigned long)sent_c, (unsigned long)recv_c,
                         sent_c ? 100.0f*(float)(sent_c-recv_c)/(float)sent_c : 0.0f);
            }
        }
    }
}

/* ── ESP-IDF entry point ────────────────────────── */
/* Log output goes to the USB-Serial-JTAG secondary console.  In its default
 * (ROM) mode a write busy-waits until the host drains the TX FIFO, so a single
 * ESP_LOGI with no reader attached blocks the calling task forever — closing a
 * serial monitor while the unit is logging wedges its console until the board
 * is power-cycled.
 *
 * The interrupt-driven driver writes into a ring buffer instead and gives up
 * after ~50 ms, dropping output rather than blocking.  Install it as early as
 * possible, and stay on the ROM path if it cannot be installed so the console
 * keeps working either way. */
static void console_tx_make_non_blocking(void)
{
    usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    if (usb_serial_jtag_driver_install(&cfg) == ESP_OK) {
        usb_serial_jtag_vfs_use_driver();
        ESP_LOGI(TAG, "console: USB-Serial-JTAG driver TX (bounded, drops)");
    } else {
        ESP_LOGW(TAG, "console: driver install failed — ROM TX path, a closed "
                 "monitor can stall logging");
    }
}

void app_main(void) {
    console_tx_make_non_blocking();
    /* Copy logs to the Power In debug console while USB MIDI runs. */
    power_in_midi_log_hook_init();
    ESP_LOGI(TAG, "Starting Synthesizer Application...");
    esp_err_t ret = synthesizer_app_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Init failed: %s", esp_err_to_name(ret));
        return;
    }
    /* lvgl_port_init() runs LVGL in its own task — main task returns to idle. */
}