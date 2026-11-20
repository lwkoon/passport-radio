// main/wifi_setup.h — multi-network station connection and the phone setup portal.
#pragma once

#include "esp_err.h"
#include <stdbool.h>

typedef enum {
    NET_OFF = 0,
    NET_SEARCHING,     // scanning for a saved network
    NET_CONNECTING,    // joining `ssid`
    NET_CONNECTED,
    NET_NO_NETWORK,    // no saved network in range / all failed; retrying in background
    NET_PORTAL,        // setup hotspot running
} net_state_t;

typedef struct {
    net_state_t state;
    int rssi;
    char ip[16];
    char ssid[33];     // network being joined / joined
    char ap_ssid[33];  // portal hotspot name
    int saved;         // number of saved networks
    bool time_synced;
} net_status_t;

// Setup hotspot password (WPA2). An open hotspot's "T:nopass" QR is rejected by some
// phone scanners (Xiaomi), while every scanner accepts "T:WPA".
#define NET_PORTAL_PASS "passport"

esp_err_t net_init(void);
// Starts the connection manager: scan, join the strongest saved network in range, and
// re-scan whenever the link drops. ESP_ERR_NOT_FOUND when no network is saved.
esp_err_t net_start_sta(void);
esp_err_t net_start_portal(void);    // stops STA connection, starts AP + web page + DNS
void net_get_status(net_status_t *out);
