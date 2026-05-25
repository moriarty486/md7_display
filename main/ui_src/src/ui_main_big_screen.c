#include "ui_main_big_screen.h"
#include "assets.h"
#include "ui_defs.h"
#include "ui_style.h"
#include <stdio.h>

// ------------------------------
// SCREEN STRUCT (file-static)
// ------------------------------
static struct {
    lv_obj_t *lv_screen;
    struct {
        lv_obj_t   *lv_obj;
        ui_style_t  style;
        struct {
            lv_obj_t   *lv_obj;
            ui_style_t  style;
            struct {
                lv_obj_t   *lv_obj;
                ui_style_t  style;
                int32_t value;
                int32_t min;
                int32_t max;
            } header_bar;
            struct {
                lv_obj_t   *lv_obj;
                ui_style_t  style;
                struct {
                    lv_obj_t   *lv_obj;
                    ui_style_t  style;
                    struct {
                        lv_obj_t   *lv_obj;
                        ui_style_t  style;
                        struct {
                            lv_obj_t   *lv_obj;
                            ui_style_t  style;
                            char        text[UI_MAX_STRING_LENGTH];
                        } osc_text;
                    } osc_label;
                    struct {
                        lv_obj_t   *lv_obj;
                        ui_style_t  style;
                        struct {
                            lv_obj_t   *lv_obj;
                            ui_style_t  style;
                            const lv_image_dsc_t *src;
                        } wave_icon;
                    } wave_panel;
                    struct {
                        lv_obj_t   *lv_obj;
                        ui_style_t  style;
                        struct {
                            lv_obj_t   *lv_obj;
                            ui_style_t  style;
                            struct {
                                lv_obj_t   *lv_obj;
                                ui_style_t  style;
                                char        text[UI_MAX_STRING_LENGTH];
                            } sin_button_text;
                        } sin_button;
                        struct {
                            lv_obj_t   *lv_obj;
                            ui_style_t  style;
                            struct {
                                lv_obj_t   *lv_obj;
                                ui_style_t  style;
                                char        text[UI_MAX_STRING_LENGTH];
                            } saw_button_text;
                        } saw_button;
                        struct {
                            lv_obj_t   *lv_obj;
                            ui_style_t  style;
                            struct {
                                lv_obj_t   *lv_obj;
                                ui_style_t  style;
                                char        text[UI_MAX_STRING_LENGTH];
                            } sqr_button_text;
                        } sqr_button;
                        struct {
                            lv_obj_t   *lv_obj;
                            ui_style_t  style;
                            struct {
                                lv_obj_t   *lv_obj;
                                ui_style_t  style;
                                char        text[UI_MAX_STRING_LENGTH];
                            } tri_button_text;
                        } tri_button;
                    } waveform_buttons;
                } osc_section;
                struct {
                    lv_obj_t   *lv_obj;
                    ui_style_t  style;
                    struct {
                        lv_obj_t   *lv_obj;
                        ui_style_t  style;
                        struct {
                            lv_obj_t   *lv_obj;
                            ui_style_t  style;
                            char        text[UI_MAX_STRING_LENGTH];
                        } filter_text;
                    } filter_label;
                    struct {
                        lv_obj_t   *lv_obj;
                        ui_style_t  style;
                        struct {
                            lv_obj_t   *lv_obj;
                            ui_style_t  style;
                            struct {
                                lv_obj_t   *lv_obj;
                                ui_style_t  style;
                                const lv_image_dsc_t *src;
                            } cutoff_icon;
                            struct {
                                lv_obj_t   *lv_obj;
                                ui_style_t  style;
                                struct {
                                    lv_obj_t   *lv_obj;
                                    ui_style_t  style;
                                    char        text[UI_MAX_STRING_LENGTH];
                                } cutoff_text;
                            } cutoff_label;
                        } cutoff_knob;
                        struct {
                            lv_obj_t   *lv_obj;
                            ui_style_t  style;
                            struct {
                                lv_obj_t   *lv_obj;
                                ui_style_t  style;
                                const lv_image_dsc_t *src;
                            } reso_icon;
                            struct {
                                lv_obj_t   *lv_obj;
                                ui_style_t  style;
                                struct {
                                    lv_obj_t   *lv_obj;
                                    ui_style_t  style;
                                    char        text[UI_MAX_STRING_LENGTH];
                                } reso_text;
                            } reso_label;
                        } reso_knob;
                    } filter_knobs_row;
                    struct {
                        lv_obj_t   *lv_obj;
                        ui_style_t  style;
                        struct {
                            lv_obj_t   *lv_obj;
                            ui_style_t  style;
                            struct {
                                lv_obj_t   *lv_obj;
                                ui_style_t  style;
                                char        text[UI_MAX_STRING_LENGTH];
                            } cutoff_value;
                        } cutoff_val_label;
                        struct {
                            lv_obj_t   *lv_obj;
                            ui_style_t  style;
                            struct {
                                lv_obj_t   *lv_obj;
                                ui_style_t  style;
                                char        text[UI_MAX_STRING_LENGTH];
                            } reso_value;
                        } reso_val_label;
                    } filter_values_row;
                } filter_section;
                struct {
                    lv_obj_t   *lv_obj;
                    ui_style_t  style;
                    struct {
                        lv_obj_t   *lv_obj;
                        ui_style_t  style;
                        struct {
                            lv_obj_t   *lv_obj;
                            ui_style_t  style;
                            char        text[UI_MAX_STRING_LENGTH];
                        } output_text;
                    } output_label;
                    struct {
                        lv_obj_t   *lv_obj;
                        ui_style_t  style;
                        struct {
                            lv_obj_t   *lv_obj;
                            ui_style_t  style;
                            struct {
                                lv_obj_t   *lv_obj;
                                ui_style_t  style;
                                const lv_image_dsc_t *src;
                            } volume_icon;
                            struct {
                                lv_obj_t   *lv_obj;
                                ui_style_t  style;
                                struct {
                                    lv_obj_t   *lv_obj;
                                    ui_style_t  style;
                                    char        text[UI_MAX_STRING_LENGTH];
                                } volume_text;
                            } volume_label;
                        } volume_knob;
                        struct {
                            lv_obj_t   *lv_obj;
                            ui_style_t  style;
                        } divider_lines;
                        struct {
                            lv_obj_t   *lv_obj;
                            ui_style_t  style;
                            struct {
                                lv_obj_t   *lv_obj;
                                ui_style_t  style;
                                struct {
                                    lv_obj_t   *lv_obj;
                                    ui_style_t  style;
                                    char        text[UI_MAX_STRING_LENGTH];
                                } bpm_value;
                            } bpm_val_label;
                            struct {
                                lv_obj_t   *lv_obj;
                                ui_style_t  style;
                                struct {
                                    lv_obj_t   *lv_obj;
                                    ui_style_t  style;
                                    char        text[UI_MAX_STRING_LENGTH];
                                } bpm_text;
                            } bpm_label;
                        } bpm_box;
                    } output_content_row;
                } output_section;
            } body_area;
        } main_container;
    } app;
} s_main_big_screen = {
    .app = {
        .style = {
            .box = { .has_bg = true, .bg = 0x0A0A0E, .has_bg_opa = true, .bg_opa = 255, .has_border_width = true, .border_width = 1 }
        },
        .main_container = {
            .style = {
                .box = { .has_bg = true, .bg = 0x111116, .has_bg_opa = true, .bg_opa = 255, .has_border_color = true, .border_color = 0x222230, .has_border_width = true, .border_width = 2, .has_radius = true, .radius = 6 }
            },
            .header_bar = {
                .style = {
                    .box = { .has_bg = true, .bg = 0x0C0C12, .has_bg_opa = true, .bg_opa = 255, .has_border_color = true, .border_color = 0x222230, .has_border_width = true, .border_width = 1 }
                },
                .value = 0,
                .min   = 0,
                .max   = 100,
            },
            .body_area = {
                .style = {
                    .box = { .has_border_width = true, .border_width = 1 }
                },
                .osc_section = {
                    .style = {
                        .box = { .has_border_color = true, .border_color = 0x1E1E2A, .has_border_width = true, .border_width = 1 }
                    },
                    .osc_label = {
                        .style = {
                            .box = { .has_border_width = true, .border_width = 1 }
                        },
                        .osc_text = {
                            .style = {
                                .text = { .has_color = true, .color = 0x9090A8, .has_size = true, .size = 8 }
                            },
                            .text = "OSCILLATOR",
                        },
                    },
                    .wave_panel = {
                        .style = {
                            .box = { .has_bg = true, .bg = 0x080810, .has_bg_opa = true, .bg_opa = 255, .has_border_color = true, .border_color = 0x1E1E2A, .has_border_width = true, .border_width = 1, .has_radius = true, .radius = 4 }
                        },
                        .wave_icon = {
                            .style = {
                                .box = { .has_border_width = true, .border_width = 1 }
                            },
                        },
                    },
                    .waveform_buttons = {
                        .style = {
                            .box = { .has_border_width = true, .border_width = 1 }
                        },
                        .sin_button = {
                            .style = {
                                .box = { .has_bg = true, .bg = 0x0E0E18, .has_bg_opa = true, .bg_opa = 255, .has_border_color = true, .border_color = 0x222230, .has_border_width = true, .border_width = 1, .has_radius = true, .radius = 3 }
                            },
                            .sin_button_text = {
                                .style = {
                                    .text = { .has_color = true, .color = 0x9494A8, .has_size = true, .size = 8 }
                                },
                                .text = "SIN",
                            },
                        },
                        .saw_button = {
                            .style = {
                                .box = { .has_bg = true, .bg = 0x00E5A0, .has_bg_opa = true, .bg_opa = 255, .has_border_color = true, .border_color = 0x00E5A0, .has_border_width = true, .border_width = 1, .has_radius = true, .radius = 3 }
                            },
                            .saw_button_text = {
                                .style = {
                                    .text = { .has_color = true, .color = 0xFFFFFF, .has_size = true, .size = 8 }
                                },
                                .text = "SAW",
                            },
                        },
                        .sqr_button = {
                            .style = {
                                .box = { .has_bg = true, .bg = 0x0E0E18, .has_bg_opa = true, .bg_opa = 255, .has_border_color = true, .border_color = 0x222230, .has_border_width = true, .border_width = 1, .has_radius = true, .radius = 3 }
                            },
                            .sqr_button_text = {
                                .style = {
                                    .text = { .has_color = true, .color = 0x9494A8, .has_size = true, .size = 8 }
                                },
                                .text = "SQR",
                            },
                        },
                        .tri_button = {
                            .style = {
                                .box = { .has_bg = true, .bg = 0x0E0E18, .has_bg_opa = true, .bg_opa = 255, .has_border_color = true, .border_color = 0x222230, .has_border_width = true, .border_width = 1, .has_radius = true, .radius = 3 }
                            },
                            .tri_button_text = {
                                .style = {
                                    .text = { .has_color = true, .color = 0x9494A8, .has_size = true, .size = 8 }
                                },
                                .text = "TRI",
                            },
                        },
                    },
                },
                .filter_section = {
                    .style = {
                        .box = { .has_border_color = true, .border_color = 0x1E1E2A, .has_border_width = true, .border_width = 1 }
                    },
                    .filter_label = {
                        .style = {
                            .box = { .has_border_width = true, .border_width = 1 }
                        },
                        .filter_text = {
                            .style = {
                                .text = { .has_color = true, .color = 0x9090A8, .has_size = true, .size = 8 }
                            },
                            .text = "FILTER",
                        },
                    },
                    .filter_knobs_row = {
                        .style = {
                            .box = { .has_border_width = true, .border_width = 1 }
                        },
                        .cutoff_knob = {
                            .style = {
                                .box = { .has_border_width = true, .border_width = 1 }
                            },
                            .cutoff_icon = {
                                .style = {
                                    .box = { .has_border_width = true, .border_width = 1 }
                                },
                            },
                            .cutoff_label = {
                                .style = {
                                    .box = { .has_border_width = true, .border_width = 1 }
                                },
                                .cutoff_text = {
                                    .style = {
                                        .text = { .has_color = true, .color = 0xB0B0C8, .has_size = true, .size = 10 }
                                    },
                                    .text = "CUTOFF",
                                },
                            },
                        },
                        .reso_knob = {
                            .style = {
                                .box = { .has_border_width = true, .border_width = 1 }
                            },
                            .reso_icon = {
                                .style = {
                                    .box = { .has_border_width = true, .border_width = 1 }
                                },
                            },
                            .reso_label = {
                                .style = {
                                    .box = { .has_border_width = true, .border_width = 1 }
                                },
                                .reso_text = {
                                    .style = {
                                        .text = { .has_color = true, .color = 0xB0B0C8, .has_size = true, .size = 10 }
                                    },
                                    .text = "RESO",
                                },
                            },
                        },
                    },
                    .filter_values_row = {
                        .style = {
                            .box = { .has_border_width = true, .border_width = 1 }
                        },
                        .cutoff_val_label = {
                            .style = {
                                .box = { .has_border_width = true, .border_width = 1 }
                            },
                            .cutoff_value = {
                                .style = {
                                    .text = { .has_color = true, .color = 0xFF6B35, .has_size = true, .size = 10 }
                                },
                                .text = "CUT 70",
                            },
                        },
                        .reso_val_label = {
                            .style = {
                                .box = { .has_border_width = true, .border_width = 1 }
                            },
                            .reso_value = {
                                .style = {
                                    .text = { .has_color = true, .color = 0xFF6B35, .has_size = true, .size = 10 }
                                },
                                .text = "RES 30",
                            },
                        },
                    },
                },
                .output_section = {
                    .style = {
                        .box = { .has_border_width = true, .border_width = 1 }
                    },
                    .output_label = {
                        .style = {
                            .box = { .has_border_width = true, .border_width = 1 }
                        },
                        .output_text = {
                            .style = {
                                .text = { .has_color = true, .color = 0x9090A8, .has_size = true, .size = 8 }
                            },
                            .text = "OUTPUT",
                        },
                    },
                    .output_content_row = {
                        .style = {
                            .box = { .has_border_width = true, .border_width = 1 }
                        },
                        .volume_knob = {
                            .style = {
                                .box = { .has_border_width = true, .border_width = 1 }
                            },
                            .volume_icon = {
                                .style = {
                                    .box = { .has_border_width = true, .border_width = 1 }
                                },
                            },
                            .volume_label = {
                                .style = {
                                    .box = { .has_border_width = true, .border_width = 1 }
                                },
                                .volume_text = {
                                    .style = {
                                        .text = { .has_color = true, .color = 0xB0B0C8, .has_size = true, .size = 10 }
                                    },
                                    .text = "VOLUME",
                                },
                            },
                        },
                        .divider_lines = {
                            .style = {
                                .box = { .has_border_width = true, .border_width = 1 }
                            },
                        },
                        .bpm_box = {
                            .style = {
                                .box = { .has_bg = true, .bg = 0x080810, .has_bg_opa = true, .bg_opa = 255, .has_border_color = true, .border_color = 0x1E1E2A, .has_border_width = true, .border_width = 1, .has_radius = true, .radius = 4 }
                            },
                            .bpm_val_label = {
                                .style = {
                                    .box = { .has_border_width = true, .border_width = 1 }
                                },
                                .bpm_value = {
                                    .style = {
                                        .text = { .has_color = true, .color = 0x00CFFF, .has_size = true, .size = 22 }
                                    },
                                    .text = "BPM 128",
                                },
                            },
                            .bpm_label = {
                                .style = {
                                    .box = { .has_border_width = true, .border_width = 1 }
                                },
                                .bpm_text = {
                                    .style = {
                                        .text = { .has_color = true, .color = 0x9090A8, .has_size = true, .size = 8 }
                                    },
                                    .text = "BPM",
                                },
                            },
                        },
                    },
                },
            },
        },
    },
};

