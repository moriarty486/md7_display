
#if defined(LV_LVGL_H_INCLUDE_SIMPLE)
#include "lvgl.h"
#elif defined(LV_LVGL_H_INCLUDE_SYSTEM)
#include <lvgl.h>
#elif defined(LV_BUILD_TEST)
#include "../lvgl.h"
#elif defined(ESP_PLATFORM)
#include "lvgl.h"
#else
#include "lvgl/lvgl.h"
#endif

#ifndef LV_ATTRIBUTE_MEM_ALIGN
#define LV_ATTRIBUTE_MEM_ALIGN
#endif

#ifndef LV_ATTRIBUTE_ICON_6
#define LV_ATTRIBUTE_ICON_6
#endif

static const
LV_ATTRIBUTE_MEM_ALIGN LV_ATTRIBUTE_LARGE_CONST LV_ATTRIBUTE_ICON_6
uint8_t icon_6_map[] = {

    0xc7,0x39,0xc7,0x39,0xc7,0x39,0xc7,0x39,
    0xc7,0x39,0xc7,0x39,0xc7,0x39,0xc7,0x39,
    0xc7,0x39,0xc7,0x39,0xc7,0x39,0xc7,0x39,
    0xc7,0x39,0xc7,0x39,0xc7,0x39,0xc7,0x39,

};

const lv_image_dsc_t icon_6 = {
  .header = {
    .magic = LV_IMAGE_HEADER_MAGIC,
    .cf = LV_COLOR_FORMAT_RGB565,
    .flags = 0,
    .w = 4,
    .h = 4,
    .stride = 8,
    .reserved_2 = 0,
  },
  .data_size = sizeof(icon_6_map),
  .data = icon_6_map,
  .reserved = NULL,
};

