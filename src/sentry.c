// Sentry telemetry: implements the same metrics and stream-health events as the Radio-browser web app
// (scripts/app.js + sentry.min.js):
//   - listen_s   (trace_metric v2 distribution, unit=second): audible seconds in 30 s batches + on stop/switch/focus
//   - ttfs_ms    (trace_metric v2 distribution, unit=millisecond): time from play start to first audible PCM / error
//   - stream_success / stream_failure (event): per-tune stream health tagged with stream_session + stream_reason
//
// DSN comes from RADIOCLOCK_SENTRY_DSN or src/SECRETS.h (if present at build time). Set RADIOCLOCK_NO_SENTRY=1 to
// disable at runtime. Test runs (--no-audio / --test / RADIOCLOCK_TEST=1) tag every payload with test="1" so real
// trending aggregates (`metric.name:listen_s !test:1`) are never polluted.
//
// Library handles, the send queue and the worker thread stay file-static (exempt from g_machine).
#include "rc.h"
#include <ctype.h>
#include <curl/curl.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#if defined(__has_include)
#  if __has_include("SECRETS.h")
#    include "SECRETS.h"
#  endif
#endif

#ifndef SENTRY_DSN
#  define SENTRY_DSN ""
#endif

#define SENTRY_SDK_NAME "radioclock.linux"
#define SENTRY_ENV      "linux-native"
#define Q_CAP           64
#define PAYLOAD_MAX     2560

typedef struct {
    char data[PAYLOAD_MAX];
    size_t len;
    char label[32];
} SentryItem;

static char sDsn[256];
static char sEnvelopeUrl[256];
static char sAuthHeader[256];
static char sTraceId[33];
static char sStreamSession[17];
static uint64_t sMetricSeq;

static SentryItem sQueue[Q_CAP];
static int sQHead, sQTail, sQCount;
static bool sStarted, sConfigured, sStopping, sWorkerDone;
static pthread_t sThread;
static pthread_mutex_t sMu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t sCv = PTHREAD_COND_INITIALIZER;
static pthread_cond_t sDoneCv = PTHREAD_COND_INITIALIZER;

static uint32_t sSent, sFailed;
static char sLastErr[96];

// ---- random IDs (/dev/urandom with xorshift fallback) ----
static void randomBytes(uint8_t *dst, size_t n) {
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    size_t got = 0;
    if (fd >= 0) {
        while (got < n) {
            ssize_t r = read(fd, dst + got, n - got);
            if (r <= 0) break;
            got += (size_t) r;
        }
        close(fd);
    }
    if (got < n) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        uint64_t x = (uint64_t) ts.tv_nsec ^ ((uint64_t) ts.tv_sec << 32) ^ ((uint64_t) getpid() * 2654435761ull);
        if (!x) x = 0x9e3779b97f4a7c15ull;
        for (size_t i = got; i < n; i++) {
            x ^= x >> 12; x ^= x << 25; x ^= x >> 27;
            dst[i] = (uint8_t) ((x * 2685821657736338717ull) >> 56);
        }
    }
}

static void genHex32(char out[33]) {
    static const char kHex[] = "0123456789abcdef";
    uint8_t b[16];
    randomBytes(b, sizeof b);
    for (int i = 0; i < 16; i++) {
        out[i * 2] = kHex[b[i] >> 4];
        out[i * 2 + 1] = kHex[b[i] & 0x0f];
    }
    out[32] = 0;
}

static void genAlnum16(char out[17]) {
    static const char kB36[] = "0123456789abcdefghijklmnopqrstuvwxyz";
    uint8_t b[16];
    randomBytes(b, sizeof b);
    for (int i = 0; i < 16; i++) out[i] = kB36[b[i] % 36];
    out[16] = 0;
}