// ------------------------------
// BAR ANIMATION HELPER
// ------------------------------
static void _bar_anim_exec_cb(void *obj, int32_t v)
{
    lv_bar_set_value((lv_obj_t *)obj, v, LV_ANIM_OFF);
}

// ------------------------------
// EVENT CALLBACKS
// Implement these in your application .c file.
// Linker will report undefined reference if not implemented.
// ------------------------------


// ------------------------------
// SETTERS
// ------------------------------
void ui_main_big_screen_app_main_container_header_bar_set_value(int value, uint32_t duration_ms)
{
    if (!s_main_big_screen.app.main_container.header_bar.lv_obj) return;
    if (duration_ms == 0) {
        lv_bar_set_value(s_main_big_screen.app.main_container.header_bar.lv_obj, value, LV_ANIM_OFF);
        return;
    }
    lv_anim_t _a;
    lv_anim_init(&_a);
    lv_anim_set_var(&_a, s_main_big_screen.app.main_container.header_bar.lv_obj);
    lv_anim_set_exec_cb(&_a, _bar_anim_exec_cb);
    lv_anim_set_values(&_a, lv_bar_get_value(s_main_big_screen.app.main_container.header_bar.lv_obj), value);
    lv_anim_set_time(&_a, duration_ms);
    lv_anim_start(&_a);
}

