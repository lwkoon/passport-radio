// main/stations.c
//
// All built-in URLs were verified on 2026-11-20 to answer plain HTTP with an ICY stream
// (Revma: AAC-LC 22.05/24 kHz ~48 kbps; StreamTheWorld: AAC+ 64k or MP3 96k).
// Revma and StreamTheWorld answer with a 302 to a node URL carrying a short-lived token,
// so the player must always start from these entry URLs and follow the redirect.
#include "stations.h"
#include "settings.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *name;
    const char *tag;
    const char *url;
} builtin_t;

#define REVMA(id) "http://stream.rcs.revma.com/" id
#define STW(mount) "http://playerservices.streamtheworld.com/api/livestream-redirect/" mount

static const builtin_t BUILTIN[] = {
    { "MY FM",     "中文",    REVMA("hc3unrtbv4uvv") },
    { "Melody",    "中文",    REVMA("2u1n6dtbv4uvv") },
    { "988 FM",    "中文",    STW("988_FMAAC.aac") },
    { "AI FM",     "中文",    STW("AI_FMAAC_SC") },
    { "goXuan",    "中文",    REVMA("xt9nhzsbv4uvv") },
    { "HITZ",      "English", REVMA("488kt4sbv4uvv") },
    { "MIX FM",    "English", REVMA("v5pq3htbv4uvv") },
    { "LITE FM",   "English", REVMA("bn4ex8sbv4uvv") },
    { "Fly FM",    "English", REVMA("q17aka9mtd3vv") },
    { "TRAXX FM",  "English", STW("TRAXX_FMAAC_SC") },
    { "BFM 89.9",  "English", STW("BFM_SC") },
    { "Sinar",     "Melayu",  REVMA("azatk0tbv4uvv") },
    { "Zayan",     "Melayu",  REVMA("7ww2a4tbv4uvv") },
    { "Hot FM",    "Melayu",  REVMA("drakdf8mtd3vv") },
    { "Kool FM",   "Melayu",  REVMA("3930238mtd3vv") },
    { "Gegar",     "Melayu",  "http://usa3.fastcast4u.com/proxy/gegarmuzikfm?mp=/1" },
    { "Klasik",    "Melayu",  STW("RADIO_KLASIK.mp3") },
    { "Raaga",     "Tamil",   REVMA("1ut6qwtbv4uvv") },
};
#define BUILTIN_COUNT ((int)(sizeof(BUILTIN) / sizeof(BUILTIN[0])))

static station_t s_list[STATIONS_MAX];
static int s_count;

static void copy_trim(char *dst, size_t cap, const char *src, size_t n) {
    while (n && (*src == ' ' || *src == '\t')) { src++; n--; }
    while (n && (src[n - 1] == ' ' || src[n - 1] == '\t' || src[n - 1] == '\r')) n--;
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

void stations_load(void) {
    s_count = 0;
    for (int i = 0; i < BUILTIN_COUNT && s_count < STATIONS_MAX; i++) {
        station_t *s = &s_list[s_count++];
        snprintf(s->name, sizeof(s->name), "%s", BUILTIN[i].name);
        snprintf(s->tag, sizeof(s->tag), "%s", BUILTIN[i].tag);
        snprintf(s->url, sizeof(s->url), "%s", BUILTIN[i].url);
    }

    char *text = malloc(SETTINGS_CUSTOM_MAX + 1);
    if (!text) return;
    settings_get_custom(text, SETTINGS_CUSTOM_MAX + 1);
    // One station per line: "Name|http://host/path"
    for (char *line = text; line && *line && s_count < STATIONS_MAX;) {
        char *nl = strchr(line, '\n');
        size_t len = nl ? (size_t)(nl - line) : strlen(line);
        const char *bar = memchr(line, '|', len);
        if (bar) {
            station_t *s = &s_list[s_count];
            copy_trim(s->name, sizeof(s->name), line, (size_t)(bar - line));
            copy_trim(s->url, sizeof(s->url), bar + 1, len - (size_t)(bar - line) - 1);
            snprintf(s->tag, sizeof(s->tag), "Custom");
            if (s->name[0] && strncmp(s->url, "http://", 7) == 0) s_count++;
        }
        line = nl ? nl + 1 : NULL;
    }
    free(text);
}

int stations_count(void) { return s_count; }
int stations_builtin_count(void) { return BUILTIN_COUNT; }

const station_t *stations_get(int index) {
    if (s_count == 0) return NULL;
    if (index < 0 || index >= s_count) index = 0;
    return &s_list[index];
}
