// main/wifi_setup.c
//
// Normal mode: a manager task scans, joins the strongest *saved* network in range (up to
//              SETTINGS_NET_MAX: home, office, phone hotspot...), and re-scans whenever the
//              link drops. SNTP keeps the clock (Malaysia, UTC+8).
// Setup mode : open hotspot "PassportRadio-XXXX" + captive DNS + web page at 192.168.4.1
//              to add/remove networks and edit custom stations. Saving restarts.
#include "wifi_setup.h"
#include "settings.h"

#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const char *TAG = "net";

#define SCAN_MAX        20
#define JOIN_TIMEOUT_MS 15000
#define RESCAN_IDLE_MS  10000

#define BIT_GOT_IP  BIT0
#define BIT_FAILED  BIT1

static SemaphoreHandle_t s_lock;
static EventGroupHandle_t s_ev;
static TaskHandle_t s_mgr;
static net_status_t s_st;
static esp_netif_t *s_sta, *s_ap;
static volatile bool s_portal;
static httpd_handle_t s_httpd;
static wifi_ap_record_t *s_scan;
static uint16_t s_scan_n;

static void set_state(net_state_t st, const char *ssid) {
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_st.state = st;
    if (ssid) snprintf(s_st.ssid, sizeof(s_st.ssid), "%s", ssid);
    xSemaphoreGive(s_lock);
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED && !s_portal) {
        wifi_event_sta_disconnected_t *d = data;
        ESP_LOGW(TAG, "disconnected from \"%.*s\", reason %d", d->ssid_len, (char *)d->ssid, d->reason);
        xEventGroupClearBits(s_ev, BIT_GOT_IP);
        xEventGroupSetBits(s_ev, BIT_FAILED);
        if (s_mgr) xTaskNotifyGive(s_mgr);   // wake the manager if it was idling connected
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        snprintf(s_st.ip, sizeof(s_st.ip), IPSTR, IP2STR(&e->ip_info.ip));
        xSemaphoreGive(s_lock);
        xEventGroupSetBits(s_ev, BIT_GOT_IP);
        static bool sntp_started;
        if (!sntp_started) {
            esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
            esp_netif_sntp_init(&cfg);
            sntp_started = true;
        }
    }
}

esp_err_t net_init(void) {
    s_lock = xSemaphoreCreateMutex();
    s_ev = xEventGroupCreate();
    if (!s_lock || !s_ev) return ESP_ERR_NO_MEM;
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    setenv("TZ", "MYT-8", 1);
    tzset();
    s_sta = esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL));
    return ESP_OK;
}

// ------------------------------------------------------------------ connection manager
// Scans once; fills `order` with indices into `nets`, strongest seen first. Returns count.
static int scan_known(const saved_net_t *nets, int n, int order[SETTINGS_NET_MAX]) {
    int rssi[SETTINGS_NET_MAX];
    for (int i = 0; i < n; i++) rssi[i] = -1000;
    wifi_scan_config_t sc = { .show_hidden = false };
    if (esp_wifi_scan_start(&sc, true) == ESP_OK) {
        uint16_t cnt = SCAN_MAX;
        wifi_ap_record_t *rec = calloc(cnt, sizeof(wifi_ap_record_t));
        if (rec && esp_wifi_scan_get_ap_records(&cnt, rec) == ESP_OK) {
            for (int r = 0; r < cnt; r++) {
                for (int i = 0; i < n; i++) {
                    if (strcmp((char *)rec[r].ssid, nets[i].ssid) == 0 && rec[r].rssi > rssi[i]) {
                        rssi[i] = rec[r].rssi;
                    }
                }
            }
        } else {
            esp_wifi_clear_ap_list();
        }
        free(rec);
    }
    int k = 0;
    for (int i = 0; i < n; i++) if (rssi[i] > -1000) order[k++] = i;
    for (int a = 0; a < k; a++)            // tiny selection sort by RSSI
        for (int b = a + 1; b < k; b++)
            if (rssi[order[b]] > rssi[order[a]]) { int t = order[a]; order[a] = order[b]; order[b] = t; }
    for (int i = 0; i < k; i++) ESP_LOGI(TAG, "in range: \"%s\" %d dBm", nets[order[i]].ssid, rssi[order[i]]);
    return k;
}

