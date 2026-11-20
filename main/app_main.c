// main/app_main.c — Passport Radio: Malaysian internet radio for the FoloToy AI Passport.
//
// Keys (one ADC ladder, one key at a time):
//   UP / DOWN click   previous / next station (switches immediately when playing)
//   OK click          play / stop
//   UP / DOWN long    volume +10 / -10
//   OK long           Wi-Fi setup (asks for confirmation); in setup: cancel (restart)
// Backlight dims after 20 s while playing and turns off after 60 s when stopped; the first
// key press after that only wakes the screen.
#include "app.h"
#include "bsp_audio.h"
#include "bsp_battery.h"
#include "bsp_button.h"
#include "bsp_display.h"
#include "bsp_i2c.h"
#include "player.h"
#include "settings.h"
#include "stations.h"
#include "ui.h"
#include "wifi_setup.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "radio";

#define DIM_AFTER_US   (20LL * 1000000)
#define OFF_AFTER_US   (60LL * 1000000)
#define BL_FULL        100
#define BL_DIM         12

typedef struct {
    bsp_btn_t btn;
    bsp_btn_ev_t ev;
} key_t_;

static QueueHandle_t s_keys;
static SemaphoreHandle_t s_lock;
static app_view_t s_view;
static int64_t s_last_key_us;
static bool s_started_playback;   // autoplay already triggered after Wi-Fi came up

void app_get_view(app_view_t *out) {
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_view;
    xSemaphoreGive(s_lock);
}

static void on_key(bsp_btn_t btn, bsp_btn_ev_t ev, void *user) {
    (void)user;
    if (ev != BSP_BTN_CLICK && ev != BSP_BTN_LONG) return;
    key_t_ k = { btn, ev };
    xQueueSend(s_keys, &k, 0);
}

static void play_current(void) {
    const station_t *st = stations_get(s_view.station);
    if (st) player_play(st->url);
}

static void change_station(int delta) {
    int n = stations_count();
    if (n == 0) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_view.station = (s_view.station + delta + n) % n;
    xSemaphoreGive(s_lock);
    settings_set_station(s_view.station);
    net_status_t ns;
    net_get_status(&ns);
    if (s_view.want_play && ns.state == NET_CONNECTED) play_current();
}

static void change_volume(int delta) {
    int v = s_view.volume + delta;
    v = v < 0 ? 0 : v > 100 ? 100 : v;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_view.volume = (uint8_t)v;
    xSemaphoreGive(s_lock);
    player_set_volume((uint8_t)v);
    settings_set_volume((uint8_t)v);
}

static void toggle_play(void) {
    bool play = !s_view.want_play;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_view.want_play = play;
    xSemaphoreGive(s_lock);
    settings_set_autoplay(play);
    net_status_t ns;
    net_get_status(&ns);
    if (!play) player_stop();
    else if (ns.state == NET_CONNECTED) play_current();
}

static void set_mode(app_mode_t m) {
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_view.mode = m;
    xSemaphoreGive(s_lock);
}

static void enter_setup(void) {
    player_stop();
    set_mode(MODE_SETUP);
    net_start_portal();
}

static void handle_key(const key_t_ *k) {
    bool was_off = s_view.backlight == 0;
    s_last_key_us = esp_timer_get_time();
    if (was_off) return;   // first press only wakes the screen

    switch (s_view.mode) {
    case MODE_RADIO:
        if (k->ev == BSP_BTN_CLICK) {
            if (k->btn == BSP_BTN_UP) change_station(-1);
            else if (k->btn == BSP_BTN_DOWN) change_station(+1);
            else toggle_play();
        } else {
            if (k->btn == BSP_BTN_UP) change_volume(+10);
            else if (k->btn == BSP_BTN_DOWN) change_volume(-10);
            else set_mode(MODE_CONFIRM_SETUP);
        }
        break;
    case MODE_CONFIRM_SETUP:
        if (k->ev == BSP_BTN_CLICK && k->btn == BSP_BTN_OK) enter_setup();
        else set_mode(MODE_RADIO);
        break;
    case MODE_SETUP:
        if (k->ev == BSP_BTN_LONG && k->btn == BSP_BTN_OK) esp_restart();
        break;
    }
}

static void update_backlight(void) {
    player_status_t p;
    player_get_status(&p);
    int64_t idle = esp_timer_get_time() - s_last_key_us;
    uint8_t bl = BL_FULL;
    if (s_view.mode == MODE_RADIO) {
        bool audio = p.state != PLAYER_IDLE;
        if (idle > DIM_AFTER_US) bl = BL_DIM;
        if (!audio && idle > OFF_AFTER_US) bl = 0;
    }
    if (bl != s_view.backlight) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_view.backlight = bl;
        xSemaphoreGive(s_lock);
    }
}

static void control_task(void *arg) {
    (void)arg;
    int64_t last_heap_log = 0;
    for (;;) {
        key_t_ k;
        if (xQueueReceive(s_keys, &k, pdMS_TO_TICKS(200)) == pdTRUE) handle_key(&k);
        update_backlight();

        // Autoplay once Wi-Fi is up (and again after a reconnect if the player gave up).
        net_status_t ns;
        net_get_status(&ns);
        if (s_view.mode == MODE_RADIO && s_view.want_play && ns.state == NET_CONNECTED && !s_started_playback) {
            s_started_playback = true;
            play_current();
        }

        int64_t now = esp_timer_get_time();
        if (now - last_heap_log > 30000000) {
            ESP_LOGI(TAG, "heap free %u, min %u, largest %u, ctl stack left %u", (unsigned)esp_get_free_heap_size(),
                     (unsigned)esp_get_minimum_free_heap_size(),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
                     (unsigned)uxTaskGetStackHighWaterMark(NULL));
            last_heap_log = now;
        }
    }
}

void app_main(void) {
    ESP_LOGI(TAG, "Passport Radio starting");
    s_lock = xSemaphoreCreateMutex();
    s_keys = xQueueCreate(8, sizeof(key_t_));

    ESP_ERROR_CHECK(settings_init());
    stations_load();
    s_view.station_count = stations_count();
    s_view.station = settings_get_station();
    if (s_view.station < 0 || s_view.station >= s_view.station_count) s_view.station = 0;
    s_view.volume = settings_get_volume();
    s_view.want_play = settings_get_autoplay();
    s_view.backlight = BL_FULL;
    s_last_key_us = esp_timer_get_time();

    bsp_i2c_init();
    if (bsp_display_init() != ESP_OK || !bsp_lvgl_init()) {
        ESP_LOGE(TAG, "display init failed");
        return;
    }
    bsp_display_backlight(BL_FULL);
    if (bsp_lvgl_lock(1000)) {
        ui_init();
        bsp_lvgl_unlock();
    }

    esp_err_t a = bsp_audio_init();
    if (a == ESP_OK) bsp_audio_set_volume(s_view.volume);
    esp_err_t b = bsp_battery_init();
    ESP_LOGI(TAG, "audio=%s battery=%s stations=%d", esp_err_to_name(a), esp_err_to_name(b),
             s_view.station_count);

    ESP_ERROR_CHECK(net_init());
    ESP_ERROR_CHECK(player_init());
    if (bsp_button_init(on_key, NULL) != ESP_OK) ESP_LOGE(TAG, "button init failed");

    if (net_start_sta() == ESP_ERR_NOT_FOUND) {
        ESP_LOGI(TAG, "no Wi-Fi saved, starting setup portal");
        set_mode(MODE_SETUP);
        net_start_portal();
    }
    xTaskCreate(control_task, "radio_ctl", 3072, NULL, 5, NULL);
}
