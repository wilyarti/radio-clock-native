// Minimal parsers for trending.json and flagged.json (no heap, no Arduino).
#include "rm_parse.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static const char *skipWs(const char *s) {
    while (s && *s && (unsigned char)*s <= ' ') s++;
    return s;
}

static int jstr(const char *s, const char *key, char *out, int cap) {
    char pat[80];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(s, pat);
    if (!p) { if (cap) out[0] = 0; return 0; }
    p = strchr(p + strlen(pat), ':');
    if (!p) return 0;
    p = skipWs(p + 1);
    if (*p != '"') { if (cap) out[0] = 0; return 0; }
    p++;
    int n = 0;
    while (*p && *p != '"' && n + 1 < cap) {
        if (*p == '\\' && p[1]) { p++; }
        out[n++] = *p++;
    }
    if (cap) out[n] = 0;
    return 1;
}

static uint32_t jnum(const char *s, const char *key) {
    char pat[80];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(s, pat);
    if (!p) return 0;
    p = strchr(p + strlen(pat), ':');
    if (!p) return 0;
    return (uint32_t) strtoul(skipWs(p + 1), NULL, 10);
}

static const char *findWindow(const char *json, const char *name) {
    char pat[32];
    snprintf(pat, sizeof(pat), "\"%s\"", name);
    const char *w = strstr(json, "\"windows\"");
    if (!w) w = json;
    const char *p = w;
    for (;;) {
        p = strstr(p, pat);
        if (!p) return NULL;
        const char *c = skipWs(p + strlen(pat));
        if (*c == ':') {
            c = skipWs(c + 1);
            if (*c == '[') return c;
        }
        p += strlen(pat);
    }
}

int rmParseTrending(const char *json, RmTrending *out) {
    if (!json || !out) return -1;
    memset(out, 0, sizeof(*out));
    jstr(json, "generated", out->generated, sizeof(out->generated));
    const char *names[2] = {"24h", "7d"};
    for (int w = 0; w < 2; w++) {
        const char *arr = findWindow(json, names[w]);
        if (!arr) continue;
        const char *p = arr + 1;
        while (*p && *p != ']') {
            const char *obj = strchr(p, '{');
            if (!obj || (strchr(p, ']') && strchr(p, ']') < obj)) break;
            const char *end = strchr(obj, '}');
            if (!end) break;
            char buf[512];
            int n = (int) (end - obj + 1);
            if (n >= (int) sizeof(buf)) n = (int) sizeof(buf) - 1;
            memcpy(buf, obj, (size_t) n);
            buf[n] = 0;
            if (out->n[w] < RM_TREND_MAX) {
                RmTrendItem *it = &out->item[w][out->n[w]];
                jstr(buf, "uuid", it->uuid, sizeof(it->uuid));
                jstr(buf, "name", it->name, sizeof(it->name));
                jstr(buf, "language", it->language, sizeof(it->language));
                jstr(buf, "country", it->country, sizeof(it->country));
                it->listen_s = jnum(buf, "listen_s");
                it->sessions = (uint16_t) jnum(buf, "sessions");
                if (it->uuid[0]) out->n[w]++;
            }
            p = end + 1;
        }
    }
    return (int) (out->n[0] + out->n[1]);
}

int rmParseFlagged(const char *json, char uuids[][40], int maxn) {
    if (!json || !uuids || maxn <= 0) return -1;
    const char *p = strstr(json, "\"stations\"");
    if (!p) return 0;
    p = strchr(p, '{');
    if (!p) return 0;
    p++;
    int n = 0;
    int depth = 1;
    while (*p && depth) {
        p = skipWs(p);
        if (*p == '}') { depth--; p++; continue; }
        if (*p == '{') { depth++; p++; continue; }
        if (*p == '"') {
            p++;
            char u[40];
            int i = 0;
            while (*p && *p != '"' && i + 1 < (int) sizeof(u)) u[i++] = *p++;
            u[i] = 0;
            if (*p == '"') p++;
            p = skipWs(p);
            if (*p == ':') {
                uint8_t b[16];
                if (n < maxn && rmParseUuid(u, b)) {
                    memset(uuids[n], 0, 40);
                    memcpy(uuids[n], u, sizeof u);
                    n++;
                }
            }
            continue;
        }
        if (*p) p++;
    }
    return n;
}