// ---- DSN parsing: https://<key>[:secret]@<host>[/prefix]/<project_id> ----
static bool parseDsn(const char *dsn) {
    if (!dsn || !dsn[0]) return false;
    const char *schemeEnd = strstr(dsn, "://");
    if (!schemeEnd) return false;
    const size_t schemeLen = (size_t) (schemeEnd - dsn);
    if (schemeLen == 0 || schemeLen > 8) return false;
    const char *rest = schemeEnd + 3;
    const char *at = strchr(rest, '@');
    if (!at || at == rest) return false;
    const char *colon = memchr(rest, ':', (size_t) (at - rest));
    const size_t keyLen = (size_t) ((colon ? colon : at) - rest);
    if (keyLen == 0 || keyLen >= 96) return false;
    char key[96];
    memcpy(key, rest, keyLen);
    key[keyLen] = 0;

    const char *hostStart = at + 1;
    const char *lastSlash = strrchr(hostStart, '/');
    if (!lastSlash || lastSlash == hostStart || !lastSlash[1]) return false;
    const size_t hostLen = (size_t) (lastSlash - hostStart);
    const char *proj = lastSlash + 1;
    size_t projLen = strlen(proj);
    while (projLen && (proj[projLen - 1] == '/' || isspace((unsigned char) proj[projLen - 1]))) projLen--;
    if (!projLen || projLen > 32) return false;

    snprintf(sDsn, sizeof sDsn, "%s", dsn);
    snprintf(sEnvelopeUrl, sizeof sEnvelopeUrl, "%.*s://%.*s/api/%.*s/envelope/",
             (int) schemeLen, dsn, (int) hostLen, hostStart, (int) projLen, proj);
    snprintf(sAuthHeader, sizeof sAuthHeader,
             "X-Sentry-Auth: Sentry sentry_version=7, sentry_client=" SENTRY_SDK_NAME "/" GIT_REV ", sentry_key=%s",
             key);
    return true;
}

// ---- timestamps & safe JSON formatting ----
static double unixTimeSec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (double) ts.tv_sec + (double) ts.tv_nsec * 1e-9;
}

static void isoUtcNow(char out[32]) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tm;
    gmtime_r(&ts.tv_sec, &tm);
    snprintf(out, 32, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ",
             tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
             tm.tm_hour, tm.tm_min, tm.tm_sec, (int) (ts.tv_nsec / 1000000L));
}

typedef struct {
    char *buf;
    size_t len, cap;
    bool overflow;
} JBuf;

static void jraw(JBuf *j, const char *s) {
    if (j->overflow || !s) return;
    const size_t n = strlen(s);
    if (j->len + n >= j->cap) { j->overflow = true; return; }
    memcpy(j->buf + j->len, s, n);
    j->len += n;
    j->buf[j->len] = 0;
}

static void jch(JBuf *j, char c) {
    if (j->overflow) return;
    if (j->len + 1 >= j->cap) { j->overflow = true; return; }
    j->buf[j->len++] = c;
    j->buf[j->len] = 0;
}

static void jfmt(JBuf *j, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void jfmt(JBuf *j, const char *fmt, ...) {
    if (j->overflow) return;
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(j->buf + j->len, j->cap - j->len, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t) n >= j->cap - j->len) { j->overflow = true; return; }
    j->len += (size_t) n;
}

static void jstrN(JBuf *j, const char *s, size_t maxBytes) {
    jch(j, '"');
    if (s) {
        size_t n = strlen(s);
        if (maxBytes && n > maxBytes) {
            n = maxBytes;
            while (n > 0 && ((unsigned char) s[n] & 0xC0) == 0x80) n--;
        }
        for (size_t i = 0; i < n && !j->overflow; i++) {
            const unsigned char c = (unsigned char) s[i];
            switch (c) {
                case '"':  jraw(j, "\\\""); break;
                case '\\': jraw(j, "\\\\"); break;
                case '\b': jraw(j, "\\b");  break;
                case '\f': jraw(j, "\\f");  break;
                case '\n': jraw(j, "\\n");  break;
                case '\r': jraw(j, "\\r");  break;
                case '\t': jraw(j, "\\t");  break;
                default:
                    if (c < 0x20) jfmt(j, "\\u%04x", (unsigned) c);
                    else jch(j, (char) c);
                    break;
            }
        }
    }
    jch(j, '"');
}

