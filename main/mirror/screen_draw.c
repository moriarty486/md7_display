/*
 * screen_draw.c — see screen_draw.h.
 */
#include "mirror/screen_draw.h"

#include <string.h>

static uint8_t *put8(uint8_t *p, unsigned v)
{
    *p = (uint8_t)v;
    return p + 1;
}

static uint8_t *put16(uint8_t *p, int v)
{
    if (v < INT16_MIN) v = INT16_MIN;
    if (v > UINT16_MAX) v = UINT16_MAX;
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    return p + 2;
}

static uint8_t *put_stroke(uint8_t *p, const screen_draw_stroke_t *s)
{
    p = put8(p, s->width);
    p = put16(p, s->colour);
    return put8(p, s->opacity);
}

/* As much of s as fits without cutting a UTF-8 character. */
static size_t text_length(const char *s)
{
    size_t n = 0;
    while (n < SCREEN_DRAW_TEXT_MAX && s[n]) n++;
    if (s[n]) while (n > 0 && ((uint8_t)s[n] & 0xC0) == 0x80) n--;
    return n;
}

size_t screen_draw_encode(const screen_draw_obj_t *o, uint8_t *out)
{
    if (o->kind == DRAW_HIDDEN) {
        *out = DRAW_HIDDEN;
        return 1;
    }
    uint8_t style = 0;
    if (o->bg_opacity) style |= DRAW_HAS_BG;
    if (o->bg_opacity && o->gradient_dir) style |= DRAW_HAS_GRADIENT;
    if (o->border.width && o->border.opacity) style |= DRAW_HAS_BORDER;
    if (o->radius > 0) style |= DRAW_HAS_RADIUS;
    if (o->opacity < 255) style |= DRAW_HAS_OPACITY;

    uint8_t *p = out;
    p = put8(p, (unsigned)o->kind | (o->clip ? SCREEN_DRAW_CLIP : 0) |
                ((unsigned)(o->align & 3) << 4));
    p = put8(p, style);
    p = put8(p, o->parent);
    p = put16(p, o->x);
    p = put16(p, o->y);
    p = put16(p, o->w < 0 ? 0 : o->w);
    p = put16(p, o->h < 0 ? 0 : o->h);
    if (style & DRAW_HAS_BG) p = put8(put16(p, o->bg), o->bg_opacity);
    if (style & DRAW_HAS_GRADIENT) p = put8(put16(p, o->gradient), o->gradient_dir);
    if (style & DRAW_HAS_BORDER) p = put_stroke(p, &o->border);
    if (style & DRAW_HAS_RADIUS) p = put16(p, o->radius > 0x7FFF ? 0x7FFF : o->radius);
    if (style & DRAW_HAS_OPACITY) p = put8(p, o->opacity);

    switch (o->kind) {
    case DRAW_OBJ:
    case DRAW_HIDDEN:
        break;
    case DRAW_LABEL: {
        p = put16(put8(p, o->font), o->colour);
        size_t n = o->text ? text_length(o->text) : 0;
        if (n) memcpy(p, o->text, n);
        p += n;
        break;
    }
    case DRAW_LINE: {
        p = put8(put_stroke(p, &o->stroke), o->rounded);
        size_t n = o->points ? o->point_count : 0;
        size_t step = (n + SCREEN_DRAW_POINTS_MAX - 1) / SCREEN_DRAW_POINTS_MAX;
        for (size_t i = 0; i < n; i += step) {
            /* The last point is always sent, so a line ends where it should. */
            size_t k = i + step >= n ? n - 1 : i;
            p = put16(put16(p, o->points[2 * k]), o->points[2 * k + 1]);
        }
        break;
    }
    case DRAW_ARC:
        for (int i = 0; i < 5; i++) p = put16(p, o->angles[i]);
        p = put_stroke(put_stroke(p, &o->stroke), &o->track);
        break;
    case DRAW_BAR:
        p = put16(put16(put16(p, o->value), o->min), o->max);
        p = put8(put16(p, o->colour), o->from_zero);
        break;
    }
    return (size_t)(p - out);
}

void screen_draw_init(screen_draw_t *d)
{
    memset(d, 0, sizeof(*d));
    d->reset = true;
}

void screen_draw_restart(screen_draw_t *d)
{
    d->list[0].count = d->list[1].count = 0;
    memset(d->dirty, 0, sizeof(d->dirty));
    d->pending = false;
    d->reset = true;
}

void screen_draw_begin(screen_draw_t *d)
{
    d->now ^= 1;
    screen_draw_list_t *l = &d->list[d->now];
    l->count = 0;
    l->at[0] = 0;
    d->full = false;
}

int screen_draw_add(screen_draw_t *d, const screen_draw_obj_t *o)
{
    screen_draw_list_t *l = &d->list[d->now];
    if (d->full || l->count >= SCREEN_DRAW_SLOTS ||
        l->at[l->count] + SCREEN_DRAW_RECORD_MAX > SCREEN_DRAW_ARENA) {
        d->full = true;             /* later objects would lack their parents */
        return -1;
    }
    size_t n = screen_draw_encode(o, l->bytes + l->at[l->count]);
    l->at[l->count + 1] = (uint16_t)(l->at[l->count] + n);
    return l->count++;
}

bool screen_draw_end(screen_draw_t *d)
{
    const screen_draw_list_t *l = &d->list[d->now], *was = &d->list[d->now ^ 1];
    d->pending = d->reset || l->count != was->count;
    memset(d->dirty, 0, sizeof(d->dirty));
    for (int i = 0; i < l->count; i++) {
        size_t n = (size_t)(l->at[i + 1] - l->at[i]);
        if (!d->reset && i < was->count && n == (size_t)(was->at[i + 1] - was->at[i]) &&
            memcmp(l->bytes + l->at[i], was->bytes + was->at[i], n) == 0) {
            continue;
        }
        d->dirty[i >> 5] |= 1u << (i & 31);
        d->pending = true;
    }
    return d->pending;
}

bool screen_draw_pending(const screen_draw_t *d)
{
    return d->pending;
}

size_t screen_draw_next(screen_draw_t *d, uint8_t *data, size_t cap)
{
    if (!d->pending || cap < SCREEN_DRAW_RECORD_MAX + 5) return 0;
    const screen_draw_list_t *l = &d->list[d->now];
    uint8_t *p = data + 2;
    bool left = false;
    for (int i = 0; i < l->count; i++) {
        uint32_t bit = 1u << (i & 31);
        if (!(d->dirty[i >> 5] & bit)) continue;
        size_t n = (size_t)(l->at[i + 1] - l->at[i]);
        if ((size_t)(p - data) + 3 + n > cap) {
            left = true;
            break;
        }
        p = put16(put8(p, (unsigned)i), (int)n);
        memcpy(p, l->bytes + l->at[i], n);
        p += n;
        d->dirty[i >> 5] &= ~bit;
    }
    data[0] = (uint8_t)((d->reset ? SCREEN_DRAW_RESET : 0) | (left ? 0 : SCREEN_DRAW_COMMIT));
    data[1] = l->count;
    d->reset = false;
    d->pending = left;
    return (size_t)(p - data);
}
