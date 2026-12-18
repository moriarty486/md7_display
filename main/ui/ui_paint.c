/*
 * ui_paint.c — see ui_paint.h.
 */
#include "ui/ui_paint.h"

#include "esp_log.h"

#define PAINTED_MAX 8

static struct { lv_obj_t *obj; ui_painter_t painter; } s_painted[PAINTED_MAX];
static int s_count;

static void to_layer(void *ctx, const lv_draw_rect_dsc_t *dsc, const lv_area_t *area)
{
    lv_draw_rect(ctx, dsc, area);
}

static void draw_event(lv_event_t *e)
{
    ui_painter_t painter = lv_event_get_user_data(e);
    painter(lv_event_get_target(e), to_layer, lv_event_get_layer(e));
}

void ui_paint_attach(lv_obj_t *obj, ui_painter_t painter)
{
    lv_obj_add_event_cb(obj, draw_event, LV_EVENT_DRAW_MAIN, painter);
    if (s_count == PAINTED_MAX) {
        ESP_LOGW("UI_PAINT", "too many painted objects: the mirror misses one");
        return;
    }
    s_painted[s_count].obj = obj;
    s_painted[s_count++].painter = painter;
}

ui_painter_t ui_paint_of(const lv_obj_t *obj)
{
    for (int i = 0; i < s_count; i++) {
        if (s_painted[i].obj == obj) return s_painted[i].painter;
    }
    return NULL;
}
