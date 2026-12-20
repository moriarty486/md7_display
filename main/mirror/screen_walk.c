/*
 * screen_walk.c — see screen_walk.h.
 */
#include "mirror/screen_walk.h"

#include "lvgl.h"
#include "mirror/screen_tile.h"
#include "ui/ui_paint.h"

#define POINTS_MAX 256

typedef void (*visit_t)(lv_obj_t *o, int parent, const lv_area_t *from, void *user);

/* Hides everything drawn before it. */
static bool covers_screen(lv_obj_t *o)
{
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    return !lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN) &&
           a.x1 <= 0 && a.y1 <= 0 && a.x2 >= SCREEN_W - 1 && a.y2 >= SCREEN_H - 1 &&
           lv_obj_get_style_bg_opa(o, LV_PART_MAIN) == LV_OPA_COVER &&
           lv_obj_get_style_opa(o, LV_PART_MAIN) == LV_OPA_COVER &&
           lv_obj_get_style_radius(o, LV_PART_MAIN) == 0;
}

static uint32_t first_shown(lv_obj_t *o)
{
    for (uint32_t i = lv_obj_get_child_count(o); i > 0; i--) {
        if (covers_screen(lv_obj_get_child(o, (int32_t)i - 1))) return i - 1;
    }
    return 0;
}

static void children(lv_obj_t *o, int parent, const lv_area_t *from, visit_t visit,
                     void *user)
{
    uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = first_shown(o); i < n; i++) {
        visit(lv_obj_get_child(o, (int32_t)i), parent, from, user);
    }
}

/* The active screen, then the top layer, whose own object draws nothing. */
static void screens(visit_t visit, void *user)
{
    static const lv_area_t origin = { 0, 0, 0, 0 };
    lv_obj_t *top = lv_layer_top();
    uint32_t i = first_shown(top);
    bool covered = lv_obj_get_child_count(top) > 0 &&
                   covers_screen(lv_obj_get_child(top, (int32_t)i));
    if (!covered) visit(lv_screen_active(), SCREEN_DRAW_NO_PARENT, &origin, user);
    children(top, SCREEN_DRAW_NO_PARENT, &origin, visit, user);
}

static uint8_t font_size(const lv_font_t *f)
{
    static const struct { const lv_font_t *font; uint8_t size; } known[] = {
#if LV_FONT_MONTSERRAT_10
        { &lv_font_montserrat_10, 10 },
#endif
#if LV_FONT_MONTSERRAT_12
        { &lv_font_montserrat_12, 12 },
#endif
#if LV_FONT_MONTSERRAT_14
        { &lv_font_montserrat_14, 14 },
#endif
#if LV_FONT_MONTSERRAT_16
        { &lv_font_montserrat_16, 16 },
#endif
#if LV_FONT_MONTSERRAT_18
        { &lv_font_montserrat_18, 18 },
#endif
#if LV_FONT_MONTSERRAT_20
        { &lv_font_montserrat_20, 20 },
#endif
#if LV_FONT_MONTSERRAT_22
        { &lv_font_montserrat_22, 22 },
#endif
#if LV_FONT_MONTSERRAT_24
        { &lv_font_montserrat_24, 24 },
#endif
#if LV_FONT_MONTSERRAT_28
        { &lv_font_montserrat_28, 28 },
#endif
    };
    for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); i++) {
        if (known[i].font == f) return known[i].size;
    }
    return 14;
}

static screen_draw_stroke_t arc_stroke(lv_obj_t *o, lv_part_t part)
{
    return (screen_draw_stroke_t){
        .width = (uint8_t)LV_CLAMP(0, lv_obj_get_style_arc_width(o, part), 255),
        .opacity = lv_obj_get_style_arc_opa(o, part),
        .colour = lv_color_to_u16(lv_obj_get_style_arc_color(o, part)),
    };
}

typedef struct {
    screen_draw_t *d;
    uint8_t parent;
    lv_area_t from;
} painted_t;

/* A box an object paints itself, listed as if it were a child. */
static void add_painted(void *ctx, const lv_draw_rect_dsc_t *dsc, const lv_area_t *area)
{
    painted_t *p = ctx;
    screen_draw_add(p->d, &(screen_draw_obj_t){
        .kind = DRAW_OBJ,
        .parent = p->parent,
        .x = area->x1 - p->from.x1, .y = area->y1 - p->from.y1,
        .w = lv_area_get_width(area), .h = lv_area_get_height(area),
        .bg_opacity = dsc->bg_opa,
        .bg = lv_color_to_u16(dsc->bg_color),
        .radius = dsc->radius,
        .opacity = LV_OPA_COVER,
        .border = {
            .width = (uint8_t)LV_CLAMP(0, dsc->border_width, 255),
            .colour = lv_color_to_u16(dsc->border_color),
            .opacity = dsc->border_opa,
        },
    });
}

