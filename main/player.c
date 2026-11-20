// main/player.c
//
//   net task:  socket -> HTTP/1.0 (+302 redirects) -> strip ICY metadata -> stream buffer
//   dec task:  stream buffer -> esp_audio_simple_dec (AAC/MP3) -> stereo->mono -> ES8311
//
// Plain HTTP only: with no PSRAM a TLS session would cost ~40 KB of the heap the
// stream buffer needs, and every built-in station also serves plain HTTP.
// A "session" is one play request; player_play()/player_stop() end the current session,
// wait for both tasks to go idle, then reset the stream buffer before starting another.
#include "player.h"
#include "bsp_audio.h"

#include "esp_audio_simple_dec.h"
#include "esp_audio_simple_dec_default.h"
#include "esp_audio_dec_default.h"
#include "esp_aac_dec.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static const char *TAG = "player";

#define SB_SIZE          (20 * 1024)
#define PREBUFFER_BYTES  (SB_SIZE / 2)
#define NET_CHUNK        1460
#define DEC_IN_CHUNK     1024
#define HDR_MAX          2048
#define META_KEEP        320
#define MAX_REDIRECTS    5
#define STALL_SECONDS    10

#define BIT_NET_IDLE BIT0
#define BIT_DEC_IDLE BIT1

enum { CODEC_NONE = 0, CODEC_AAC, CODEC_MP3 };

static StreamBufferHandle_t s_sb;
static SemaphoreHandle_t s_lock;
static EventGroupHandle_t s_ev;
static TaskHandle_t s_net_task, s_dec_task;
static SemaphoreHandle_t s_ctrl;          // serializes player_play/stop callers

static player_status_t s_st;
static char s_url[256];
static volatile uint32_t s_session;
static volatile bool s_active;
static volatile int s_codec;

// ---------------------------------------------------------------- status helpers
static void st_set_state(player_state_t s) {
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_st.state = s;
    if (s != PLAYER_RETRYING) s_st.error[0] = '\0';
    xSemaphoreGive(s_lock);
}

static void st_set_error(const char *msg) {
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_st.state = PLAYER_RETRYING;
    snprintf(s_st.error, sizeof(s_st.error), "%s", msg);
    xSemaphoreGive(s_lock);
    ESP_LOGW(TAG, "%s", msg);
}