static bool join(const saved_net_t *net) {
    wifi_config_t wc = { 0 };
    memcpy(wc.sta.ssid, net->ssid, strlen(net->ssid));
    memcpy(wc.sta.password, net->pass, strlen(net->pass));
    wc.sta.threshold.authmode = net->pass[0] ? WIFI_AUTH_WEP : WIFI_AUTH_OPEN;
    wc.sta.pmf_cfg.capable = true;
    set_state(NET_CONNECTING, net->ssid);
    ESP_LOGI(TAG, "joining \"%s\"", net->ssid);
    xEventGroupClearBits(s_ev, BIT_GOT_IP | BIT_FAILED);
    esp_wifi_set_config(WIFI_IF_STA, &wc);
    // A wrong password or a weak signal often fails once and works on the next try.
    for (int attempt = 0; attempt < 3 && !s_portal; attempt++) {
        xEventGroupClearBits(s_ev, BIT_FAILED);
        if (esp_wifi_connect() != ESP_OK) break;
        EventBits_t b = xEventGroupWaitBits(s_ev, BIT_GOT_IP | BIT_FAILED, pdFALSE, pdFALSE,
                                            pdMS_TO_TICKS(JOIN_TIMEOUT_MS));
        if (b & BIT_GOT_IP) return true;
        esp_wifi_disconnect();
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    ESP_LOGW(TAG, "could not join \"%s\"", net->ssid);
    return false;
}

static void mgr_task(void *arg) {
    (void)arg;
    saved_net_t *nets = malloc(sizeof(saved_net_t) * SETTINGS_NET_MAX);
    if (!nets) vTaskDelete(NULL);
    for (;;) {
        if (s_portal) { vTaskDelete(NULL); }
        if (xEventGroupGetBits(s_ev) & BIT_GOT_IP) {
            set_state(NET_CONNECTED, NULL);
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);       // until the link drops
            if (s_portal) continue;
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        int n = settings_get_networks(nets);
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_st.saved = n;
        xSemaphoreGive(s_lock);
        set_state(NET_SEARCHING, "");
        int order[SETTINGS_NET_MAX];
        int k = scan_known(nets, n, order);
        bool ok = false;
        for (int i = 0; i < k && !ok && !s_portal; i++) ok = join(&nets[order[i]]);
        if (ok) {
            ESP_LOGI(TAG, "connected to \"%s\", IP %s", s_st.ssid, s_st.ip);
            continue;
        }
        set_state(NET_NO_NETWORK, "");
        ESP_LOGW(TAG, "no saved network reachable (%d saved, %d in range); retry in %d s", n, k,
                 RESCAN_IDLE_MS / 1000);
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(RESCAN_IDLE_MS));
    }
}

esp_err_t net_start_sta(void) {
    saved_net_t *nets = malloc(sizeof(saved_net_t) * SETTINGS_NET_MAX);
    if (!nets) return ESP_ERR_NO_MEM;
    int n = settings_get_networks(nets);
    free(nets);
    if (n == 0) return ESP_ERR_NOT_FOUND;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_st.saved = n;
    s_st.state = NET_SEARCHING;
    xSemaphoreGive(s_lock);
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);   // sleep between beacons; streaming still flows
    if (xTaskCreate(mgr_task, "net_mgr", 3072, NULL, 4, &s_mgr) != pdPASS) return ESP_ERR_NO_MEM;
    return ESP_OK;
}

void net_get_status(net_status_t *out) {
    if (!s_lock) {   // UI may poll before net_init()
        memset(out, 0, sizeof(*out));
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_st.state == NET_CONNECTED) {
        wifi_ap_record_t ap;
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) s_st.rssi = ap.rssi;
        s_st.time_synced = time(NULL) > 1700000000;
    }
    *out = s_st;
    xSemaphoreGive(s_lock);
}

