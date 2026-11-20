// main/ui.h — LVGL screens. All drawing happens in an lv_timer inside the LVGL task,
// which polls app/player/network state, so other tasks never touch LVGL objects.
#pragma once

#include "lvgl.h"

extern const lv_font_t font_cjk_16;

// Call once with the LVGL lock held.
void ui_init(void);
