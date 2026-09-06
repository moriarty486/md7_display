#pragma once

#include "lvgl.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *rows[2][3];
    uint8_t cursor[2];
    uint8_t file_count;
    bool loading[2];
    bool confirmed[2];
} dj_browser_view_t;

void dj_browser_page_create(lv_obj_t *parent);
void dj_browser_page_update(const dj_browser_view_t *view);

#ifdef __cplusplus
}
#endif
