// main/settings.h — persistent settings in NVS (namespace "radio").
#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SETTINGS_SSID_MAX   32
#define SETTINGS_PASS_MAX   64
#define SETTINGS_CUSTOM_MAX 1536   // "Name|http://url" lines for user stations

esp_err_t settings_init(void);

bool settings_get_wifi(char ssid[SETTINGS_SSID_MAX + 1], char pass[SETTINGS_PASS_MAX + 1]);
esp_err_t settings_set_wifi(const char *ssid, const char *pass);

uint8_t settings_get_volume(void);
void settings_set_volume(uint8_t volume);

int settings_get_station(void);
void settings_set_station(int index);

bool settings_get_autoplay(void);
void settings_set_autoplay(bool on);

// Copies the custom station text (may be empty). Returns its length.
size_t settings_get_custom(char *buf, size_t len);
esp_err_t settings_set_custom(const char *text);
