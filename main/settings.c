// main/settings.c — small NVS wrapper. Every setter commits immediately; values change
// only on user key presses or the setup page, so flash wear is negligible.
#include "settings.h"

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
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

bool settings_get_wifi(char ssid[SETTINGS_SSID_MAX + 1], char pass[SETTINGS_PASS_MAX + 1]) {
    if (!get_str("ssid", ssid, SETTINGS_SSID_MAX + 1) || ssid[0] == '\0') return false;
    get_str("pass", pass, SETTINGS_PASS_MAX + 1);
    return true;
}

esp_err_t settings_set_wifi(const char *ssid, const char *pass) {
    esp_err_t err = set_str("ssid", ssid);
    if (err == ESP_OK) err = set_str("pass", pass);
    return err;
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
