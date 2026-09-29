/*
 * ui_mic.c — USB mic recorder page (Beat & Sampler · FX loader AUX3)
 *
 * Matches the Figma mock (node 6:76) in the shared 428×142 layout:
 *   - teal "USB MIC -> #NNN" title, red dot + RECORDING state (right)
 *   - big MM:SS timer + "/ 0:30 max", take file name (right)
 *   - 24-segment meter: teal = live level, amber = peak-hold
 *   - input hint, assign hint, editor hint, centered action row
 *
 * Pure view — all state lives in mode_beat_sampler.c.
 */
#include "ui_mic.h"
#include "esp_lvgl_port.h"
#include <stdio.h>
#include <string.h>

#define C_BG         0x0A0A0E
#define C_ACCENT     0x00FFCC
#define C_AMBER      0xFFB300
#define C_RED        0xE53935
#define C_TEXT_IDLE  0x7A7F8C
#define C_TEXT_DIM   0x42506A
#define C_BAR_OFF    0x1A1E26

#define MIC_BARS     24

static lv_obj_t *s_title   = NULL;
static lv_obj_t *s_dot     = NULL;
static lv_obj_t *s_state   = NULL;
static lv_obj_t *s_timer   = NULL;
static lv_obj_t *s_max     = NULL;
static lv_obj_t *s_fname   = NULL;
static lv_obj_t *s_meter   = NULL;   /* ONE object — 24 segments are drawn */
static lv_obj_t *s_input   = NULL;
static lv_obj_t *s_line2   = NULL;
static lv_obj_t *s_line3   = NULL;
static lv_obj_t *s_actions = NULL;

static uint16_t s_slot = 0;
static uint8_t  s_last_level = 0xFF;
static uint8_t  s_last_peak  = 0xFF;
static uint8_t  s_disp_level = 0;    /* segments lit (teal) */
static uint8_t  s_disp_peak  = 0;    /* peak-hold segments (amber) */
static uint8_t  s_vol = 50;          /* mic input gain shown (M1 knob) */
static uint8_t  s_ui_state = 0;      /* last state byte for text refresh */

static void mic_input_refresh(void);

static lv_obj_t *mic_label(lv_obj_t *parent, const char *txt, uint32_t color,
                           const lv_font_t *font)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, txt);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_style_text_font(l, font, 0);
    return l;
}

/* The 24 meter segments are drawn from ONE object (a per-segment object
 * set exhausted LVGL's internal pool once already — see the trim page). */
static void meter_draw_cb(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_obj_t *obj = lv_event_get_target(e);
    lv_area_t oc;
    lv_obj_get_coords(obj, &oc);
    lv_draw_rect_dsc_t dsc;
    lv_draw_rect_dsc_init(&dsc);
    dsc.radius = 2;
    dsc.border_width = 0;
    dsc.bg_opa = LV_OPA_COVER;
    for (int i = 0; i < MIC_BARS; i++) {
        dsc.bg_color = lv_color_hex((i < s_disp_level) ? C_ACCENT
                        : (i < s_disp_peak) ? C_AMBER : C_BAR_OFF);
        lv_area_t a;
        a.x1 = oc.x1 + i * 16;
        a.y1 = oc.y1;
        a.x2 = a.x1 + 13;
        a.y2 = a.y1 + 15;
        lv_draw_rect(layer, &dsc, &a);
    }
}

