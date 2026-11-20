// main/settings.h — persistent settings in NVS (namespace "radio").
#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SETTINGS_SSID_MAX   32
#define SETTINGS_PASS_MAX   64
#define SETTINGS_NET_MAX    5      // saved Wi-Fi networks (home, office, hotspot, ...)
#define SETTINGS_CUSTOM_MAX 1536   // "Name|http://url" lines for user stations

typedef struct {
    char ssid[SETTINGS_SSID_MAX + 1];
    char pass[SETTINGS_PASS_MAX + 1];
} saved_net_t;

esp_err_t settings_init(void);

// Saved networks, most recently added first. Returns the count (0..SETTINGS_NET_MAX).
int settings_get_networks(saved_net_t out[SETTINGS_NET_MAX]);
// Adds or updates a network and moves it to the front; drops the oldest when full.
// An empty password keeps the stored one if the network is already saved.
esp_err_t settings_add_network(const char *ssid, const char *pass);
esp_err_t settings_remove_network(const char *ssid);

uint8_t settings_get_volume(void);
void settings_set_volume(uint8_t volume);

int settings_get_station(void);
void settings_set_station(int index);

bool settings_get_autoplay(void);
void settings_set_autoplay(bool on);

// Copies the custom station text (may be empty). Returns its length.
size_t settings_get_custom(char *buf, size_t len);
esp_err_t settings_set_custom(const char *text);