void ui_main_big_screen_osc_section_osc_label_osc_text_set_text(const char *text)
{
    if (s_main_big_screen.app.main_container.body_area.osc_section.osc_label.osc_text.lv_obj)
        lv_label_set_text(s_main_big_screen.app.main_container.body_area.osc_section.osc_label.osc_text.lv_obj, text);
}

void ui_main_big_screen_osc_section_wave_panel_wave_icon_display(void)
{
    if (!s_main_big_screen.app.main_container.body_area.osc_section.wave_panel.wave_icon.lv_obj) return;
    s_main_big_screen.app.main_container.body_area.osc_section.wave_panel.wave_icon.src = &wave_icon;
    lv_image_set_src(s_main_big_screen.app.main_container.body_area.osc_section.wave_panel.wave_icon.lv_obj, s_main_big_screen.app.main_container.body_area.osc_section.wave_panel.wave_icon.src);
}

void ui_main_big_screen_filter_section_filter_label_filter_text_set_text(const char *text)
{
    if (s_main_big_screen.app.main_container.body_area.filter_section.filter_label.filter_text.lv_obj)
        lv_label_set_text(s_main_big_screen.app.main_container.body_area.filter_section.filter_label.filter_text.lv_obj, text);
}

void ui_main_big_screen_output_section_output_label_output_text_set_text(const char *text)
{
    if (s_main_big_screen.app.main_container.body_area.output_section.output_label.output_text.lv_obj)
        lv_label_set_text(s_main_big_screen.app.main_container.body_area.output_section.output_label.output_text.lv_obj, text);
}

void ui_main_big_screen_waveform_buttons_sin_button_sin_button_text_set_text(const char *text)
{
    if (s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sin_button.sin_button_text.lv_obj)
        lv_label_set_text(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sin_button.sin_button_text.lv_obj, text);
}

void ui_main_big_screen_waveform_buttons_saw_button_saw_button_text_set_text(const char *text)
{
    if (s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.saw_button.saw_button_text.lv_obj)
        lv_label_set_text(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.saw_button.saw_button_text.lv_obj, text);
}

void ui_main_big_screen_waveform_buttons_sqr_button_sqr_button_text_set_text(const char *text)
{
    if (s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sqr_button.sqr_button_text.lv_obj)
        lv_label_set_text(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sqr_button.sqr_button_text.lv_obj, text);
}

void ui_main_big_screen_waveform_buttons_tri_button_tri_button_text_set_text(const char *text)
{
    if (s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.tri_button.tri_button_text.lv_obj)
        lv_label_set_text(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.tri_button.tri_button_text.lv_obj, text);
}

