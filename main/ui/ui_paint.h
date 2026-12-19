/*
 * ui_paint.h — objects that paint many small boxes themselves, because an
 * LVGL object for each would use up its memory.  A painter hands each box to
 * `rect`, so the display and the screen mirror get the same ones.
 */
#pragma once

#include "lvgl.h"

/* area is in screen coordinates.  Radius, background and border only. */
typedef void (*ui_paint_rect_t)(void *ctx, const lv_draw_rect_dsc_t *dsc,
                                const lv_area_t *area);
typedef void (*ui_painter_t)(lv_obj_t *obj, ui_paint_rect_t rect, void *ctx);

/** Draws obj with the painter from now on.  Page objects live for good, so
 *  there is no way to take it off. */
void ui_paint_attach(lv_obj_t *obj, ui_painter_t painter);

/** obj's painter, or NULL. */
ui_painter_t ui_paint_of(const lv_obj_t *obj);
