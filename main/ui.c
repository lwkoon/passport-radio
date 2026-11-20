// main/ui.c
#include "ui.h"
#include "app.h"
#include "bsp_battery.h"
#include "bsp_display.h"
#include "player.h"
#include "stations.h"
#include "wifi_setup.h"

#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

#define C_BG     0x0E0F13
#define C_PANEL  0x1B1D24
#define C_TEXT   0xF2F2F2
#define C_DIM    0x8A8F98
#define C_ACCENT 0xFF5A36
#define C_OK     0x3DDC84
#define C_WARN   0xFFB020

#define EQ_BARS 9

static lv_obj_t *s_radio, *s_setup;
static lv_obj_t *s_clock, *s_net, *s_batt;
static lv_obj_t *s_tag, *s_index, *s_name, *s_title, *s_status, *s_buf, *s_vol_bar, *s_vol_txt, *s_hint;
static lv_obj_t *s_eq[EQ_BARS];
static lv_obj_t *s_confirm;
static lv_obj_t *s_qr, *s_ap_name, *s_setup_hint;
static int s_eq_h[EQ_BARS];

static uint32_t s_shown_session = UINT32_MAX;
static int s_shown_station = -1;
static char s_shown_title[160] = "\x01";
static int s_batt_pct = -2;
static int64_t s_batt_t;
static uint8_t s_backlight = 255;

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, uint32_t color) {
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    return l;
}

static lv_obj_t *screen(void) {
    lv_obj_t *s = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(s, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s, LV_OBJ_FLAG_SCROLLABLE);
    return s;
}

