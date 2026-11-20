// main/stations.h — built-in Malaysian stations plus user stations from the setup page.
#pragma once

#define STATION_NAME_MAX 32
#define STATION_TAG_MAX  16
#define STATION_URL_MAX  160
#define STATIONS_MAX     30

typedef struct {
    char name[STATION_NAME_MAX];
    char tag[STATION_TAG_MAX];   // language / group label shown on screen
    char url[STATION_URL_MAX];   // plain http:// only (no PSRAM -> no TLS budget)
} station_t;

// Rebuilds the list: built-ins first, then valid lines from settings_get_custom().
void stations_load(void);
int stations_count(void);
const station_t *stations_get(int index);
int stations_builtin_count(void);
