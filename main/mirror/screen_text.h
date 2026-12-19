/*
 * screen_text.h — the text on screen, as SCREEN_STATE carries it: the
 * visible labels in drawing order, one line each.  No ESP-IDF dependencies:
 * see test/host.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    char  *buf;
    size_t len, cap;
    bool   full;      /* a line was left out for want of room */
} screen_text_t;

void screen_text_init(screen_text_t *t, char *buf, size_t cap);

/**
 * Adds one label's text as a line (its own line breaks kept).  Keeps valid
 * UTF-8 from U+0020 up, leaving out control characters, broken sequences and
 * LVGL's symbol glyphs (U+F000-U+F8FF, icons a screen reader can't name).
 * Runs of spaces become one; a line with nothing left is skipped.  A line
 * that doesn't fit is left out whole, and so is everything after it.
 */
void screen_text_add(screen_text_t *t, const char *label);
