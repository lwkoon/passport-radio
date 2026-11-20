// main/player.h — internet radio player: HTTP/ICY download task + AAC/MP3 decode task.
#pragma once

#include "esp_err.h"
#include <stdint.h>

typedef enum {
    PLAYER_IDLE = 0,
    PLAYER_CONNECTING,
    PLAYER_BUFFERING,
    PLAYER_PLAYING,
    PLAYER_RETRYING,      // connection lost / failed, will retry automatically
} player_state_t;

typedef struct {
    player_state_t state;
    int buffer_pct;       // ring-buffer fill 0..100
    int kbps;             // measured network rate
    int sample_rate;
    int channels;
    char codec[8];        // "AAC" / "MP3" / ""
    char title[160];      // ICY StreamTitle (UTF-8), may be empty
    char error[48];       // last error, shown while RETRYING
    uint32_t underruns;
    uint32_t session;     // increments on every play/stop
} player_status_t;

esp_err_t player_init(void);
void player_play(const char *url);   // starts, or switches station
void player_stop(void);
void player_set_volume(uint8_t percent);
void player_get_status(player_status_t *out);