void mic_page_create(lv_obj_t *parent)
{
    lv_obj_set_style_bg_color(parent, lv_color_hex(C_BG), 0);

    s_title = mic_label(parent, "USB MIC -> #---", C_ACCENT,
                        &lv_font_montserrat_14);
    lv_obj_set_pos(s_title, 5, -3);

    s_dot = lv_obj_create(parent);
    lv_obj_set_size(s_dot, 8, 8);
    lv_obj_set_pos(s_dot, 300, 2);
    lv_obj_set_style_radius(s_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_dot, lv_color_hex(C_RED), 0);
    lv_obj_set_style_bg_opa(s_dot, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_dot, 0, 0);
    lv_obj_add_flag(s_dot, LV_OBJ_FLAG_HIDDEN);

    s_state = mic_label(parent, "READY", C_TEXT_IDLE,
                        &lv_font_montserrat_12);
    lv_obj_set_pos(s_state, 314, -1);
    lv_obj_set_width(s_state, 112);
    lv_obj_set_height(s_state, 15);
    lv_label_set_long_mode(s_state, LV_LABEL_LONG_DOT);

    s_timer = mic_label(parent, "0:00", 0xFFFFFF, &lv_font_montserrat_22);
    lv_obj_set_pos(s_timer, 5, 13);

    s_max = mic_label(parent, "/ 0:30 max", C_TEXT_IDLE,
                      &lv_font_montserrat_12);
    lv_obj_set_pos(s_max, 74, 23);

    s_fname = mic_label(parent, "", C_TEXT_DIM, &lv_font_montserrat_12);
    lv_obj_set_pos(s_fname, 190, 26);
    lv_obj_set_width(s_fname, 234);
    lv_obj_set_height(s_fname, 15);
    lv_label_set_long_mode(s_fname, LV_LABEL_LONG_DOT);

    s_meter = lv_obj_create(parent);
    lv_obj_set_size(s_meter, MIC_BARS * 16 - 2, 16);
    lv_obj_set_pos(s_meter, 10, 56);
    lv_obj_set_style_bg_opa(s_meter, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_meter, 0, 0);
    lv_obj_set_style_pad_all(s_meter, 0, 0);
    lv_obj_clear_flag(s_meter, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_meter, meter_draw_cb, LV_EVENT_DRAW_MAIN, NULL);

    s_input = mic_label(parent, "INPUT USB MIC - 48 kHz - MONO", C_TEXT_IDLE,
                        &lv_font_montserrat_12);
    lv_obj_set_pos(s_input, 10, 86);

    s_line2 = mic_label(parent, "SAVES THE WAV TO SD, THEN ASSIGNS IT "
                                "TO SLOT #---", C_TEXT_IDLE,
                        &lv_font_montserrat_12);
    lv_obj_set_pos(s_line2, 10, 101);

    s_line3 = mic_label(parent, "TAKE OPENS IN THE SAMPLE EDITOR - "
                                "TRIM - RE-EDIT ANYTIME",
                        C_TEXT_DIM, &lv_font_montserrat_12);
    lv_obj_set_pos(s_line3, 10, 113);

    s_actions = mic_label(parent, "", C_TEXT_IDLE, &lv_font_montserrat_12);
    lv_obj_set_pos(s_actions, 6, 126);
    lv_obj_set_width(s_actions, 416);
    lv_obj_set_height(s_actions, 15);
    lv_obj_set_style_text_align(s_actions, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_actions, LV_LABEL_LONG_DOT);
}

void mic_page_show(uint16_t slot)
{
    if (!s_title || !lvgl_port_lock(0)) return;
    s_slot = slot;
    s_last_level = 0xFF;
    s_last_peak = 0xFF;
    char buf[64];
    snprintf(buf, sizeof(buf), "USB MIC -> #%u", (unsigned)slot);
    lv_label_set_text(s_title, buf);
    snprintf(buf, sizeof(buf),
             "SAVES THE WAV TO SD, THEN ASSIGNS IT TO SLOT #%u",
             (unsigned)slot);
    lv_label_set_text(s_line2, buf);
    lv_label_set_text(s_fname, "");
    lv_label_set_text(s_timer, "0:00");
    s_ui_state = 0;
    mic_input_refresh();
    lvgl_port_unlock();
}