static void build_radio(void) {
    s_radio = screen();

    s_clock = label(s_radio, &lv_font_montserrat_14, C_TEXT);
    lv_obj_align(s_clock, LV_ALIGN_TOP_LEFT, 36, 14);
    s_batt = label(s_radio, &lv_font_montserrat_14, C_TEXT);
    lv_obj_align(s_batt, LV_ALIGN_TOP_RIGHT, -34, 14);
    s_net = label(s_radio, &lv_font_montserrat_14, C_DIM);
    lv_obj_align(s_net, LV_ALIGN_TOP_RIGHT, -82, 14);

    s_tag = label(s_radio, &font_cjk_16, C_BG);
    lv_obj_set_style_bg_color(s_tag, lv_color_hex(C_ACCENT), 0);
    lv_obj_set_style_bg_opa(s_tag, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_tag, 6, 0);
    lv_obj_set_style_pad_hor(s_tag, 8, 0);
    lv_obj_set_style_pad_ver(s_tag, 1, 0);
    lv_obj_align(s_tag, LV_ALIGN_TOP_LEFT, 22, 44);
    s_index = label(s_radio, &lv_font_montserrat_14, C_DIM);
    lv_obj_align(s_index, LV_ALIGN_TOP_RIGHT, -22, 47);

    s_name = label(s_radio, &lv_font_montserrat_28, C_TEXT);
    lv_obj_set_width(s_name, 216);
    lv_label_set_long_mode(s_name, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_align(s_name, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_name, LV_ALIGN_TOP_MID, 0, 76);

    for (int i = 0; i < EQ_BARS; i++) {
        lv_obj_t *b = lv_obj_create(s_radio);
        lv_obj_remove_style_all(b);
        lv_obj_set_style_bg_color(b, lv_color_hex(C_ACCENT), 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(b, 3, 0);
        lv_obj_set_size(b, 12, 4);
        lv_obj_align(b, LV_ALIGN_TOP_LEFT, 42 + i * 18, 170 - 4);
        s_eq[i] = b;
        s_eq_h[i] = 4;
    }

    s_title = label(s_radio, &font_cjk_16, C_TEXT);
    lv_obj_set_width(s_title, 200);
    lv_label_set_long_mode(s_title, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
    lv_obj_set_style_text_align(s_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_title, LV_ALIGN_TOP_MID, 0, 182);

    s_status = label(s_radio, &lv_font_montserrat_14, C_DIM);
    lv_obj_set_width(s_status, 210);
    lv_label_set_long_mode(s_status, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_align(s_status, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_status, LV_ALIGN_TOP_MID, 0, 210);

    s_buf = lv_bar_create(s_radio);
    lv_obj_set_size(s_buf, 170, 4);
    lv_obj_align(s_buf, LV_ALIGN_TOP_MID, 0, 234);
    lv_obj_set_style_bg_color(s_buf, lv_color_hex(C_PANEL), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_buf, lv_color_hex(C_DIM), LV_PART_INDICATOR);

    lv_obj_t *vi = label(s_radio, &lv_font_montserrat_14, C_DIM);
    lv_label_set_text(vi, LV_SYMBOL_VOLUME_MAX);
    lv_obj_align(vi, LV_ALIGN_TOP_LEFT, 30, 252);
    s_vol_bar = lv_bar_create(s_radio);
    lv_obj_set_size(s_vol_bar, 130, 6);
    lv_obj_align(s_vol_bar, LV_ALIGN_TOP_LEFT, 56, 258);
    lv_obj_set_style_bg_color(s_vol_bar, lv_color_hex(C_PANEL), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_vol_bar, lv_color_hex(C_TEXT), LV_PART_INDICATOR);
    s_vol_txt = label(s_radio, &lv_font_montserrat_14, C_DIM);
    lv_obj_align(s_vol_txt, LV_ALIGN_TOP_RIGHT, -26, 252);

    s_hint = label(s_radio, &lv_font_montserrat_12, C_DIM);
    lv_label_set_text(s_hint, LV_SYMBOL_UP LV_SYMBOL_DOWN " station   OK play/stop\nhold " LV_SYMBOL_UP LV_SYMBOL_DOWN
                              " volume   hold OK setup");
    lv_obj_set_style_text_align(s_hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_hint, LV_ALIGN_TOP_MID, 0, 276);

    s_confirm = lv_obj_create(s_radio);
    lv_obj_set_size(s_confirm, 200, 120);
    lv_obj_center(s_confirm);
    lv_obj_set_style_bg_color(s_confirm, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_border_color(s_confirm, lv_color_hex(C_ACCENT), 0);
    lv_obj_set_style_border_width(s_confirm, 2, 0);
    lv_obj_set_style_radius(s_confirm, 14, 0);
    lv_obj_remove_flag(s_confirm, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *ct = label(s_confirm, &lv_font_montserrat_20, C_TEXT);
    lv_label_set_text(ct, "Wi-Fi setup?");
    lv_obj_align(ct, LV_ALIGN_TOP_MID, 0, 6);
    lv_obj_t *cs = label(s_confirm, &lv_font_montserrat_14, C_DIM);
    lv_label_set_text(cs, "OK = yes\n" LV_SYMBOL_UP " / " LV_SYMBOL_DOWN " = cancel");
    lv_obj_set_style_text_align(cs, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(cs, LV_ALIGN_BOTTOM_MID, 0, -6);
    lv_obj_add_flag(s_confirm, LV_OBJ_FLAG_HIDDEN);
}

static void build_setup(void) {
    s_setup = screen();
    lv_obj_t *t = label(s_setup, &lv_font_montserrat_20, C_TEXT);
    lv_label_set_text(t, LV_SYMBOL_WIFI "  Wi-Fi setup");
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 16);

    s_qr = lv_qrcode_create(s_setup);
    lv_qrcode_set_size(s_qr, 130);
    lv_qrcode_set_dark_color(s_qr, lv_color_hex(0x000000));
    lv_qrcode_set_light_color(s_qr, lv_color_hex(0xFFFFFF));
    lv_obj_set_style_border_color(s_qr, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_width(s_qr, 14, 0);   // quiet zone: phone scanners need it
    lv_obj_align(s_qr, LV_ALIGN_TOP_MID, 0, 48);

    lv_obj_t *l1 = label(s_setup, &lv_font_montserrat_14, C_DIM);
    lv_label_set_text(l1, "1. Scan, or join Wi-Fi:");
    lv_obj_align(l1, LV_ALIGN_TOP_MID, 0, 208);
    s_ap_name = label(s_setup, &lv_font_montserrat_14, C_ACCENT);
    lv_obj_align(s_ap_name, LV_ALIGN_TOP_MID, 0, 224);
    lv_obj_t *pw = label(s_setup, &lv_font_montserrat_14, C_TEXT);
    lv_label_set_text(pw, "password: " NET_PORTAL_PASS);
    lv_obj_align(pw, LV_ALIGN_TOP_MID, 0, 241);
    lv_obj_t *l2 = label(s_setup, &lv_font_montserrat_14, C_DIM);
    lv_label_set_text(l2, "2. Open http://192.168.4.1");
    lv_obj_set_style_text_align(l2, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(l2, LV_ALIGN_TOP_MID, 0, 263);
    s_setup_hint = label(s_setup, &lv_font_montserrat_12, C_DIM);
    lv_label_set_text(s_setup_hint, "hold OK to cancel");
    lv_obj_align(s_setup_hint, LV_ALIGN_TOP_MID, 0, 290);
}

static const char *state_text(const player_status_t *p, bool want_play, char *buf, size_t cap) {
    switch (p->state) {
    case PLAYER_IDLE: return want_play ? "Waiting for Wi-Fi..." : "Stopped  -  press OK to play";
    case PLAYER_CONNECTING: return "Connecting...";
    case PLAYER_BUFFERING: snprintf(buf, cap, "Buffering %d%%", p->buffer_pct); return buf;
    case PLAYER_PLAYING:
        snprintf(buf, cap, LV_SYMBOL_PLAY " %s  %d.%d kHz  %d kbps", p->codec, p->sample_rate / 1000,
                 (p->sample_rate % 1000) / 100, p->kbps);
        return buf;
    case PLAYER_RETRYING: snprintf(buf, cap, LV_SYMBOL_WARNING " %s, retrying", p->error); return buf;
    }
    return "";
}

static void refresh(lv_timer_t *t) {
    (void)t;
    app_view_t v;
    app_get_view(&v);
    player_status_t p;
    player_get_status(&p);
    net_status_t n;
    net_get_status(&n);

    if (v.backlight != s_backlight) {
        bsp_display_backlight(v.backlight);
        s_backlight = v.backlight;
    }

    if (v.mode == MODE_SETUP) {
        if (lv_screen_active() != s_setup) lv_screen_load(s_setup);
        // The hotspot gets its name a few seconds after the mode switch (it scans first):
        // only draw the QR once the name is known, and redraw if it changes.
        static char shown_ap[33];
        if (n.ap_ssid[0] && strcmp(n.ap_ssid, shown_ap) != 0) {
            char qr[96];
            snprintf(qr, sizeof(qr), "WIFI:S:%s;T:WPA;P:%s;;", n.ap_ssid, NET_PORTAL_PASS);
            lv_qrcode_update(s_qr, qr, strlen(qr));
            lv_obj_set_style_opa(s_qr, LV_OPA_COVER, 0);
            lv_label_set_text(s_ap_name, n.ap_ssid);
            snprintf(shown_ap, sizeof(shown_ap), "%s", n.ap_ssid);
            ESP_LOGI("ui", "setup QR: %s", qr);
        } else if (!shown_ap[0]) {
            lv_obj_set_style_opa(s_qr, LV_OPA_TRANSP, 0);
            lv_label_set_text(s_ap_name, "starting hotspot...");
        }
        return;
    }
    if (lv_screen_active() != s_radio) lv_screen_load(s_radio);
    if (v.mode == MODE_CONFIRM_SETUP) lv_obj_remove_flag(s_confirm, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_confirm, LV_OBJ_FLAG_HIDDEN);

    // top bar
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    if (n.time_synced) lv_label_set_text_fmt(s_clock, "%02d:%02d", tm.tm_hour, tm.tm_min);
    else lv_label_set_text(s_clock, "--:--");
    lv_label_set_text(s_net, LV_SYMBOL_WIFI);
    if (n.state == NET_CONNECTED) {
        lv_obj_set_style_text_color(s_net, lv_color_hex(n.rssi > -67 ? C_OK : C_WARN), 0);
    } else {
        lv_obj_set_style_text_color(s_net, lv_color_hex(n.state == NET_NO_NETWORK ? 0xE04040 : C_DIM), 0);
    }
    int64_t us = esp_timer_get_time();
    if (s_batt_pct == -2 || us - s_batt_t > 15000000) {
        s_batt_pct = bsp_battery_soc();
        s_batt_t = us;
        if (s_batt_pct < 0) lv_label_set_text(s_batt, "");
        else {
            const char *sym = s_batt_pct > 80 ? LV_SYMBOL_BATTERY_FULL : s_batt_pct > 55 ? LV_SYMBOL_BATTERY_3
                            : s_batt_pct > 30 ? LV_SYMBOL_BATTERY_2 : s_batt_pct > 10 ? LV_SYMBOL_BATTERY_1
                            : LV_SYMBOL_BATTERY_EMPTY;
            lv_label_set_text_fmt(s_batt, "%s %d%%", sym, s_batt_pct);
        }
    }

    // station
    if (v.station != s_shown_station) {
        const station_t *st = stations_get(v.station);
        lv_label_set_text(s_name, st ? st->name : "No stations");
        lv_label_set_text(s_tag, st ? st->tag : "");
        lv_label_set_text_fmt(s_index, "%02d / %02d", v.station + 1, v.station_count);
        s_shown_station = v.station;
    }

    // now playing title (only rewrite on change, so the scroll animation keeps running)
    const char *title = p.title[0] ? p.title : (n.state == NET_CONNECTED || p.state != PLAYER_IDLE ? "" : n.ssid);
    if (p.session != s_shown_session || strcmp(title, s_shown_title) != 0) {
        snprintf(s_shown_title, sizeof(s_shown_title), "%s", title);
        lv_label_set_text(s_title, title);
        s_shown_session = p.session;
    }

    char buf[64];
    const char *stxt;
    if (n.state == NET_SEARCHING || n.state == NET_OFF) stxt = "Searching Wi-Fi...";
    else if (n.state == NET_CONNECTING) {
        snprintf(buf, sizeof(buf), "Joining %s...", n.ssid);
        stxt = buf;
    } else if (n.state == NET_NO_NETWORK) stxt = LV_SYMBOL_WARNING " No saved Wi-Fi here - hold OK";
    else stxt = state_text(&p, v.want_play, buf, sizeof(buf));
    lv_label_set_text(s_status, stxt);
    lv_obj_set_style_text_color(s_status, lv_color_hex(p.state == PLAYER_PLAYING ? C_TEXT
                                     : p.state == PLAYER_RETRYING || n.state == NET_NO_NETWORK ? C_WARN : C_DIM), 0);

    lv_bar_set_value(s_buf, p.buffer_pct, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_buf, lv_color_hex(p.buffer_pct > 25 ? C_DIM : C_WARN), LV_PART_INDICATOR);
    lv_bar_set_value(s_vol_bar, v.volume, LV_ANIM_OFF);
    lv_label_set_text_fmt(s_vol_txt, "%d", v.volume);

    // equalizer: random walk while audio plays, flat otherwise
    bool live = p.state == PLAYER_PLAYING && v.backlight > 0;
    for (int i = 0; i < EQ_BARS; i++) {
        int target = live ? 6 + (int)(esp_random() % 46) : 4;
        s_eq_h[i] += (target - s_eq_h[i]) / 2;
        if (!live && s_eq_h[i] > 4) s_eq_h[i]--;
        if (s_eq_h[i] < 4) s_eq_h[i] = 4;
        lv_obj_set_height(s_eq[i], s_eq_h[i]);
        lv_obj_set_y(s_eq[i], 170 - s_eq_h[i]);
    }
}

void ui_init(void) {
    build_radio();
    build_setup();
    lv_screen_load(s_radio);
    lv_timer_create(refresh, 120, NULL);
}