// ------------------------------------------------------------------ captive DNS
static void dns_task(void *arg) {
    (void)arg;
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in addr = { .sin_family = AF_INET, .sin_port = htons(53), .sin_addr.s_addr = htonl(INADDR_ANY) };
    if (sock < 0 || bind(sock, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        ESP_LOGE(TAG, "dns bind failed");
        vTaskDelete(NULL);
    }
    uint8_t buf[512];
    for (;;) {
        struct sockaddr_in from;
        socklen_t fl = sizeof(from);
        int n = recvfrom(sock, buf, sizeof(buf) - 16, 0, (struct sockaddr *)&from, &fl);
        if (n < 12) continue;
        // Answer every A query with 192.168.4.1 so the phone shows the sign-in page.
        int q = 12;
        while (q < n && buf[q]) q += buf[q] + 1;
        q += 5;   // zero label + QTYPE + QCLASS
        if (q > n) continue;
        buf[2] = 0x81; buf[3] = 0x80;          // response, no error
        buf[6] = 0; buf[7] = 1;                // one answer
        buf[8] = buf[9] = buf[10] = buf[11] = 0;
        uint8_t ans[16] = { 0xC0, 0x0C, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 192, 168, 4, 1 };
        memcpy(buf + q, ans, sizeof(ans));
        sendto(sock, buf, q + sizeof(ans), 0, (struct sockaddr *)&from, fl);
    }
}

// ------------------------------------------------------------------ web page
static void url_decode(char *s) {
    char *o = s;
    for (; *s; s++) {
        if (*s == '+') *o++ = ' ';
        else if (*s == '%' && s[1] && s[2]) {
            char h[3] = { s[1], s[2], 0 };
            *o++ = (char)strtol(h, NULL, 16);
            s += 2;
        } else *o++ = *s;
    }
    *o = '\0';
}

// Finds the `nth` occurrence of form field `key` in an urlencoded body; decodes into out.
static bool form_get_nth(const char *body, const char *key, int nth, char *out, size_t cap) {
    size_t kl = strlen(key);
    out[0] = '\0';
    for (const char *p = body; p && *p;) {
        if (strncmp(p, key, kl) == 0 && p[kl] == '=' && nth-- == 0) {
            const char *v = p + kl + 1;
            size_t n = strcspn(v, "&");
            if (n >= cap) n = cap - 1;
            memcpy(out, v, n);
            out[n] = '\0';
            url_decode(out);
            return true;
        }
        p = strchr(p, '&');
        if (p) p++;
    }
    return false;
}

static void form_get(const char *body, const char *key, char *out, size_t cap) {
    form_get_nth(body, key, 0, out, cap);
}

static void send_escaped(httpd_req_t *req, const char *s) {
    char tmp[2] = { 0 };
    for (; *s; s++) {
        const char *rep = *s == '<' ? "&lt;" : *s == '>' ? "&gt;" : *s == '&' ? "&amp;" : *s == '"' ? "&quot;" : NULL;
        if (rep) httpd_resp_sendstr_chunk(req, rep);
        else { tmp[0] = *s; httpd_resp_sendstr_chunk(req, tmp); }
    }
}

static const char PAGE_HEAD[] =
    "<!doctype html><html><head><meta charset=utf-8>"
    "<meta name=viewport content='width=device-width,initial-scale=1'><title>Passport Radio</title>"
    "<style>body{font-family:system-ui,sans-serif;background:#111;color:#eee;margin:0;padding:16px}"
    "h1{font-size:22px;margin:0 0 12px}h2{font-size:17px;margin:22px 0 6px;color:#ff8a66}"
    "label{display:block;margin:12px 0 4px;color:#aaa}"
    "input,select,textarea{width:100%;box-sizing:border-box;padding:10px;font-size:16px;border-radius:8px;"
    "border:1px solid #444;background:#222;color:#eee}textarea{height:140px;font-family:monospace;font-size:13px}"
    ".net{display:flex;align-items:center;gap:10px;padding:10px;margin:6px 0;background:#1d1d1d;border-radius:8px}"
    ".net input{width:auto;margin:0}.net span{flex:1}"
    "button{margin-top:18px;width:100%;padding:14px;font-size:17px;border:0;border-radius:10px;background:#e4572e;color:#fff}"
    "small{color:#888}</style></head><body><h1>&#x1F4FB; Passport Radio setup</h1><form method=post action=/save>";

static esp_err_t page_get(httpd_req_t *req) {
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_sendstr_chunk(req, PAGE_HEAD);

    saved_net_t *nets = malloc(sizeof(saved_net_t) * SETTINGS_NET_MAX);
    int n = nets ? settings_get_networks(nets) : 0;
    char line[96];
    snprintf(line, sizeof(line), "<h2>Saved Wi-Fi (%d of %d)</h2>", n, SETTINGS_NET_MAX);
    httpd_resp_sendstr_chunk(req, line);
    if (n == 0) httpd_resp_sendstr_chunk(req, "<small>None yet. Add one below.</small>");
    for (int i = 0; i < n; i++) {
        httpd_resp_sendstr_chunk(req, "<div class=net><span>");
        send_escaped(req, nets[i].ssid);
        httpd_resp_sendstr_chunk(req, "</span><label style='margin:0'><input type=checkbox name=del value=\"");
        send_escaped(req, nets[i].ssid);
        httpd_resp_sendstr_chunk(req, "\"> remove</label></div>");
    }
    if (n) httpd_resp_sendstr_chunk(req, "<small>The radio joins whichever saved network is strongest in range.</small>");
    free(nets);

    httpd_resp_sendstr_chunk(req, "<h2>Add a network</h2><label>Nearby (2.4 GHz)</label><select name=ssid>"
                                  "<option value=''>— choose —</option>");
    for (int i = 0; i < s_scan_n; i++) {
        const char *s = (const char *)s_scan[i].ssid;
        if (!s[0]) continue;
        bool dup = false;
        for (int j = 0; j < i; j++) dup |= strcmp(s, (const char *)s_scan[j].ssid) == 0;
        if (dup) continue;
        httpd_resp_sendstr_chunk(req, "<option value=\"");
        send_escaped(req, s);
        httpd_resp_sendstr_chunk(req, "\">");
        send_escaped(req, s);
        snprintf(line, sizeof(line), " (%d dBm)</option>", s_scan[i].rssi);
        httpd_resp_sendstr_chunk(req, line);
    }
    httpd_resp_sendstr_chunk(req,
        "</select><label>…or type the name (hidden / phone hotspot)</label><input name=ssid2 autocomplete=off>"
        "<label>Password</label><input name=pass type=password autocomplete=off>"
        "<small>Leave empty to keep the saved password of an existing network.</small>"
        "<h2>Extra stations</h2><label>One per line: <b>Name|http://stream-url</b></label><textarea name=custom>");
    char *custom = malloc(SETTINGS_CUSTOM_MAX + 1);
    if (custom) {
        settings_get_custom(custom, SETTINGS_CUSTOM_MAX + 1);
        send_escaped(req, custom);
        free(custom);
    }
    httpd_resp_sendstr_chunk(req,
        "</textarea><small>Plain http:// streams only (MP3 or AAC). 18 Malaysian stations are built in.</small>"
        "<button type=submit>Save &amp; restart</button></form></body></html>");
    return httpd_resp_sendstr_chunk(req, NULL);
}

static void restart_task(void *arg) {
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(1500));
    esp_restart();
}