void mic_page_update(uint8_t state, uint8_t level, uint8_t peak,
                     uint16_t secs, const char *name, uint16_t slot)
{
    if (!s_title || !lvgl_port_lock(0)) return;

    if (slot != s_slot) {
        s_slot = slot;
        char buf[64];
        snprintf(buf, sizeof(buf), "USB MIC -> #%u", (unsigned)slot);
        lv_label_set_text(s_title, buf);
        snprintf(buf, sizeof(buf),
                 "SAVES THE WAV TO SD, THEN ASSIGNS IT TO SLOT #%u",
                 (unsigned)slot);
        lv_label_set_text(s_line2, buf);
    }

    /* state text + dot + input hint + action row */
    const char *st_txt = "READY";
    uint32_t st_color = C_ACCENT;
    bool dot = false;
    const char *act = "AUX1 = START REC - AUX2 = BACK";
    bool show_name = (name && name[0]);

    switch (state) {
    case 1:  /* MIC_ST_REC */
        st_txt = "RECORDING";
        st_color = C_RED;
        dot = true;
        act = "AUX1 = STOP & SAVE - AUX2 = CANCEL";
        break;
    case 2:  /* MIC_ST_NO_MIC */
        st_txt = "NO MIC";
        st_color = C_AMBER;
        act = "AUX1 = RETRY - AUX2 = BACK";
        break;
    case 3:  /* MIC_ST_SAVED */
        st_txt = "SAVED";
        st_color = C_ACCENT;
        act = "SAVED - OPENING SAMPLE EDITOR...";
        break;
    case 4:  /* MIC_ST_ERROR */
        st_txt = "ERROR";
        st_color = C_RED;
        act = "RECORD ERROR - AUX1 = RETRY - AUX2 = BACK";
        break;
    case 5:  /* MIC_ST_SAVING */
        st_txt = "SAVING";
        st_color = C_AMBER;
        act = "SAVING TAKE...";
        break;
    default: /* MIC_ST_IDLE */
        break;
    }

    lv_label_set_text(s_state, st_txt);
    lv_obj_set_style_text_color(s_state, lv_color_hex(st_color), 0);
    if (dot) lv_obj_remove_flag(s_dot, LV_OBJ_FLAG_HIDDEN);
    else     lv_obj_add_flag(s_dot, LV_OBJ_FLAG_HIDDEN);

    s_ui_state = state;
    mic_input_refresh();

    lv_label_set_text(s_actions, act);
    lv_obj_set_style_text_color(s_actions,
        lv_color_hex((state == 1 || state == 4) ? C_RED :
                     (state == 5 ? C_AMBER : C_TEXT_IDLE)), 0);

    /* timer + take name */
    char tbuf[16];
    uint32_t shown = secs > 99 ? 99 : secs;
    snprintf(tbuf, sizeof(tbuf), "%u:%02u",
             (unsigned)(shown / 60), (unsigned)(shown % 60));
    lv_label_set_text(s_timer, tbuf);
    if (show_name) {
        char nbuf[40];
        snprintf(nbuf, sizeof(nbuf), "SD:/%s", name);
        lv_label_set_text(s_fname, nbuf);
    } else {
        lv_label_set_text(s_fname, "");
    }

    /* meter: teal up to level, amber up to peak-hold, dark beyond */
    if (level != s_last_level || peak != s_last_peak) {
        s_last_level = level;
        s_last_peak = peak;
        uint8_t lit = (uint8_t)((level * MIC_BARS) / 100);
        uint8_t plit = (uint8_t)((peak * MIC_BARS) / 100);
        if (lit > MIC_BARS) lit = MIC_BARS;
        if (plit > MIC_BARS) plit = MIC_BARS;
        if (plit < lit) plit = lit;
        s_disp_level = lit;
        s_disp_peak = plit;
        lv_obj_invalidate(s_meter);
    }

    lvgl_port_unlock();
}

static void mic_input_refresh(void)
{
    char buf[96];
    snprintf(buf, sizeof(buf), "%s - IN VOL %u%%",
             s_ui_state == 2 ? "NO USB MIC - PLUG A 48 kHz MONO MIC"
                             : "INPUT USB MIC - 48 kHz - MONO",
             (unsigned)s_vol);
    lv_label_set_text(s_input, buf);
    lv_obj_set_style_text_color(s_input,
        lv_color_hex(s_ui_state == 2 ? C_AMBER : C_TEXT_IDLE), 0);
}

void mic_page_set_volume(uint8_t vol)
{
    if (vol > 100) vol = 100;
    s_vol = vol;
    if (!s_input || !lvgl_port_lock(0)) return;
    mic_input_refresh();
    lvgl_port_unlock();
}