static void jstr(JBuf *j, const char *s) { jstrN(j, s, 0); }

static void jAttrStr(JBuf *j, const char *k, const char *v, size_t maxBytes, bool comma) {
    if (comma) jch(j, ',');
    jstr(j, k);
    jraw(j, ":{\"value\":");
    jstrN(j, v ? v : "", maxBytes);
    jraw(j, ",\"type\":\"string\"}");
}

static void jAttrInt(JBuf *j, const char *k, uint64_t v, bool comma) {
    if (comma) jch(j, ',');
    jstr(j, k);
    jfmt(j, ":{\"value\":%llu,\"type\":\"integer\"}", (unsigned long long) v);
}

static void jAttrSdk(JBuf *j, uint64_t seq) {
    jAttrStr(j, "sentry.release", GIT_REV, 0, true);
    jAttrStr(j, "sentry.environment", SENTRY_ENV, 0, true);
    jAttrStr(j, "sentry.sdk.name", SENTRY_SDK_NAME, 0, true);
    jAttrStr(j, "sentry.sdk.version", GIT_REV, 0, true);
    jAttrInt(j, "sentry.timestamp.sequence", seq, true);
}

// ---- libcurl worker thread ----
typedef struct {
    char buf[256];
    size_t len;
} RespBuf;

static size_t onResp(char *ptr, size_t sz, size_t nm, void *ud) {
    RespBuf *r = ud;
    const size_t add = sz * nm;
    if (r->len < sizeof r->buf - 1) {
        size_t take = sizeof r->buf - 1 - r->len;
        if (take > add) take = add;
        memcpy(r->buf + r->len, ptr, take);
        r->len += take;
        r->buf[r->len] = 0;
    }
    return add;
}

static void sendItem(CURL *curl, struct curl_slist *hdrs, const SentryItem *it, bool stopping) {
    RespBuf resp = {0};
    curl_easy_setopt(curl, CURLOPT_URL, sEnvelopeUrl);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, it->data);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long) it->len);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, onResp);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &resp);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, stopping ? 2L : 10L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, stopping ? 3L : 15L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, SENTRY_SDK_NAME "/" GIT_REV);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);

    const CURLcode rc = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);

    pthread_mutex_lock(&sMu);
    if (rc == CURLE_OK && code >= 200 && code < 300) {
        sSent++;
        sLastErr[0] = 0;
        pthread_mutex_unlock(&sMu);
        fprintf(stderr, "[sentry] ok %s (HTTP %ld)\n", it->label, code);
    } else {
        sFailed++;
        if (rc != CURLE_OK) snprintf(sLastErr, sizeof sLastErr, "%s", curl_easy_strerror(rc));
        else snprintf(sLastErr, sizeof sLastErr, "HTTP %ld%s%s", code, resp.len ? ": " : "", resp.buf);
        char errCopy[96];
        snprintf(errCopy, sizeof errCopy, "%s", sLastErr);
        pthread_mutex_unlock(&sMu);
        fprintf(stderr, "[sentry] fail %s: %s\n", it->label, errCopy);
    }
}

static void *workerThread(void *arg) {
    (void) arg;
    CURL *curl = curl_easy_init();
    struct curl_slist *hdrs = NULL;
    hdrs = curl_slist_append(hdrs, "Content-Type: application/x-sentry-envelope");
    hdrs = curl_slist_append(hdrs, sAuthHeader);
    for (;;) {
        SentryItem item;
        bool stopping;
        pthread_mutex_lock(&sMu);
        while (sQCount == 0 && !sStopping) pthread_cond_wait(&sCv, &sMu);
        if (sQCount == 0 && sStopping) {
            sWorkerDone = true;
            pthread_cond_broadcast(&sDoneCv);
            pthread_mutex_unlock(&sMu);
            break;
        }
        item = sQueue[sQHead];
        sQHead = (sQHead + 1) % Q_CAP;
        sQCount--;
        stopping = sStopping;
        pthread_mutex_unlock(&sMu);

        if (curl) sendItem(curl, hdrs, &item, stopping);
    }
    if (hdrs) curl_slist_free_all(hdrs);
    if (curl) curl_easy_cleanup(curl);
    return NULL;
}