// Copies at most cap-1 bytes without splitting a UTF-8 sequence.
static void utf8_copy(char *dst, size_t cap, const char *src) {
    size_t n = strlen(src);
    if (n >= cap) {
        n = cap - 1;
        while (n > 0 && ((unsigned char)src[n] & 0xC0) == 0x80) n--;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static bool session_alive(uint32_t my) { return s_active && s_session == my; }

// ---------------------------------------------------------------- HTTP / ICY
typedef struct {
    int sock;
    int metaint;
    int codec;
    int icy_br;
    uint8_t pre[HDR_MAX];   // body bytes that arrived together with the header
    int pre_len;
} http_conn_t;

static const char *find_header(const char *hdr, const char *name) {
    size_t nl = strlen(name);
    for (const char *line = hdr; line && *line;) {
        if (strncasecmp(line, name, nl) == 0 && line[nl] == ':') {
            const char *v = line + nl + 1;
            while (*v == ' ' || *v == '\t') v++;
            return v;
        }
        line = strstr(line, "\r\n");
        if (line) line += 2;
    }
    return NULL;
}

static void header_value(const char *v, char *out, size_t cap) {
    size_t n = 0;
    while (v && v[n] && v[n] != '\r' && v[n] != '\n' && n + 1 < cap) n++;
    if (v) memcpy(out, v, n);
    out[n] = '\0';
}

// Returns 0 on success, otherwise writes a short reason to err.
static int http_open(const char *start_url, http_conn_t *c, uint32_t my, char *err, size_t errlen) {
    char url[256];
    char *hdr = malloc(HDR_MAX + 1);
    if (!hdr) { snprintf(err, errlen, "No memory"); return -1; }
    snprintf(url, sizeof(url), "%s", start_url);
    c->sock = -1;

    for (int hop = 0; hop <= MAX_REDIRECTS && session_alive(my); hop++) {
        if (strncmp(url, "http://", 7) != 0) {
            snprintf(err, errlen, strncmp(url, "https://", 8) == 0 ? "HTTPS not supported" : "Bad URL");
            goto fail;
        }
        const char *h = url + 7;
        size_t hl = strcspn(h, ":/?");
        char host[96], port[8] = "80";
        if (hl == 0 || hl >= sizeof(host)) { snprintf(err, errlen, "Bad host"); goto fail; }
        memcpy(host, h, hl);
        host[hl] = '\0';
        const char *p = h + hl;
        if (*p == ':') {
            size_t pl = strcspn(p + 1, "/?");
            if (pl == 0 || pl >= sizeof(port)) { snprintf(err, errlen, "Bad port"); goto fail; }
            memcpy(port, p + 1, pl);
            port[pl] = '\0';
            p += 1 + pl;
        }
        char path[200];
        snprintf(path, sizeof(path), "%s%s", *p == '/' ? "" : "/", p);

        struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM };
        struct addrinfo *res = NULL;
        if (getaddrinfo(host, port, &hints, &res) != 0 || !res) {
            snprintf(err, errlen, "DNS failed");
            goto fail;
        }
        c->sock = socket(res->ai_family, res->ai_socktype, 0);
        if (c->sock < 0) { freeaddrinfo(res); snprintf(err, errlen, "Socket failed"); goto fail; }
        struct timeval tv = { .tv_sec = 5 };
        setsockopt(c->sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        tv.tv_sec = 1;
        setsockopt(c->sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        int rc = connect(c->sock, res->ai_addr, res->ai_addrlen);
        freeaddrinfo(res);
        if (rc != 0) { snprintf(err, errlen, "Connect failed"); goto fail; }

        char req[400];
        int rl = snprintf(req, sizeof(req),
                          "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: PassportRadio/1.0\r\n"
                          "Accept: */*\r\nIcy-MetaData: 1\r\nConnection: close\r\n\r\n",
                          path, host);
        if (send(c->sock, req, rl, 0) != rl) { snprintf(err, errlen, "Send failed"); goto fail; }

        int len = 0, waited = 0;
        char *end = NULL;
        while (!end && len < HDR_MAX && session_alive(my)) {
            int n = recv(c->sock, hdr + len, HDR_MAX - len, 0);
            if (n > 0) {
                len += n;
                hdr[len] = '\0';
                end = strstr(hdr, "\r\n\r\n");
            } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) && ++waited < 8) {
                continue;
            } else {
                break;
            }
        }
        if (!end) { snprintf(err, errlen, "No HTTP header"); goto fail; }
        *end = '\0';
        int body_off = (int)(end - hdr) + 4;

        int status = 0;
        if (strncmp(hdr, "HTTP/", 5) == 0 || strncmp(hdr, "ICY", 3) == 0) {
            const char *sp = strchr(hdr, ' ');
            if (sp) status = atoi(sp + 1);
        }
        if (status >= 300 && status < 400) {
            const char *loc = find_header(hdr, "Location");
            char next[256];
            header_value(loc, next, sizeof(next));
            close(c->sock);
            c->sock = -1;
            if (!loc || !next[0]) { snprintf(err, errlen, "Redirect w/o Location"); goto fail; }
            if (next[0] == '/') {
                int w = snprintf(url, sizeof(url), "http://%s:%s", host, port);
                if (w < 0 || (size_t)w + strlen(next) >= sizeof(url)) {
                    snprintf(err, errlen, "Redirect URL too long");
                    goto fail;
                }
                memcpy(url + w, next, strlen(next) + 1);
            } else {
                snprintf(url, sizeof(url), "%s", next);
            }
            continue;
        }
        if (status != 200) { snprintf(err, errlen, "HTTP %d", status); goto fail; }

        char v[64];
        header_value(find_header(hdr, "Content-Type"), v, sizeof(v));
        for (char *q = v; *q; q++) *q = (char)tolower((unsigned char)*q);
        c->codec = strstr(v, "aac") ? CODEC_AAC
                 : (strstr(v, "mpeg") || strstr(v, "mp3")) ? CODEC_MP3 : CODEC_AAC;
        header_value(find_header(hdr, "icy-metaint"), v, sizeof(v));
        c->metaint = atoi(v);
        header_value(find_header(hdr, "icy-br"), v, sizeof(v));
        c->icy_br = atoi(v);
        c->pre_len = len - body_off;
        if (c->pre_len > 0) memcpy(c->pre, hdr + body_off, c->pre_len);
        ESP_LOGI(TAG, "connected %s:%s codec=%s metaint=%d br=%d", host, port,
                 c->codec == CODEC_MP3 ? "MP3" : "AAC", c->metaint, c->icy_br);
        free(hdr);
        return 0;
    }
    if (err[0] == '\0') snprintf(err, errlen, "Too many redirects");
fail:
    if (c->sock >= 0) close(c->sock);
    c->sock = -1;
    free(hdr);
    return -1;
}

typedef struct {
    int metaint;
    int until_meta;
    int meta_left;      // -1 = reading audio
    int meta_pos;
    char meta[META_KEEP + 1];
} icy_t;

static void icy_title(const char *meta) {
    const char *p = strstr(meta, "StreamTitle='");
    if (!p) return;
    p += 13;
    char t[sizeof(s_st.title)];
    const char *e = strstr(p, "';");
    size_t n = e ? (size_t)(e - p) : strlen(p);
    if (n >= sizeof(t)) n = sizeof(t) - 1;
    memcpy(t, p, n);
    t[n] = '\0';
    xSemaphoreTake(s_lock, portMAX_DELAY);
    utf8_copy(s_st.title, sizeof(s_st.title), t);
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "title: %s", t);
}