void ui_main_big_screen_filter_knobs_row_cutoff_knob_cutoff_icon_display(void)
{
    if (!s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.cutoff_icon.lv_obj) return;
    s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.cutoff_icon.src = &cutoff_icon;
    lv_image_set_src(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.cutoff_icon.lv_obj, s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.cutoff_icon.src);
}

void ui_main_big_screen_filter_knobs_row_reso_knob_reso_icon_display(void)
{
    if (!s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.reso_icon.lv_obj) return;
    s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.reso_icon.src = &reso_icon;
    lv_image_set_src(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.reso_icon.lv_obj, s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.reso_icon.src);
}

void ui_main_big_screen_filter_values_row_cutoff_val_label_cutoff_value_set_text(const char *text)
{
    if (s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.cutoff_val_label.cutoff_value.lv_obj)
        lv_label_set_text(s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.cutoff_val_label.cutoff_value.lv_obj, text);
}

void ui_main_big_screen_filter_values_row_reso_val_label_reso_value_set_text(const char *text)
{
    if (s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.reso_val_label.reso_value.lv_obj)
        lv_label_set_text(s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.reso_val_label.reso_value.lv_obj, text);
}

void ui_main_big_screen_output_content_row_volume_knob_volume_icon_display(void)
{
    if (!s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.volume_icon.lv_obj) return;
    s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.volume_icon.src = &volume_icon;
    lv_image_set_src(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.volume_icon.lv_obj, s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.volume_icon.src);
}

void ui_main_big_screen_cutoff_knob_cutoff_label_cutoff_text_set_text(const char *text)
{
    if (s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.cutoff_label.cutoff_text.lv_obj)
        lv_label_set_text(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.cutoff_label.cutoff_text.lv_obj, text);
}

void ui_main_big_screen_reso_knob_reso_label_reso_text_set_text(const char *text)
{
    if (s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.reso_label.reso_text.lv_obj)
        lv_label_set_text(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.reso_label.reso_text.lv_obj, text);
}

void ui_main_big_screen_volume_knob_volume_label_volume_text_set_text(const char *text)
{
    if (s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.volume_label.volume_text.lv_obj)
        lv_label_set_text(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.volume_label.volume_text.lv_obj, text);
}

void ui_main_big_screen_bpm_box_bpm_val_label_bpm_value_set_text(const char *text)
{
    if (s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_val_label.bpm_value.lv_obj)
        lv_label_set_text(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_val_label.bpm_value.lv_obj, text);
}

void ui_main_big_screen_bpm_box_bpm_label_bpm_text_set_text(const char *text)
{
    if (s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_label.bpm_text.lv_obj)
        lv_label_set_text(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_label.bpm_text.lv_obj, text);
}

// ------------------------------
// SCREEN LOAD
// ------------------------------
void ui_main_big_screen_load(void)
{
    lv_scr_load(s_main_big_screen.lv_screen);
}

