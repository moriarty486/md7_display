/*
 * screen_walk.h — reads what LVGL shows, for the screen mirror.  Call with
 * the LVGL lock held.  Objects behind an opaque overlay are left out.
 */
#pragma once

#include "mirror/screen_draw.h"
#include "mirror/screen_text.h"

/** Lists every object on screen: screen_draw_begin, _add and _end. */
void screen_walk_objects(screen_draw_t *d);

/** Adds the text of every label on screen. */
void screen_walk_text(screen_text_t *t);