// Pushes audio bytes into the stream buffer; blocks (back-pressure) while it is full.
static bool sb_push(const uint8_t *p, size_t n, uint32_t my) {
    while (n && session_alive(my)) {
        size_t w = xStreamBufferSend(s_sb, p, n, pdMS_TO_TICKS(100));
        p += w;
        n -= w;
    }
    return n == 0;
}

static bool icy_feed(icy_t *s, const uint8_t *buf, int n, uint32_t my) {
    int i = 0;
    if (s->metaint == 0) return sb_push(buf, n, my);
    while (i < n) {
        if (s->meta_left < 0) {
            if (s->until_meta > 0) {
                int k = n - i < s->until_meta ? n - i : s->until_meta;
                if (!sb_push(buf + i, k, my)) return false;
                i += k;
                s->until_meta -= k;
            } else {
                s->meta_left = buf[i++] * 16;
                s->meta_pos = 0;
                if (s->meta_left == 0) { s->meta_left = -1; s->until_meta = s->metaint; }
            }
        } else {
            int k = n - i < s->meta_left ? n - i : s->meta_left;
            for (int j = 0; j < k; j++) {
                if (s->meta_pos < META_KEEP) s->meta[s->meta_pos++] = (char)buf[i + j];
            }
            i += k;
            s->meta_left -= k;
            if (s->meta_left == 0) {
                s->meta[s->meta_pos] = '\0';
                icy_title(s->meta);
                s->meta_left = -1;
                s->until_meta = s->metaint;
            }
        }
    }
    return true;
}

