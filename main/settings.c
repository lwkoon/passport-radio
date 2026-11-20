// main/settings.c — small NVS wrapper. Every setter commits immediately; values change
// only on user key presses or the setup page, so flash wear is negligible.
#include "settings.h"

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include <stdio.h>
#include <string.h>

static const char *TAG = "settings";
static const char *NS = "radio";

esp_err_t settings_init(void) {
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        // The partition holds data from a different firmware layout: start clean.
        ESP_LOGW(TAG, "NVS unusable (%s), erasing", esp_err_to_name(err));
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    return err;
}

static bool get_str(const char *key, char *out, size_t len) {
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return false;
    size_t n = len;
    esp_err_t err = nvs_get_str(h, key, out, &n);
    nvs_close(h);
    if (err != ESP_OK) out[0] = '\0';
    return err == ESP_OK;
}

static esp_err_t set_str(const char *key, const char *val) {
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_str(h, key, val);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

static int32_t get_i32(const char *key, int32_t def) {
    nvs_handle_t h;
    int32_t v = def;
    if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_i32(h, key, &v) != ESP_OK) v = def;
        nvs_close(h);
    }
    return v;
}

static void set_i32(const char *key, int32_t v) {
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return;
    if (nvs_set_i32(h, key, v) == ESP_OK) nvs_commit(h);
    nvs_close(h);
}

// Networks are stored as one blob "nets" (saved_net_t[SETTINGS_NET_MAX], unused = empty ssid).
// v0.1.0 stored a single network under "ssid"/"pass"; it is migrated on first read.
static esp_err_t store_nets(const saved_net_t nets[SETTINGS_NET_MAX]);

static int load_nets(saved_net_t nets[SETTINGS_NET_MAX]) {
    memset(nets, 0, sizeof(saved_net_t) * SETTINGS_NET_MAX);
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(saved_net_t) * SETTINGS_NET_MAX;
        esp_err_t err = nvs_get_blob(h, "nets", nets, &len);
        nvs_close(h);
        if (err == ESP_OK && len == sizeof(saved_net_t) * SETTINGS_NET_MAX) {
            int n = 0;
            for (int i = 0; i < SETTINGS_NET_MAX; i++) {
                nets[i].ssid[SETTINGS_SSID_MAX] = nets[i].pass[SETTINGS_PASS_MAX] = '\0';
                if (nets[i].ssid[0]) nets[n++] = nets[i];
            }
            for (int i = n; i < SETTINGS_NET_MAX; i++) memset(&nets[i], 0, sizeof(nets[i]));
            return n;
        }
        memset(nets, 0, sizeof(saved_net_t) * SETTINGS_NET_MAX);
    }
    if (get_str("ssid", nets[0].ssid, sizeof(nets[0].ssid)) && nets[0].ssid[0]) {
        get_str("pass", nets[0].pass, sizeof(nets[0].pass));
        ESP_LOGI(TAG, "migrating single network \"%s\"", nets[0].ssid);
        store_nets(nets);
        return 1;
    }
    nets[0].ssid[0] = '\0';
    return 0;
}

static esp_err_t store_nets(const saved_net_t nets[SETTINGS_NET_MAX]) {
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_blob(h, "nets", nets, sizeof(saved_net_t) * SETTINGS_NET_MAX);
    if (err == ESP_OK) {
        nvs_erase_key(h, "ssid");   // legacy keys, already migrated
        nvs_erase_key(h, "pass");
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

int settings_get_networks(saved_net_t out[SETTINGS_NET_MAX]) { return load_nets(out); }

esp_err_t settings_add_network(const char *ssid, const char *pass) {
    if (!ssid || !ssid[0] || strlen(ssid) > SETTINGS_SSID_MAX || strlen(pass) > SETTINGS_PASS_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    saved_net_t old[SETTINGS_NET_MAX], nets[SETTINGS_NET_MAX];
    int n = load_nets(old);
    memset(nets, 0, sizeof(nets));
    snprintf(nets[0].ssid, sizeof(nets[0].ssid), "%s", ssid);
    snprintf(nets[0].pass, sizeof(nets[0].pass), "%s", pass);
    int k = 1;
    for (int i = 0; i < n && k < SETTINGS_NET_MAX; i++) {
        if (strcmp(old[i].ssid, ssid) == 0) {
            if (!pass[0]) snprintf(nets[0].pass, sizeof(nets[0].pass), "%s", old[i].pass);
            continue;
        }
        nets[k++] = old[i];
    }
    return store_nets(nets);
}

esp_err_t settings_remove_network(const char *ssid) {
    saved_net_t old[SETTINGS_NET_MAX], nets[SETTINGS_NET_MAX];
    int n = load_nets(old);
    memset(nets, 0, sizeof(nets));
    int k = 0;
    for (int i = 0; i < n; i++) {
        if (strcmp(old[i].ssid, ssid) != 0) nets[k++] = old[i];
    }
    return store_nets(nets);
}

uint8_t settings_get_volume(void) {
    int32_t v = get_i32("vol", 60);
    return (uint8_t)(v < 0 ? 0 : v > 100 ? 100 : v);
}
void settings_set_volume(uint8_t volume) { set_i32("vol", volume); }

int settings_get_station(void) { return (int)get_i32("sta", 0); }
void settings_set_station(int index) { set_i32("sta", index); }

bool settings_get_autoplay(void) { return get_i32("auto", 1) != 0; }
void settings_set_autoplay(bool on) { set_i32("auto", on ? 1 : 0); }

size_t settings_get_custom(char *buf, size_t len) {
    if (!get_str("custom", buf, len)) buf[0] = '\0';
    return strlen(buf);
}
esp_err_t settings_set_custom(const char *text) { return set_str("custom", text); }
