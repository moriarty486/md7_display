/*
 * screen_text.c — see screen_text.h.
 */
#include "mirror/screen_text.h"

#include <stdint.h>
#include <string.h>

void screen_text_init(screen_text_t *t, char *buf, size_t cap)
{
    t->buf = buf;
    t->len = 0;
    t->cap = cap;
    t->full = false;
}

/* Length of the UTF-8 sequence at s (1-4) and its code point; 0 if broken. */
static size_t decode(const unsigned char *s, uint32_t *cp)
{
    unsigned char c = s[0];
    size_t n;
    uint32_t v, min;
    if (c < 0x80) {
        *cp = c;
        return 1;
    } else if ((c & 0xE0) == 0xC0) {
        n = 2; v = c & 0x1F; min = 0x80;
    } else if ((c & 0xF0) == 0xE0) {
        n = 3; v = c & 0x0F; min = 0x800;
    } else if ((c & 0xF8) == 0xF0) {
        n = 4; v = c & 0x07; min = 0x10000;
    } else {
        return 0;
    }
    for (size_t i = 1; i < n; i++) {
        if ((s[i] & 0xC0) != 0x80) return 0;   /* also stops at the NUL */
        v = (v << 6) | (s[i] & 0x3F);
    }
    if (v < min || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) return 0;
    *cp = v;
    return n;
}

void screen_text_add(screen_text_t *t, const char *label)
{
    if (!label || t->full) return;
    size_t start = t->len, at = t->len;
    bool space = true;              /* drop leading spaces */
    bool any = false;
    const unsigned char *s = (const unsigned char *)label;
    while (*s) {
        uint32_t cp;
        size_t n = decode(s, &cp);
        if (!n) {                   /* a broken byte: skip it */
            s++;
            continue;
        }
        const unsigned char *seq = s;
        s += n;
        if (cp == '\n') {
            /* A break inside the label: end this line, trailing space off. */
            if (at > start && t->buf[at - 1] == ' ') at--;
            if (at >= t->cap) goto full;
            t->buf[at++] = '\n';
            space = true;
            continue;
        }
        if (cp < 0x20 || cp == 0x7F || (cp >= 0x80 && cp < 0xA0)) continue;
        if (cp >= 0xF000 && cp <= 0xF8FF) continue;   /* LV_SYMBOL_* */
        if (cp == ' ') {
            if (space) continue;
            space = true;
        } else {
            space = false;
            any = true;
        }
        if (at + n > t->cap) goto full;
        memcpy(t->buf + at, seq, n);
        at += n;
    }
    if (!any) return;               /* nothing readable: no line at all */
    while (at > start && (t->buf[at - 1] == ' ' || t->buf[at - 1] == '\n')) at--;
    if (at >= t->cap) goto full;
    t->buf[at++] = '\n';
    t->len = at;
    return;
full:
    t->full = true;                 /* t->len stays at the last whole line */
}