// One connection attempt; returns when the session ends or the connection fails.
static void stream_once(uint32_t my, char *err, size_t errlen) {
    static http_conn_t c;
    static uint8_t buf[NET_CHUNK * 2];
    static icy_t icy;
    err[0] = '\0';
    st_set_state(PLAYER_CONNECTING);
    if (http_open(s_url, &c, my, err, errlen) != 0) return;
    s_codec = c.codec;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    snprintf(s_st.codec, sizeof(s_st.codec), "%s", c.codec == CODEC_MP3 ? "MP3" : "AAC");
    if (s_st.state == PLAYER_CONNECTING) s_st.state = PLAYER_BUFFERING;
    xSemaphoreGive(s_lock);

    memset(&icy, 0, sizeof(icy));
    icy.metaint = c.metaint;
    icy.until_meta = c.metaint;
    icy.meta_left = -1;

    bool ok = c.pre_len <= 0 || icy_feed(&icy, c.pre, c.pre_len, my);
    int idle = 0;
    int64_t win_start = esp_timer_get_time();
    uint32_t win_bytes = 0;
    while (ok && session_alive(my)) {
        int n = recv(c.sock, buf, sizeof(buf), 0);
        if (n > 0) {
            idle = 0;
            win_bytes += n;
            ok = icy_feed(&icy, buf, n, my);
            int64_t now = esp_timer_get_time();
            if (now - win_start > 3000000) {
                xSemaphoreTake(s_lock, portMAX_DELAY);
                s_st.kbps = (int)(win_bytes * 8 / ((now - win_start) / 1000));
                xSemaphoreGive(s_lock);
                win_start = now;
                win_bytes = 0;
            }
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (++idle >= STALL_SECONDS) { snprintf(err, errlen, "Stream stalled"); break; }
        } else {
            snprintf(err, errlen, n == 0 ? "Server closed" : "Connection lost");
            break;
        }
    }
    close(c.sock);
}

static void net_task(void *arg) {
    (void)arg;
    char err[48];
    for (;;) {
        xEventGroupSetBits(s_ev, BIT_NET_IDLE);
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        uint32_t my = s_session;
        int backoff = 2;
        while (session_alive(my)) {
            stream_once(my, err, sizeof(err));
            if (!session_alive(my)) break;
            st_set_error(err[0] ? err : "Disconnected");
            for (int i = 0; i < backoff * 10 && session_alive(my); i++) vTaskDelay(pdMS_TO_TICKS(100));
            if (backoff < 16) backoff *= 2;
        }
    }
}