// ------------------------------
// SCREEN INIT
// ------------------------------
void ui_main_big_screen_init(void)
{
    s_main_big_screen.lv_screen = lv_obj_create(NULL);

    /* app (panel) */
    s_main_big_screen.app.lv_obj = lv_obj_create(s_main_big_screen.lv_screen);
    lv_obj_set_pos(s_main_big_screen.app.lv_obj, 0, 0);
    lv_obj_set_size(s_main_big_screen.app.lv_obj, 428, 142);
    lv_obj_clear_flag(s_main_big_screen.app.lv_obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(s_main_big_screen.app.lv_obj, LV_SCROLLBAR_MODE_OFF);
    ui_apply_style(s_main_big_screen.app.lv_obj, UI_CHILD_PANEL, &s_main_big_screen.app.style);

    /* main_container (panel) */
    s_main_big_screen.app.main_container.lv_obj = lv_obj_create(s_main_big_screen.app.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.lv_obj, 0, 0);
    lv_obj_set_size(s_main_big_screen.app.main_container.lv_obj, 428, 142);
    lv_obj_clear_flag(s_main_big_screen.app.main_container.lv_obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(s_main_big_screen.app.main_container.lv_obj, LV_SCROLLBAR_MODE_OFF);
    ui_apply_style(s_main_big_screen.app.main_container.lv_obj, UI_CHILD_PANEL, &s_main_big_screen.app.main_container.style);

    /* header_bar (bar) */
    s_main_big_screen.app.main_container.header_bar.lv_obj = lv_bar_create(s_main_big_screen.app.main_container.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.header_bar.lv_obj, 2, 2);
    lv_obj_set_size(s_main_big_screen.app.main_container.header_bar.lv_obj, 424, 17);
    lv_bar_set_range(s_main_big_screen.app.main_container.header_bar.lv_obj, s_main_big_screen.app.main_container.header_bar.min, s_main_big_screen.app.main_container.header_bar.max);
    lv_bar_set_value(s_main_big_screen.app.main_container.header_bar.lv_obj, s_main_big_screen.app.main_container.header_bar.value, LV_ANIM_OFF);
    ui_apply_style(s_main_big_screen.app.main_container.header_bar.lv_obj, UI_CHILD_BAR, &s_main_big_screen.app.main_container.header_bar.style);

    /* body_area (panel) */
    s_main_big_screen.app.main_container.body_area.lv_obj = lv_obj_create(s_main_big_screen.app.main_container.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.lv_obj, 2, 19);
    lv_obj_set_size(s_main_big_screen.app.main_container.body_area.lv_obj, 424, 124);
    lv_obj_clear_flag(s_main_big_screen.app.main_container.body_area.lv_obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(s_main_big_screen.app.main_container.body_area.lv_obj, LV_SCROLLBAR_MODE_OFF);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.lv_obj, UI_CHILD_PANEL, &s_main_big_screen.app.main_container.body_area.style);

    /* osc_section (panel) */
    s_main_big_screen.app.main_container.body_area.osc_section.lv_obj = lv_obj_create(s_main_big_screen.app.main_container.body_area.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.osc_section.lv_obj, 0, 0);
    lv_obj_set_size(s_main_big_screen.app.main_container.body_area.osc_section.lv_obj, 130, 124);
    lv_obj_clear_flag(s_main_big_screen.app.main_container.body_area.osc_section.lv_obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(s_main_big_screen.app.main_container.body_area.osc_section.lv_obj, LV_SCROLLBAR_MODE_OFF);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.osc_section.lv_obj, UI_CHILD_PANEL, &s_main_big_screen.app.main_container.body_area.osc_section.style);

    /* filter_section (panel) */
    s_main_big_screen.app.main_container.body_area.filter_section.lv_obj = lv_obj_create(s_main_big_screen.app.main_container.body_area.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.filter_section.lv_obj, 130, 0);
    lv_obj_set_size(s_main_big_screen.app.main_container.body_area.filter_section.lv_obj, 133, 124);
    lv_obj_clear_flag(s_main_big_screen.app.main_container.body_area.filter_section.lv_obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(s_main_big_screen.app.main_container.body_area.filter_section.lv_obj, LV_SCROLLBAR_MODE_OFF);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.filter_section.lv_obj, UI_CHILD_PANEL, &s_main_big_screen.app.main_container.body_area.filter_section.style);

    /* output_section (panel) */
    s_main_big_screen.app.main_container.body_area.output_section.lv_obj = lv_obj_create(s_main_big_screen.app.main_container.body_area.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.output_section.lv_obj, 263, 0);
    lv_obj_set_size(s_main_big_screen.app.main_container.body_area.output_section.lv_obj, 160, 124);
    lv_obj_clear_flag(s_main_big_screen.app.main_container.body_area.output_section.lv_obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(s_main_big_screen.app.main_container.body_area.output_section.lv_obj, LV_SCROLLBAR_MODE_OFF);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.output_section.lv_obj, UI_CHILD_PANEL, &s_main_big_screen.app.main_container.body_area.output_section.style);

    /* osc_label (panel) */
    s_main_big_screen.app.main_container.body_area.osc_section.osc_label.lv_obj = lv_obj_create(s_main_big_screen.app.main_container.body_area.osc_section.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.osc_section.osc_label.lv_obj, 10, 8);
    lv_obj_set_size(s_main_big_screen.app.main_container.body_area.osc_section.osc_label.lv_obj, 109, 13);
    lv_obj_clear_flag(s_main_big_screen.app.main_container.body_area.osc_section.osc_label.lv_obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(s_main_big_screen.app.main_container.body_area.osc_section.osc_label.lv_obj, LV_SCROLLBAR_MODE_OFF);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.osc_section.osc_label.lv_obj, UI_CHILD_PANEL, &s_main_big_screen.app.main_container.body_area.osc_section.osc_label.style);

    /* wave_panel (panel) */
    s_main_big_screen.app.main_container.body_area.osc_section.wave_panel.lv_obj = lv_obj_create(s_main_big_screen.app.main_container.body_area.osc_section.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.osc_section.wave_panel.lv_obj, 10, 27);
    lv_obj_set_size(s_main_big_screen.app.main_container.body_area.osc_section.wave_panel.lv_obj, 109, 63);
    lv_obj_clear_flag(s_main_big_screen.app.main_container.body_area.osc_section.wave_panel.lv_obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(s_main_big_screen.app.main_container.body_area.osc_section.wave_panel.lv_obj, LV_SCROLLBAR_MODE_OFF);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.osc_section.wave_panel.lv_obj, UI_CHILD_PANEL, &s_main_big_screen.app.main_container.body_area.osc_section.wave_panel.style);

    /* waveform_buttons (panel) */
    s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.lv_obj = lv_obj_create(s_main_big_screen.app.main_container.body_area.osc_section.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.lv_obj, 10, 96);
    lv_obj_set_size(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.lv_obj, 109, 20);
    lv_obj_clear_flag(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.lv_obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.lv_obj, LV_SCROLLBAR_MODE_OFF);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.lv_obj, UI_CHILD_PANEL, &s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.style);

    /* filter_label (panel) */
    s_main_big_screen.app.main_container.body_area.filter_section.filter_label.lv_obj = lv_obj_create(s_main_big_screen.app.main_container.body_area.filter_section.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.filter_section.filter_label.lv_obj, 12, 8);
    lv_obj_set_size(s_main_big_screen.app.main_container.body_area.filter_section.filter_label.lv_obj, 108, 13);
    lv_obj_clear_flag(s_main_big_screen.app.main_container.body_area.filter_section.filter_label.lv_obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(s_main_big_screen.app.main_container.body_area.filter_section.filter_label.lv_obj, LV_SCROLLBAR_MODE_OFF);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.filter_section.filter_label.lv_obj, UI_CHILD_PANEL, &s_main_big_screen.app.main_container.body_area.filter_section.filter_label.style);

    /* filter_knobs_row (panel) */
    s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.lv_obj = lv_obj_create(s_main_big_screen.app.main_container.body_area.filter_section.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.lv_obj, 12, 25);
    lv_obj_set_size(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.lv_obj, 108, 72);
    lv_obj_clear_flag(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.lv_obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.lv_obj, LV_SCROLLBAR_MODE_OFF);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.lv_obj, UI_CHILD_PANEL, &s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.style);

    /* filter_values_row (panel) */
    s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.lv_obj = lv_obj_create(s_main_big_screen.app.main_container.body_area.filter_section.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.lv_obj, 12, 101);
    lv_obj_set_size(s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.lv_obj, 108, 15);
    lv_obj_clear_flag(s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.lv_obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.lv_obj, LV_SCROLLBAR_MODE_OFF);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.lv_obj, UI_CHILD_PANEL, &s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.style);

    /* output_label (panel) */
    s_main_big_screen.app.main_container.body_area.output_section.output_label.lv_obj = lv_obj_create(s_main_big_screen.app.main_container.body_area.output_section.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.output_section.output_label.lv_obj, 12, 8);
    lv_obj_set_size(s_main_big_screen.app.main_container.body_area.output_section.output_label.lv_obj, 136, 13);
    lv_obj_clear_flag(s_main_big_screen.app.main_container.body_area.output_section.output_label.lv_obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(s_main_big_screen.app.main_container.body_area.output_section.output_label.lv_obj, LV_SCROLLBAR_MODE_OFF);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.output_section.output_label.lv_obj, UI_CHILD_PANEL, &s_main_big_screen.app.main_container.body_area.output_section.output_label.style);

    /* output_content_row (panel) */
    s_main_big_screen.app.main_container.body_area.output_section.output_content_row.lv_obj = lv_obj_create(s_main_big_screen.app.main_container.body_area.output_section.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.lv_obj, 12, 25);
    lv_obj_set_size(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.lv_obj, 136, 91);
    lv_obj_clear_flag(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.lv_obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.lv_obj, LV_SCROLLBAR_MODE_OFF);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.lv_obj, UI_CHILD_PANEL, &s_main_big_screen.app.main_container.body_area.output_section.output_content_row.style);

    /* osc_text (label) */
    s_main_big_screen.app.main_container.body_area.osc_section.osc_label.osc_text.lv_obj = lv_label_create(s_main_big_screen.app.main_container.body_area.osc_section.osc_label.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.osc_section.osc_label.osc_text.lv_obj, 0, 0);
    lv_obj_set_width(s_main_big_screen.app.main_container.body_area.osc_section.osc_label.osc_text.lv_obj, 61);
    lv_label_set_long_mode(s_main_big_screen.app.main_container.body_area.osc_section.osc_label.osc_text.lv_obj, LV_LABEL_LONG_CLIP);
    lv_label_set_text(s_main_big_screen.app.main_container.body_area.osc_section.osc_label.osc_text.lv_obj, s_main_big_screen.app.main_container.body_area.osc_section.osc_label.osc_text.text);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.osc_section.osc_label.osc_text.lv_obj, UI_CHILD_LABEL, &s_main_big_screen.app.main_container.body_area.osc_section.osc_label.osc_text.style);

    /* wave_icon (image) */
    s_main_big_screen.app.main_container.body_area.osc_section.wave_panel.wave_icon.lv_obj = lv_image_create(s_main_big_screen.app.main_container.body_area.osc_section.wave_panel.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.osc_section.wave_panel.wave_icon.lv_obj, 1, 1);
    lv_obj_set_size(s_main_big_screen.app.main_container.body_area.osc_section.wave_panel.wave_icon.lv_obj, 107, 61);
    if (s_main_big_screen.app.main_container.body_area.osc_section.wave_panel.wave_icon.src)
        lv_image_set_src(s_main_big_screen.app.main_container.body_area.osc_section.wave_panel.wave_icon.lv_obj, s_main_big_screen.app.main_container.body_area.osc_section.wave_panel.wave_icon.src);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.osc_section.wave_panel.wave_icon.lv_obj, UI_CHILD_IMAGE, &s_main_big_screen.app.main_container.body_area.osc_section.wave_panel.wave_icon.style);

    /* sin_button (panel) */
    s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sin_button.lv_obj = lv_obj_create(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sin_button.lv_obj, 0, 0);
    lv_obj_set_size(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sin_button.lv_obj, 24, 20);
    lv_obj_clear_flag(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sin_button.lv_obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sin_button.lv_obj, LV_SCROLLBAR_MODE_OFF);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sin_button.lv_obj, UI_CHILD_PANEL, &s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sin_button.style);

    /* saw_button (panel) */
    s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.saw_button.lv_obj = lv_obj_create(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.saw_button.lv_obj, 28, 0);
    lv_obj_set_size(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.saw_button.lv_obj, 24, 20);
    lv_obj_clear_flag(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.saw_button.lv_obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.saw_button.lv_obj, LV_SCROLLBAR_MODE_OFF);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.saw_button.lv_obj, UI_CHILD_PANEL, &s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.saw_button.style);

    /* sqr_button (panel) */
    s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sqr_button.lv_obj = lv_obj_create(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sqr_button.lv_obj, 56, 0);
    lv_obj_set_size(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sqr_button.lv_obj, 24, 20);
    lv_obj_clear_flag(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sqr_button.lv_obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sqr_button.lv_obj, LV_SCROLLBAR_MODE_OFF);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sqr_button.lv_obj, UI_CHILD_PANEL, &s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sqr_button.style);

    /* tri_button (panel) */
    s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.tri_button.lv_obj = lv_obj_create(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.tri_button.lv_obj, 84, 0);
    lv_obj_set_size(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.tri_button.lv_obj, 24, 20);
    lv_obj_clear_flag(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.tri_button.lv_obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.tri_button.lv_obj, LV_SCROLLBAR_MODE_OFF);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.tri_button.lv_obj, UI_CHILD_PANEL, &s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.tri_button.style);

    /* filter_text (label) */
    s_main_big_screen.app.main_container.body_area.filter_section.filter_label.filter_text.lv_obj = lv_label_create(s_main_big_screen.app.main_container.body_area.filter_section.filter_label.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.filter_section.filter_label.filter_text.lv_obj, 0, 0);
    lv_obj_set_width(s_main_big_screen.app.main_container.body_area.filter_section.filter_label.filter_text.lv_obj, 36);
    lv_label_set_long_mode(s_main_big_screen.app.main_container.body_area.filter_section.filter_label.filter_text.lv_obj, LV_LABEL_LONG_CLIP);
    lv_label_set_text(s_main_big_screen.app.main_container.body_area.filter_section.filter_label.filter_text.lv_obj, s_main_big_screen.app.main_container.body_area.filter_section.filter_label.filter_text.text);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.filter_section.filter_label.filter_text.lv_obj, UI_CHILD_LABEL, &s_main_big_screen.app.main_container.body_area.filter_section.filter_label.filter_text.style);

    /* cutoff_knob (panel) */
    s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.lv_obj = lv_obj_create(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.lv_obj, 0, 0);
    lv_obj_set_size(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.lv_obj, 54, 72);
    lv_obj_clear_flag(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.lv_obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.lv_obj, LV_SCROLLBAR_MODE_OFF);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.lv_obj, UI_CHILD_PANEL, &s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.style);

    /* reso_knob (panel) */
    s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.lv_obj = lv_obj_create(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.lv_obj, 54, 0);
    lv_obj_set_size(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.lv_obj, 54, 72);
    lv_obj_clear_flag(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.lv_obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.lv_obj, LV_SCROLLBAR_MODE_OFF);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.lv_obj, UI_CHILD_PANEL, &s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.style);

    /* cutoff_val_label (panel) */
    s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.cutoff_val_label.lv_obj = lv_obj_create(s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.cutoff_val_label.lv_obj, 21, 0);
    lv_obj_set_size(s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.cutoff_val_label.lv_obj, 10, 15);
    lv_obj_clear_flag(s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.cutoff_val_label.lv_obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.cutoff_val_label.lv_obj, LV_SCROLLBAR_MODE_OFF);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.cutoff_val_label.lv_obj, UI_CHILD_PANEL, &s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.cutoff_val_label.style);

    /* reso_val_label (panel) */
    s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.reso_val_label.lv_obj = lv_obj_create(s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.reso_val_label.lv_obj, 75, 0);
    lv_obj_set_size(s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.reso_val_label.lv_obj, 10, 15);
    lv_obj_clear_flag(s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.reso_val_label.lv_obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.reso_val_label.lv_obj, LV_SCROLLBAR_MODE_OFF);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.reso_val_label.lv_obj, UI_CHILD_PANEL, &s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.reso_val_label.style);

    /* output_text (label) */
    s_main_big_screen.app.main_container.body_area.output_section.output_label.output_text.lv_obj = lv_label_create(s_main_big_screen.app.main_container.body_area.output_section.output_label.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.output_section.output_label.output_text.lv_obj, 0, 0);
    lv_obj_set_width(s_main_big_screen.app.main_container.body_area.output_section.output_label.output_text.lv_obj, 36);
    lv_label_set_long_mode(s_main_big_screen.app.main_container.body_area.output_section.output_label.output_text.lv_obj, LV_LABEL_LONG_CLIP);
    lv_label_set_text(s_main_big_screen.app.main_container.body_area.output_section.output_label.output_text.lv_obj, s_main_big_screen.app.main_container.body_area.output_section.output_label.output_text.text);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.output_section.output_label.output_text.lv_obj, UI_CHILD_LABEL, &s_main_big_screen.app.main_container.body_area.output_section.output_label.output_text.style);

    /* volume_knob (panel) */
    s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.lv_obj = lv_obj_create(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.lv_obj, 0, 9);
    lv_obj_set_size(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.lv_obj, 54, 72);
    lv_obj_clear_flag(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.lv_obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.lv_obj, LV_SCROLLBAR_MODE_OFF);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.lv_obj, UI_CHILD_PANEL, &s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.style);

    /* divider_lines (panel) */
    s_main_big_screen.app.main_container.body_area.output_section.output_content_row.divider_lines.lv_obj = lv_obj_create(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.divider_lines.lv_obj, 66, 7);
    lv_obj_set_size(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.divider_lines.lv_obj, 0, 77);
    lv_obj_clear_flag(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.divider_lines.lv_obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.divider_lines.lv_obj, LV_SCROLLBAR_MODE_OFF);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.divider_lines.lv_obj, UI_CHILD_PANEL, &s_main_big_screen.app.main_container.body_area.output_section.output_content_row.divider_lines.style);

    /* bpm_box (panel) */
    s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.lv_obj = lv_obj_create(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.lv_obj, 78, 19);
    lv_obj_set_size(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.lv_obj, 58, 52);
    lv_obj_clear_flag(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.lv_obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.lv_obj, LV_SCROLLBAR_MODE_OFF);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.lv_obj, UI_CHILD_PANEL, &s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.style);

    /* sin_button_text (label) */
    s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sin_button.sin_button_text.lv_obj = lv_label_create(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sin_button.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sin_button.sin_button_text.lv_obj, 4, 2);
    lv_obj_set_width(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sin_button.sin_button_text.lv_obj, 16);
    lv_label_set_long_mode(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sin_button.sin_button_text.lv_obj, LV_LABEL_LONG_CLIP);
    lv_label_set_text(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sin_button.sin_button_text.lv_obj, s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sin_button.sin_button_text.text);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sin_button.sin_button_text.lv_obj, UI_CHILD_LABEL, &s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sin_button.sin_button_text.style);

    /* saw_button_text (label) */
    s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.saw_button.saw_button_text.lv_obj = lv_label_create(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.saw_button.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.saw_button.saw_button_text.lv_obj, 4, 2);
    lv_obj_set_width(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.saw_button.saw_button_text.lv_obj, 16);
    lv_label_set_long_mode(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.saw_button.saw_button_text.lv_obj, LV_LABEL_LONG_CLIP);
    lv_label_set_text(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.saw_button.saw_button_text.lv_obj, s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.saw_button.saw_button_text.text);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.saw_button.saw_button_text.lv_obj, UI_CHILD_LABEL, &s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.saw_button.saw_button_text.style);

    /* sqr_button_text (label) */
    s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sqr_button.sqr_button_text.lv_obj = lv_label_create(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sqr_button.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sqr_button.sqr_button_text.lv_obj, 4, 2);
    lv_obj_set_width(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sqr_button.sqr_button_text.lv_obj, 16);
    lv_label_set_long_mode(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sqr_button.sqr_button_text.lv_obj, LV_LABEL_LONG_CLIP);
    lv_label_set_text(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sqr_button.sqr_button_text.lv_obj, s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sqr_button.sqr_button_text.text);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sqr_button.sqr_button_text.lv_obj, UI_CHILD_LABEL, &s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.sqr_button.sqr_button_text.style);

    /* tri_button_text (label) */
    s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.tri_button.tri_button_text.lv_obj = lv_label_create(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.tri_button.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.tri_button.tri_button_text.lv_obj, 4, 2);
    lv_obj_set_width(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.tri_button.tri_button_text.lv_obj, 16);
    lv_label_set_long_mode(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.tri_button.tri_button_text.lv_obj, LV_LABEL_LONG_CLIP);
    lv_label_set_text(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.tri_button.tri_button_text.lv_obj, s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.tri_button.tri_button_text.text);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.tri_button.tri_button_text.lv_obj, UI_CHILD_LABEL, &s_main_big_screen.app.main_container.body_area.osc_section.waveform_buttons.tri_button.tri_button_text.style);

    /* cutoff_icon (image) */
    s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.cutoff_icon.lv_obj = lv_image_create(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.cutoff_icon.lv_obj, 0, 0);
    lv_obj_set_size(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.cutoff_icon.lv_obj, 54, 54);
    if (s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.cutoff_icon.src)
        lv_image_set_src(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.cutoff_icon.lv_obj, s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.cutoff_icon.src);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.cutoff_icon.lv_obj, UI_CHILD_IMAGE, &s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.cutoff_icon.style);

    /* cutoff_label (panel) */
    s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.cutoff_label.lv_obj = lv_obj_create(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.cutoff_label.lv_obj, 8, 57);
    lv_obj_set_size(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.cutoff_label.lv_obj, 37, 15);
    lv_obj_clear_flag(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.cutoff_label.lv_obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.cutoff_label.lv_obj, LV_SCROLLBAR_MODE_OFF);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.cutoff_label.lv_obj, UI_CHILD_PANEL, &s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.cutoff_label.style);

    /* reso_icon (image) */
    s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.reso_icon.lv_obj = lv_image_create(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.reso_icon.lv_obj, 0, 0);
    lv_obj_set_size(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.reso_icon.lv_obj, 54, 54);
    if (s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.reso_icon.src)
        lv_image_set_src(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.reso_icon.lv_obj, s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.reso_icon.src);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.reso_icon.lv_obj, UI_CHILD_IMAGE, &s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.reso_icon.style);

    /* reso_label (panel) */
    s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.reso_label.lv_obj = lv_obj_create(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.reso_label.lv_obj, 14, 57);
    lv_obj_set_size(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.reso_label.lv_obj, 24, 15);
    lv_obj_clear_flag(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.reso_label.lv_obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.reso_label.lv_obj, LV_SCROLLBAR_MODE_OFF);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.reso_label.lv_obj, UI_CHILD_PANEL, &s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.reso_label.style);

    /* cutoff_value (label) */
    s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.cutoff_val_label.cutoff_value.lv_obj = lv_label_create(s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.cutoff_val_label.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.cutoff_val_label.cutoff_value.lv_obj, 0, 0);
    lv_obj_set_width(s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.cutoff_val_label.cutoff_value.lv_obj, 33);
    lv_label_set_long_mode(s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.cutoff_val_label.cutoff_value.lv_obj, LV_LABEL_LONG_CLIP);
    lv_label_set_text(s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.cutoff_val_label.cutoff_value.lv_obj, s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.cutoff_val_label.cutoff_value.text);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.cutoff_val_label.cutoff_value.lv_obj, UI_CHILD_LABEL, &s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.cutoff_val_label.cutoff_value.style);

    /* reso_value (label) */
    s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.reso_val_label.reso_value.lv_obj = lv_label_create(s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.reso_val_label.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.reso_val_label.reso_value.lv_obj, 0, 0);
    lv_obj_set_width(s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.reso_val_label.reso_value.lv_obj, 33);
    lv_label_set_long_mode(s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.reso_val_label.reso_value.lv_obj, LV_LABEL_LONG_CLIP);
    lv_label_set_text(s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.reso_val_label.reso_value.lv_obj, s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.reso_val_label.reso_value.text);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.reso_val_label.reso_value.lv_obj, UI_CHILD_LABEL, &s_main_big_screen.app.main_container.body_area.filter_section.filter_values_row.reso_val_label.reso_value.style);

    /* volume_icon (image) */
    s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.volume_icon.lv_obj = lv_image_create(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.volume_icon.lv_obj, 0, 0);
    lv_obj_set_size(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.volume_icon.lv_obj, 54, 54);
    if (s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.volume_icon.src)
        lv_image_set_src(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.volume_icon.lv_obj, s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.volume_icon.src);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.volume_icon.lv_obj, UI_CHILD_IMAGE, &s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.volume_icon.style);

    /* volume_label (panel) */
    s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.volume_label.lv_obj = lv_obj_create(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.volume_label.lv_obj, 8, 57);
    lv_obj_set_size(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.volume_label.lv_obj, 37, 15);
    lv_obj_clear_flag(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.volume_label.lv_obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.volume_label.lv_obj, LV_SCROLLBAR_MODE_OFF);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.volume_label.lv_obj, UI_CHILD_PANEL, &s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.volume_label.style);

    /* bpm_val_label (panel) */
    s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_val_label.lv_obj = lv_obj_create(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_val_label.lv_obj, 11, 7);
    lv_obj_set_size(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_val_label.lv_obj, 36, 22);
    lv_obj_clear_flag(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_val_label.lv_obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_val_label.lv_obj, LV_SCROLLBAR_MODE_OFF);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_val_label.lv_obj, UI_CHILD_PANEL, &s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_val_label.style);

    /* bpm_label (panel) */
    s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_label.lv_obj = lv_obj_create(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_label.lv_obj, 20, 32);
    lv_obj_set_size(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_label.lv_obj, 17, 13);
    lv_obj_clear_flag(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_label.lv_obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_label.lv_obj, LV_SCROLLBAR_MODE_OFF);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_label.lv_obj, UI_CHILD_PANEL, &s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_label.style);

    /* cutoff_text (label) */
    s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.cutoff_label.cutoff_text.lv_obj = lv_label_create(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.cutoff_label.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.cutoff_label.cutoff_text.lv_obj, 0, 0);
    lv_obj_set_width(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.cutoff_label.cutoff_text.lv_obj, 37);
    lv_label_set_long_mode(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.cutoff_label.cutoff_text.lv_obj, LV_LABEL_LONG_CLIP);
    lv_label_set_text(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.cutoff_label.cutoff_text.lv_obj, s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.cutoff_label.cutoff_text.text);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.cutoff_label.cutoff_text.lv_obj, UI_CHILD_LABEL, &s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.cutoff_knob.cutoff_label.cutoff_text.style);

    /* reso_text (label) */
    s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.reso_label.reso_text.lv_obj = lv_label_create(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.reso_label.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.reso_label.reso_text.lv_obj, 0, 0);
    lv_obj_set_width(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.reso_label.reso_text.lv_obj, 25);
    lv_label_set_long_mode(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.reso_label.reso_text.lv_obj, LV_LABEL_LONG_CLIP);
    lv_label_set_text(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.reso_label.reso_text.lv_obj, s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.reso_label.reso_text.text);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.reso_label.reso_text.lv_obj, UI_CHILD_LABEL, &s_main_big_screen.app.main_container.body_area.filter_section.filter_knobs_row.reso_knob.reso_label.reso_text.style);

    /* volume_text (label) */
    s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.volume_label.volume_text.lv_obj = lv_label_create(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.volume_label.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.volume_label.volume_text.lv_obj, 0, 0);
    lv_obj_set_width(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.volume_label.volume_text.lv_obj, 37);
    lv_label_set_long_mode(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.volume_label.volume_text.lv_obj, LV_LABEL_LONG_CLIP);
    lv_label_set_text(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.volume_label.volume_text.lv_obj, s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.volume_label.volume_text.text);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.volume_label.volume_text.lv_obj, UI_CHILD_LABEL, &s_main_big_screen.app.main_container.body_area.output_section.output_content_row.volume_knob.volume_label.volume_text.style);

    /* bpm_value (label) */
    s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_val_label.bpm_value.lv_obj = lv_label_create(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_val_label.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_val_label.bpm_value.lv_obj, 0, 0);
    lv_obj_set_width(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_val_label.bpm_value.lv_obj, 86);
    lv_label_set_long_mode(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_val_label.bpm_value.lv_obj, LV_LABEL_LONG_CLIP);
    lv_label_set_text(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_val_label.bpm_value.lv_obj, s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_val_label.bpm_value.text);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_val_label.bpm_value.lv_obj, UI_CHILD_LABEL, &s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_val_label.bpm_value.style);

    /* bpm_text (label) */
    s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_label.bpm_text.lv_obj = lv_label_create(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_label.lv_obj);
    lv_obj_set_pos(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_label.bpm_text.lv_obj, 0, 0);
    lv_obj_set_width(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_label.bpm_text.lv_obj, 17);
    lv_label_set_long_mode(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_label.bpm_text.lv_obj, LV_LABEL_LONG_CLIP);
    lv_label_set_text(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_label.bpm_text.lv_obj, s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_label.bpm_text.text);
    ui_apply_style(s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_label.bpm_text.lv_obj, UI_CHILD_LABEL, &s_main_big_screen.app.main_container.body_area.output_section.output_content_row.bpm_box.bpm_label.bpm_text.style);
}