static bool canSend(bool forceTest) {
    if (!sConfigured || !sStarted) return false;
    if (!forceTest && !g_machine.sentry.enabled) return false;
    return true;
}

static void enqueuePayload(const char *label, const char *data, size_t len) {
    if (!data || !len || len >= PAYLOAD_MAX) return;
    pthread_mutex_lock(&sMu);
    if (sQCount >= Q_CAP) {
        // drop oldest so newest telemetry (e.g. exit flush) still gets through
        sQHead = (sQHead + 1) % Q_CAP;
        sQCount--;
        sFailed++;
        snprintf(sLastErr, sizeof sLastErr, "queue full (dropped oldest)");
    }
    SentryItem *slot = &sQueue[sQTail];
    memcpy(slot->data, data, len);
    slot->data[len] = 0;
    slot->len = len;
    snprintf(slot->label, sizeof slot->label, "%s", label ? label : "envelope");
    sQTail = (sQTail + 1) % Q_CAP;
    sQCount++;
    pthread_cond_signal(&sCv);
    pthread_mutex_unlock(&sMu);
}

static bool isCustomUuid(const char *uuid) {
    return !uuid || !uuid[0] || strncmp(uuid, "custom:", 7) == 0;
}

// ---- public API ----
void sentryBegin(void) {
    Machine *m = &g_machine;
    genHex32(sTraceId);
    genAlnum16(sStreamSession);
    sMetricSeq = 0;

    const char *noEnv = getenv("RADIOCLOCK_NO_SENTRY");
    if (noEnv && noEnv[0] && strcmp(noEnv, "0") != 0) m->sentry.enabled = false;
    const char *testEnv = getenv("RADIOCLOCK_TEST");
    if (testEnv && testEnv[0] && strcmp(testEnv, "0") != 0) m->sentry.testMode = true;
    if (m->noAudio) m->sentry.testMode = true;

    const char *dsn = getenv("RADIOCLOCK_SENTRY_DSN");
    if (!dsn || !dsn[0]) dsn = SENTRY_DSN;
    sConfigured = parseDsn(dsn);
    m->sentry.configured = sConfigured;
    if (!sConfigured) {
        fprintf(stderr, "[sentry] disabled (no DSN configured)\n");
        return;
    }

    sStopping = false;
    sWorkerDone = false;
    if (pthread_create(&sThread, NULL, workerThread, NULL) == 0) {
        sStarted = true;
        fprintf(stderr, "[sentry] ready (%s, enabled=%s%s, session=%s)\n",
                SENTRY_ENV, m->sentry.enabled ? "on" : "off",
                m->sentry.testMode ? ", TEST MODE (test=1)" : "",
                sStreamSession);
    } else {
        sConfigured = false;
        m->sentry.configured = false;
        fprintf(stderr, "[sentry] failed to start worker thread\n");
    }
}

void sentryShutdown(void) {
    if (!sStarted) return;
    pthread_mutex_lock(&sMu);
    sStopping = true;
    pthread_cond_broadcast(&sCv);
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += 2;
    while (!sWorkerDone) {
        if (pthread_cond_timedwait(&sDoneCv, &sMu, &deadline) == ETIMEDOUT) break;
    }
    const bool done = sWorkerDone;
    pthread_mutex_unlock(&sMu);
    if (done) pthread_join(sThread, NULL);
    else pthread_detach(sThread);
    sStarted = false;
}

void sentryPoll(void) {
    if (!sConfigured) return;
    Machine *m = &g_machine;
    pthread_mutex_lock(&sMu);
    const uint32_t sent = sSent, failed = sFailed, queued = (uint32_t) sQCount;
    char err[96];
    snprintf(err, sizeof err, "%s", sLastErr);
    pthread_mutex_unlock(&sMu);
    if (m->sentry.sent != sent || m->sentry.failed != failed || m->sentry.queued != queued ||
        strcmp(m->sentry.lastErr, err) != 0) {
        m->sentry.sent = sent;
        m->sentry.failed = failed;
        m->sentry.queued = queued;
        snprintf(m->sentry.lastErr, sizeof m->sentry.lastErr, "%s", err);
        if (m->ui.screen == SCR_SETTINGS) requestRedraw();
    }
}