static esp_err_t save_post(httpd_req_t *req) {
    int total = req->content_len;
    if (total <= 0 || total > 6000) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad size");
    char *body = malloc(total + 1);
    char *val = malloc(SETTINGS_CUSTOM_MAX * 3 + 1);
    if (!body || !val) { free(body); free(val); return httpd_resp_send_500(req); }
    int got = 0;
    while (got < total) {
        int r = httpd_req_recv(req, body + got, total - got);
        if (r <= 0) { free(body); free(val); return ESP_FAIL; }
        got += r;
    }
    body[got] = '\0';

    char ssid[SETTINGS_SSID_MAX + 1], pass[SETTINGS_PASS_MAX + 1];
    for (int i = 0; form_get_nth(body, "del", i, ssid, sizeof(ssid)); i++) {
        if (ssid[0]) {
            settings_remove_network(ssid);
            ESP_LOGI(TAG, "removed network \"%s\"", ssid);
        }
    }
    form_get(body, "ssid2", ssid, sizeof(ssid));
    if (!ssid[0]) form_get(body, "ssid", ssid, sizeof(ssid));
    form_get(body, "pass", pass, sizeof(pass));
    if (ssid[0]) {
        settings_add_network(ssid, pass);
        ESP_LOGI(TAG, "saved network \"%s\"", ssid);
    }

    form_get(body, "custom", val, SETTINGS_CUSTOM_MAX + 1);
    char *w = val;                          // normalise CRLF from browsers to LF
    for (char *r = val; *r; r++) if (*r != '\r') *w++ = *r;
    *w = '\0';
    settings_set_custom(val);
    free(body);
    free(val);

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_sendstr(req, "<!doctype html><meta charset=utf-8><meta name=viewport content='width=device-width'>"
                            "<body style='font-family:system-ui;background:#111;color:#eee;padding:24px'>"
                            "<h2>Saved ✓</h2><p>Passport Radio is restarting and will join the strongest "
                            "saved Wi-Fi in range.</p>");
    xTaskCreate(restart_task, "restart", 2048, NULL, 5, NULL);
    return ESP_OK;
}