static void list_object(lv_obj_t *o, int parent, const lv_area_t *from, void *user)
{
    screen_draw_t *d = user;
    static int16_t points[POINTS_MAX * 2];     /* only under the LVGL lock */
    bool leaf = lv_obj_get_child_count(o) == 0;
    if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN) || !lv_obj_is_visible(o)) {
        if (leaf) screen_draw_add(d, &(screen_draw_obj_t){ .kind = DRAW_HIDDEN });
        return;
    }
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    screen_draw_obj_t r = {
        .kind = DRAW_OBJ,
        .clip = lv_obj_get_style_clip_corner(o, LV_PART_MAIN),
        .parent = (uint8_t)parent,
        .x = a.x1 - from->x1, .y = a.y1 - from->y1,
        .w = lv_area_get_width(&a), .h = lv_area_get_height(&a),
        .bg_opacity = lv_obj_get_style_bg_opa(o, LV_PART_MAIN),
        .radius = lv_obj_get_style_radius(o, LV_PART_MAIN),
        .opacity = lv_obj_get_style_opa(o, LV_PART_MAIN),
        .border.width = (uint8_t)LV_CLAMP(0, lv_obj_get_style_border_width(o, LV_PART_MAIN), 255),
    };
    if (r.bg_opacity) {
        r.bg = lv_color_to_u16(lv_obj_get_style_bg_color(o, LV_PART_MAIN));
        lv_grad_dir_t dir = lv_obj_get_style_bg_grad_dir(o, LV_PART_MAIN);
        if (dir == LV_GRAD_DIR_HOR || dir == LV_GRAD_DIR_VER) {
            r.gradient_dir = dir == LV_GRAD_DIR_HOR ? 1 : 2;
            r.gradient = lv_color_to_u16(lv_obj_get_style_bg_grad_color(o, LV_PART_MAIN));
        }
    }
    if (r.border.width) {
        r.border.colour = lv_color_to_u16(lv_obj_get_style_border_color(o, LV_PART_MAIN));
        r.border.opacity = lv_obj_get_style_border_opa(o, LV_PART_MAIN);
    }
    if (lv_obj_has_class(o, &lv_label_class)) {
        r.kind = DRAW_LABEL;
        r.align = (uint8_t)lv_obj_get_style_text_align(o, LV_PART_MAIN);
        r.font = font_size(lv_obj_get_style_text_font(o, LV_PART_MAIN));
        r.colour = lv_color_to_u16(lv_obj_get_style_text_color(o, LV_PART_MAIN));
        r.text = lv_label_get_text(o);
    } else if (lv_obj_has_class(o, &lv_line_class)) {
        r.kind = DRAW_LINE;
        r.stroke.width = (uint8_t)LV_CLAMP(0, lv_obj_get_style_line_width(o, LV_PART_MAIN), 255);
        r.stroke.colour = lv_color_to_u16(lv_obj_get_style_line_color(o, LV_PART_MAIN));
        r.stroke.opacity = lv_obj_get_style_line_opa(o, LV_PART_MAIN);
        r.rounded = lv_obj_get_style_line_rounded(o, LV_PART_MAIN);
        const lv_point_precise_t *p = lv_line_get_points(o);
        size_t n = p ? lv_line_get_point_count(o) : 0;
        if (n > POINTS_MAX) n = POINTS_MAX;
        for (size_t i = 0; i < n; i++) {
            points[2 * i] = (int16_t)p[i].x;
            points[2 * i + 1] = (int16_t)p[i].y;
        }
        r.points = points;
        r.point_count = n;
    } else if (lv_obj_has_class(o, &lv_arc_class)) {
        r.kind = DRAW_ARC;
        r.angles[0] = (int)lv_arc_get_angle_start(o);
        r.angles[1] = (int)lv_arc_get_angle_end(o);
        r.angles[2] = (int)lv_arc_get_bg_angle_start(o);
        r.angles[3] = (int)lv_arc_get_bg_angle_end(o);
        r.angles[4] = (int)lv_arc_get_rotation(o);
        r.stroke = arc_stroke(o, LV_PART_INDICATOR);
        r.track = arc_stroke(o, LV_PART_MAIN);
    } else if (lv_obj_has_class(o, &lv_bar_class)) {
        r.kind = DRAW_BAR;
        r.value = (int)lv_bar_get_value(o);
        r.min = (int)lv_bar_get_min_value(o);
        r.max = (int)lv_bar_get_max_value(o);
        r.colour = lv_color_to_u16(lv_obj_get_style_bg_color(o, LV_PART_INDICATOR));
        r.from_zero = lv_bar_get_mode(o) == LV_BAR_MODE_SYMMETRICAL;
    }
    int slot = screen_draw_add(d, &r);
    if (slot < 0) return;
    ui_painter_t painter = ui_paint_of(o);
    if (painter) painter(o, add_painted, &(painted_t){ d, (uint8_t)slot, a });
    children(o, slot, &a, list_object, d);
}

void screen_walk_objects(screen_draw_t *d)
{
    screen_draw_begin(d);
    screens(list_object, d);
    screen_draw_end(d);
}

static void add_text(lv_obj_t *o, int parent, const lv_area_t *from, void *user)
{
    if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return;
    if (lv_obj_has_class(o, &lv_label_class) && lv_obj_is_visible(o)) {
        screen_text_add(user, lv_label_get_text(o));
    }
    children(o, parent, from, add_text, user);
}

void screen_walk_text(screen_text_t *t)
{
    screens(add_text, t);
}