void sentrySetEnabled(bool on) {
    g_machine.sentry.enabled = on;
    configMarkDirty();
    requestRedraw();
}

static void emitMetricListen(const char *uuid, const char *name, const char *lang, const char *cc,
                             const char *codec, bool fg, double secs, bool forceTest) {
    if (!canSend(forceTest)) return;
    if (!forceTest && isCustomUuid(uuid)) return;
    if (!(secs >= 0.25) || !isfinite(secs)) return;
    const double val = round(secs * 10.0) / 10.0;
    const bool testTag = forceTest || g_machine.sentry.testMode;

    char iso[32];
    isoUtcNow(iso);
    const double ts = unixTimeSec();
    const uint64_t seq = sMetricSeq++;

    char buf[PAYLOAD_MAX];
    JBuf j = {buf, 0, sizeof buf, false};
    jraw(&j, "{\"dsn\":"); jstr(&j, sDsn);
    jraw(&j, ",\"sent_at\":"); jstr(&j, iso);
    jraw(&j, ",\"sdk\":{\"name\":\"" SENTRY_SDK_NAME "\",\"version\":\"" GIT_REV "\"}}\n");
    jraw(&j, "{\"type\":\"trace_metric\",\"item_count\":1,\"content_type\":\"application/vnd.sentry.items.trace-metric+json\"}\n");
    jfmt(&j, "{\"version\":2,\"items\":[{\"timestamp\":%.3f,\"trace_id\":\"%s\",\"name\":\"listen_s\","
             "\"type\":\"distribution\",\"unit\":\"second\",\"value\":%.1f,\"attributes\":{",
         ts, sTraceId, val);
    jAttrStr(&j, "station_uuid", uuid ? uuid : "", 40, false);
    jAttrStr(&j, "station_name", name ? name : "", 80, true);
    jAttrStr(&j, "language", lang ? lang : "", 32, true);
    jAttrStr(&j, "country", cc ? cc : "", 8, true);
    jAttrStr(&j, "codec", codec ? codec : "", 16, true);
    jAttrStr(&j, "env", SENTRY_ENV, 0, true);
    jAttrStr(&j, "fgbg", fg ? "fg" : "bg", 0, true);
    if (testTag) jAttrStr(&j, "test", "1", 0, true);
    jAttrSdk(&j, seq);
    jraw(&j, "}}]}\n");

    if (!j.overflow) enqueuePayload("listen_s", j.buf, j.len);
}

void sentryMetricListen(const char *uuid, const char *name, const char *lang, const char *cc,
                        const char *codec, bool fg, double secs) {
    emitMetricListen(uuid, name, lang, cc, codec, fg, secs, false);
}

void sentryMetricTtfs(const char *outcome, bool hls, const char *codec, double ms) {
    if (!canSend(false)) return;
    if (!outcome || !outcome[0] || !isfinite(ms) || ms < 0.0) return;
    const double val = round(ms);
    const bool testTag = g_machine.sentry.testMode;

    char iso[32];
    isoUtcNow(iso);
    const double ts = unixTimeSec();
    const uint64_t seq = sMetricSeq++;

    char buf[PAYLOAD_MAX];
    JBuf j = {buf, 0, sizeof buf, false};
    jraw(&j, "{\"dsn\":"); jstr(&j, sDsn);
    jraw(&j, ",\"sent_at\":"); jstr(&j, iso);
    jraw(&j, ",\"sdk\":{\"name\":\"" SENTRY_SDK_NAME "\",\"version\":\"" GIT_REV "\"}}\n");
    jraw(&j, "{\"type\":\"trace_metric\",\"item_count\":1,\"content_type\":\"application/vnd.sentry.items.trace-metric+json\"}\n");
    jfmt(&j, "{\"version\":2,\"items\":[{\"timestamp\":%.3f,\"trace_id\":\"%s\",\"name\":\"ttfs_ms\","
             "\"type\":\"distribution\",\"unit\":\"millisecond\",\"value\":%.0f,\"attributes\":{",
         ts, sTraceId, val);
    jAttrStr(&j, "outcome", outcome, 24, false);
    jAttrStr(&j, "env", SENTRY_ENV, 0, true);
    jAttrStr(&j, "transport", hls ? "hls" : "direct", 0, true);
    jAttrStr(&j, "proxied", "no", 0, true);
    jAttrStr(&j, "codec", (codec && codec[0]) ? codec : "unknown", 16, true);
    if (testTag) jAttrStr(&j, "test", "1", 0, true);
    jAttrSdk(&j, seq);
    jraw(&j, "}}]}\n");

    if (!j.overflow) enqueuePayload("ttfs_ms", j.buf, j.len);
}

