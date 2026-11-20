// main/wifi_setup.h — station connection and the phone setup portal.
#pragma once

#include "esp_err.h"
#include <stdbool.h>

typedef enum {
    NET_OFF = 0,
    NET_CONNECTING,
    NET_CONNECTED,
    NET_FAILED,        // still retrying in the background
    NET_PORTAL,        // setup hotspot running
} net_state_t;

typedef struct {
    net_state_t state;
    int rssi;
    char ip[16];
    char ssid[33];
    char ap_ssid[33];  // portal hotspot name
    bool time_synced;
} net_status_t;

esp_err_t net_init(void);
esp_err_t net_connect_saved(void);   // ESP_ERR_NOT_FOUND when no credentials are saved
esp_err_t net_start_portal(void);    // stops STA connection, starts AP + web page + DNS
void net_get_status(net_status_t *out);