// Any other URL (phone connectivity checks) is redirected to the setup page.
static esp_err_t redirect_get(httpd_req_t *req) {
    if (strcmp(req->uri, "/") == 0) return page_get(req);
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    return httpd_resp_send(req, NULL, 0);
}

esp_err_t net_start_portal(void) {
    s_portal = true;
    if (s_mgr) xTaskNotifyGive(s_mgr);
    esp_wifi_disconnect();
    esp_wifi_stop();
    if (!s_ap) s_ap = esp_netif_create_default_wifi_ap();

    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    wifi_config_t ap = { 0 };
    int n = snprintf((char *)ap.ap.ssid, sizeof(ap.ap.ssid), "PassportRadio-%02X%02X", mac[4], mac[5]);
    ap.ap.ssid_len = n;
    ap.ap.channel = 6;
    ap.ap.max_connection = 2;
    snprintf((char *)ap.ap.password, sizeof(ap.ap.password), "%s", NET_PORTAL_PASS);
    ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap));
    esp_wifi_set_ps(WIFI_PS_NONE);
    ESP_ERROR_CHECK(esp_wifi_start());

    // Scan once so the page can offer a list of nearby networks.
    wifi_scan_config_t sc = { .show_hidden = false };
    if (esp_wifi_scan_start(&sc, true) == ESP_OK) {
        uint16_t cnt = 0;
        esp_wifi_scan_get_ap_num(&cnt);
        if (cnt > SCAN_MAX) cnt = SCAN_MAX;
        free(s_scan);
        s_scan = calloc(cnt ? cnt : 1, sizeof(wifi_ap_record_t));
        if (s_scan) {
            esp_wifi_scan_get_ap_records(&cnt, s_scan);
            s_scan_n = cnt;
        }
    }

    httpd_config_t hc = HTTPD_DEFAULT_CONFIG();
    hc.stack_size = 6144;
    hc.uri_match_fn = httpd_uri_match_wildcard;
    hc.lru_purge_enable = true;
    hc.max_open_sockets = 4;
    if (!s_httpd && httpd_start(&s_httpd, &hc) == ESP_OK) {
        httpd_uri_t save = { .uri = "/save", .method = HTTP_POST, .handler = save_post };
        httpd_uri_t any = { .uri = "/*", .method = HTTP_GET, .handler = redirect_get };
        httpd_register_uri_handler(s_httpd, &save);
        httpd_register_uri_handler(s_httpd, &any);
    }
    xTaskCreate(dns_task, "dns", 3072, NULL, 4, NULL);

    xSemaphoreTake(s_lock, portMAX_DELAY);
    snprintf(s_st.ap_ssid, sizeof(s_st.ap_ssid), "%s", (char *)ap.ap.ssid);
    s_st.state = NET_PORTAL;
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "setup portal on \"%s\" http://192.168.4.1", s_st.ap_ssid);
    return ESP_OK;
}