// ---------------------------------------------------------------- decoder
static void dec_session(uint32_t my) {
    while (session_alive(my) && s_codec == CODEC_NONE) vTaskDelay(pdMS_TO_TICKS(50));
    if (!session_alive(my)) return;

    esp_aac_dec_cfg_t aac_cfg = ESP_AAC_DEC_CONFIG_DEFAULT();
    aac_cfg.aac_plus_enable = false;   // HE-AAC streams play their AAC-LC core (22/24 kHz)
    esp_audio_simple_dec_cfg_t cfg = {
        .dec_type = s_codec == CODEC_MP3 ? ESP_AUDIO_SIMPLE_DEC_TYPE_MP3 : ESP_AUDIO_SIMPLE_DEC_TYPE_AAC,
    };
    if (s_codec == CODEC_AAC) {
        cfg.dec_cfg = &aac_cfg;
        cfg.cfg_size = sizeof(aac_cfg);
    }
    esp_audio_simple_dec_handle_t dec = NULL;
    ESP_LOGI(TAG, "decoder open: heap free %u, largest %u", (unsigned)esp_get_free_heap_size(),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    if (esp_audio_simple_dec_open(&cfg, &dec) != ESP_AUDIO_ERR_OK) {
        st_set_error("Decoder open failed");
        return;
    }

    uint8_t *in = malloc(DEC_IN_CHUNK);
    uint32_t out_cap = 4608;
    uint8_t *out = malloc(out_cap);
    if (!in || !out) { st_set_error("Decoder no memory"); goto done; }
    ESP_LOGI(TAG, "decoder ready: heap free %u, largest %u", (unsigned)esp_get_free_heap_size(),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));

    uint32_t cur_hz = 0;
    uint8_t cur_ch = 0;
    bool buffering = true;
    int64_t dec_us = 0, stat_t0 = esp_timer_get_time();

    while (session_alive(my)) {
        if (buffering) {
            size_t avail = xStreamBufferBytesAvailable(s_sb);
            xSemaphoreTake(s_lock, portMAX_DELAY);
            s_st.buffer_pct = (int)(avail * 100 / SB_SIZE);
            if (s_st.state == PLAYER_PLAYING) s_st.state = PLAYER_BUFFERING;
            xSemaphoreGive(s_lock);
            if (avail < PREBUFFER_BYTES) { vTaskDelay(pdMS_TO_TICKS(100)); continue; }
            buffering = false;
        }
        size_t n = xStreamBufferReceive(s_sb, in, DEC_IN_CHUNK, pdMS_TO_TICKS(300));
        if (n == 0) {
            if (!session_alive(my)) break;
            xSemaphoreTake(s_lock, portMAX_DELAY);
            s_st.underruns++;
            xSemaphoreGive(s_lock);
            ESP_LOGW(TAG, "underrun, rebuffering");
            buffering = true;
            continue;
        }
        esp_audio_simple_dec_raw_t raw = { .buffer = in, .len = n };
        while (raw.len > 0 && session_alive(my)) {
            esp_audio_simple_dec_out_t frame = { .buffer = out, .len = out_cap };
            int64_t t0 = esp_timer_get_time();
            esp_audio_err_t r = esp_audio_simple_dec_process(dec, &raw, &frame);
            dec_us += esp_timer_get_time() - t0;
            if (r == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH) {
                ESP_LOGI(TAG, "output buffer %u -> %u", (unsigned)out_cap, (unsigned)frame.needed_size);
                uint8_t *bigger = realloc(out, frame.needed_size);
                if (!bigger) {
                    ESP_LOGE(TAG, "realloc %u failed, largest block %u", (unsigned)frame.needed_size,
                             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
                    st_set_error("Decoder no memory");
                    goto done;
                }
                out = bigger;
                out_cap = frame.needed_size;
                continue;
            }
            if (r != ESP_AUDIO_ERR_OK) {
                // Corrupt frame (e.g. after a reconnect mid-frame): drop this chunk, resync.
                ESP_LOGW(TAG, "decode error %d, skipping chunk", r);
                esp_audio_simple_dec_reset(dec);
                break;
            }
            raw.buffer += raw.consumed;
            raw.len -= raw.consumed;
            if (frame.decoded_size == 0) {
                if (raw.consumed == 0) break;
                continue;
            }
            esp_audio_simple_dec_info_t info;
            if (esp_audio_simple_dec_get_info(dec, &info) != ESP_AUDIO_ERR_OK) continue;
            if (info.sample_rate != cur_hz || info.channel != cur_ch) {
                cur_hz = info.sample_rate;
                cur_ch = info.channel;
                esp_err_t e = bsp_audio_set_format(cur_hz, 16, 1);
                ESP_LOGI(TAG, "format %u Hz, %u ch -> mono out (%s)", (unsigned)cur_hz, cur_ch,
                         esp_err_to_name(e));
                xSemaphoreTake(s_lock, portMAX_DELAY);
                s_st.sample_rate = (int)cur_hz;
                s_st.channels = cur_ch;
                xSemaphoreGive(s_lock);
            }
            int16_t *pcm = (int16_t *)out;
            size_t samples = frame.decoded_size / 2;
            if (cur_ch == 2) {
                size_t frames = samples / 2;
                for (size_t i = 0; i < frames; i++) {
                    pcm[i] = (int16_t)(((int32_t)pcm[2 * i] + pcm[2 * i + 1]) / 2);
                }
                samples = frames;
            }
            bsp_audio_write(pcm, samples * 2);
            xSemaphoreTake(s_lock, portMAX_DELAY);
            if (s_st.state != PLAYER_RETRYING) s_st.state = PLAYER_PLAYING;
            s_st.buffer_pct = (int)(xStreamBufferBytesAvailable(s_sb) * 100 / SB_SIZE);
            xSemaphoreGive(s_lock);
        }
        int64_t now = esp_timer_get_time();
        if (now - stat_t0 > 10000000) {
            ESP_LOGI(TAG, "stats: decode cpu %d%%, buffer %d%%, heap free %u (min %u), underruns %u",
                     (int)(dec_us * 100 / (now - stat_t0)), s_st.buffer_pct,
                     (unsigned)esp_get_free_heap_size(), (unsigned)esp_get_minimum_free_heap_size(),
                     (unsigned)s_st.underruns);
            dec_us = 0;
            stat_t0 = now;
        }
    }
done:
    free(in);
    free(out);
    esp_audio_simple_dec_close(dec);
}

static void dec_task(void *arg) {
    (void)arg;
    for (;;) {
        xEventGroupSetBits(s_ev, BIT_DEC_IDLE);
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        uint32_t my = s_session;
        while (session_alive(my)) {
            dec_session(my);
            for (int i = 0; i < 20 && session_alive(my); i++) vTaskDelay(pdMS_TO_TICKS(100));
            if (session_alive(my)) xStreamBufferReset(s_sb);
        }
    }
}

// ---------------------------------------------------------------- public API
esp_err_t player_init(void) {
    esp_audio_dec_register_default();
    esp_audio_simple_dec_register_default();
    ESP_LOGI(TAG, "heap before buffers: %u (largest %u)", (unsigned)esp_get_free_heap_size(),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    s_lock = xSemaphoreCreateMutex();
    s_ctrl = xSemaphoreCreateMutex();
    s_ev = xEventGroupCreate();
    s_sb = xStreamBufferCreate(SB_SIZE, 1);
    if (!s_lock || !s_ctrl || !s_ev || !s_sb) return ESP_ERR_NO_MEM;
    if (xTaskCreate(net_task, "radio_net", 4096, NULL, 5, &s_net_task) != pdPASS) return ESP_ERR_NO_MEM;
    if (xTaskCreate(dec_task, "radio_dec", 8192, NULL, 6, &s_dec_task) != pdPASS) return ESP_ERR_NO_MEM;
    xEventGroupWaitBits(s_ev, BIT_NET_IDLE | BIT_DEC_IDLE, pdFALSE, pdTRUE, pdMS_TO_TICKS(1000));
    ESP_LOGI(TAG, "ready, heap free %u", (unsigned)esp_get_free_heap_size());
    return ESP_OK;
}

static void end_session_locked(void) {
    s_active = false;
    s_session++;
    xEventGroupWaitBits(s_ev, BIT_NET_IDLE | BIT_DEC_IDLE, pdFALSE, pdTRUE, pdMS_TO_TICKS(5000));
    xStreamBufferReset(s_sb);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_st.state = PLAYER_IDLE;
    s_st.buffer_pct = 0;
    s_st.kbps = 0;
    s_st.title[0] = '\0';
    s_st.error[0] = '\0';
    s_st.codec[0] = '\0';
    s_st.session = s_session;
    xSemaphoreGive(s_lock);
}

void player_play(const char *url) {
    xSemaphoreTake(s_ctrl, portMAX_DELAY);
    end_session_locked();
    snprintf(s_url, sizeof(s_url), "%s", url);
    s_codec = CODEC_NONE;
    xEventGroupClearBits(s_ev, BIT_NET_IDLE | BIT_DEC_IDLE);
    st_set_state(PLAYER_CONNECTING);
    s_active = true;
    xTaskNotifyGive(s_net_task);
    xTaskNotifyGive(s_dec_task);
    ESP_LOGI(TAG, "play %s", url);
    xSemaphoreGive(s_ctrl);
}

void player_stop(void) {
    xSemaphoreTake(s_ctrl, portMAX_DELAY);
    end_session_locked();
    xSemaphoreGive(s_ctrl);
}

void player_set_volume(uint8_t percent) { bsp_audio_set_volume(percent); }

void player_get_status(player_status_t *out) {
    if (!s_lock) {   // UI may poll before player_init()
        memset(out, 0, sizeof(*out));
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_st;
    xSemaphoreGive(s_lock);
}