static void emitStreamEvent(bool success, const char *uuid, const char *reason, bool forceTest) {
    if (!canSend(forceTest)) return;
    if (!forceTest && isCustomUuid(uuid)) return;
    const bool testTag = forceTest || g_machine.sentry.testMode;
    const char *outcome = success ? "success" : "failure";
    const char *msg = success ? "stream_success" : "stream_failure";
    const char *level = success ? "info" : "warning";

    char evid[33], iso[32];
    genHex32(evid);
    isoUtcNow(iso);
    const double ts = unixTimeSec();

    char buf[PAYLOAD_MAX];
    JBuf j = {buf, 0, sizeof buf, false};
    jfmt(&j, "{\"event_id\":\"%s\",\"dsn\":", evid);
    jstr(&j, sDsn);
    jraw(&j, ",\"sent_at\":"); jstr(&j, iso);
    jraw(&j, ",\"sdk\":{\"name\":\"" SENTRY_SDK_NAME "\",\"version\":\"" GIT_REV "\"}}\n");
    jraw(&j, "{\"type\":\"event\",\"content_type\":\"application/json\"}\n");
    jfmt(&j, "{\"event_id\":\"%s\",\"timestamp\":%.3f,\"platform\":\"c\",\"level\":\"%s\","
             "\"release\":\"" GIT_REV "\",\"environment\":\"" SENTRY_ENV "\","
             "\"message\":{\"formatted\":\"%s\"},\"fingerprint\":[\"stream-health\",\"%s\"],"
             "\"sdk\":{\"name\":\"" SENTRY_SDK_NAME "\",\"version\":\"" GIT_REV "\"},\"tags\":{"
             "\"stream_event\":\"1\",\"stream_outcome\":\"%s\",\"station_uuid\":",
         evid, ts, level, msg, outcome, outcome);
    jstrN(&j, uuid ? uuid : "", 40);
    jraw(&j, ",\"stream_reason\":");
    jstrN(&j, (reason && reason[0]) ? reason : (success ? "sound" : "failed"), 64);
    jfmt(&j, ",\"stream_session\":\"%s\"", sStreamSession);
    if (testTag) jraw(&j, ",\"test\":\"1\"");
    jraw(&j, "}}\n");

    if (!j.overflow) enqueuePayload(msg, j.buf, j.len);
}

void sentryStreamEvent(bool success, const char *uuid, const char *reason) {
    emitStreamEvent(success, uuid, reason, false);
}

void sentrySendTest(void) {
    if (!sConfigured || !sStarted) return;
    const char *uuid = g_machine.rm.playUuid[0] ? g_machine.rm.playUuid : "00000000-0000-0000-0000-000000000000";
    const char *name = g_machine.rm.playName[0] ? g_machine.rm.playName : "radioclock-test";
    emitMetricListen(uuid, name, g_machine.rm.playLang, g_machine.rm.playCc,
                     g_machine.rm.playCodec[0] ? g_machine.rm.playCodec : "mp3",
                     g_machine.rm.playFg, 1.0, true);
    emitStreamEvent(true, uuid, "test", true);
}
