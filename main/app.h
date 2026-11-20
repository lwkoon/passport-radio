// main/app.h — application state shared between input handling and the UI.
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    MODE_RADIO = 0,
    MODE_CONFIRM_SETUP,
    MODE_SETUP,
} app_mode_t;

typedef struct {
    app_mode_t mode;
    int station;
    int station_count;
    uint8_t volume;
    bool want_play;
    uint8_t backlight;     // current backlight percent decided by the app
} app_view_t;

void app_get_view(app_view_t *out);
