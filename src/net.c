// Trending + flagged lists from the web app (https://wilyarti.github.io/Radio-browser/), fetched with libcurl on
// a worker thread (never on the UI thread). The worker parses into staging buffers; netPoll() publishes the
// result into g_machine on the main thread. Parsing reuses the firmware's rm_parse.c unchanged.
#include "rc.h"
#include <curl/curl.h>
#include <pthread.h>
#include <stdatomic.h>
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
#define SENTRY_DSN ""
#endif

#define kTrendUrl "https://wilyarti.github.io/Radio-browser/trending.json"
#define kFlagUrl  "https://wilyarti.github.io/Radio-browser/flagged.json"

// worker scratch + staging (exempt: buffers owned by the fetch thread until published)
static pthread_t sThread;
static pthread_mutex_t sMu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t sCv = PTHREAD_COND_INITIALIZER;
static bool sWant, sStarted;
static atomic_int sDone;            // 1 = staging holds a finished fetch
static RmTrending sStageTrend;
static int sStageTrendRc;
static char sStageErr[96];
static char (*sFlagged)[40];        // RM_FLAGGED_MAX rows, published table
static char (*sStageFlagged)[40];
static int sStageFlaggedN;

typedef struct { char *p; size_t n, cap; } Buf;

static size_t onData(char *ptr, size_t sz, size_t nm, void *ud) {
    Buf *b = ud;
    const size_t add = sz * nm;
    if (b->n + add + 1 > b->cap) {
        if (b->n + add + 1 > 4u * 1024 * 1024) return 0;
        size_t cap = b->cap ? b->cap * 2 : 65536;
        while (cap < b->n + add + 1) cap *= 2;
        char *q = realloc(b->p, cap);
        if (!q) return 0;
        b->p = q;
        b->cap = cap;
    }
    memcpy(b->p + b->n, ptr, add);
    b->n += add;
    b->p[b->n] = 0;
    return add;
}

static bool fetch(const char *url, Buf *b, char *err, size_t errn) {
    CURL *c = curl_easy_init();
    if (!c) { snprintf(err, errn, "curl init failed"); return false; }
    memset(b, 0, sizeof *b);
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, onData);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, b);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "radioclock-linux/" GIT_REV);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    const CURLcode rc = curl_easy_perform(c);
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(c);
    if (rc != CURLE_OK) { snprintf(err, errn, "%s", curl_easy_strerror(rc)); free(b->p); b->p = NULL; return false; }
    if (code != 200) { snprintf(err, errn, "HTTP %ld", code); free(b->p); b->p = NULL; return false; }
    if (!b->p) { snprintf(err, errn, "empty reply"); return false; }
    return true;
}

static void *worker(void *arg) {
    (void) arg;
    for (;;) {
        pthread_mutex_lock(&sMu);
        while (!sWant) pthread_cond_wait(&sCv, &sMu);
        sWant = false;
        pthread_mutex_unlock(&sMu);
        while (atomic_load(&sDone)) { struct timespec ts = {0, 50000000}; nanosleep(&ts, NULL); }   // previous not published
        Buf b;
        sStageErr[0] = 0;
        sStageTrendRc = -1;
        memset(&sStageTrend, 0, sizeof sStageTrend);
        if (fetch(kTrendUrl, &b, sStageErr, sizeof sStageErr)) {
            sStageTrendRc = rmParseTrending(b.p, &sStageTrend);
            if (sStageTrendRc < 0) snprintf(sStageErr, sizeof sStageErr, "trending.json parse failed");
            free(b.p);
        }
        char ferr[96];
        sStageFlaggedN = -1;
        if (fetch(kFlagUrl, &b, ferr, sizeof ferr)) {
            sStageFlaggedN = rmParseFlagged(b.p, sStageFlagged, RM_FLAGGED_MAX);
            free(b.p);
        } else fprintf(stderr, "[net] flagged.json: %s\n", ferr);
        atomic_store(&sDone, 1);
    }
    return NULL;
}

void netBegin(void) {
    curl_global_init(CURL_GLOBAL_DEFAULT);
    sFlagged = calloc(RM_FLAGGED_MAX, 40);
    sStageFlagged = calloc(RM_FLAGGED_MAX, 40);
    pthread_create(&sThread, NULL, worker, NULL);
    pthread_detach(sThread);
    sStarted = true;
    netRefresh();
}

void netRefresh(void) {
    if (!sStarted) return;
    g_machine.rm.trendState = 1;
    g_machine.rm.trendErr[0] = 0;
    pthread_mutex_lock(&sMu);
    sWant = true;
    pthread_cond_signal(&sCv);
    pthread_mutex_unlock(&sMu);
}

void netPoll(void) {
    if (!atomic_load(&sDone)) return;
    Machine *m = &g_machine;
    if (sStageTrendRc >= 0) {
        m->rm.trending = sStageTrend;
        m->rm.trendingOk = true;
        m->rm.trendState = 2;
        fprintf(stderr, "[net] trending 24h=%u 7d=%u (%s)\n", m->rm.trending.n[0], m->rm.trending.n[1], m->rm.trending.generated);
    } else {
        m->rm.trendState = 3;
        snprintf(m->rm.trendErr, sizeof m->rm.trendErr, "%s", sStageErr[0] ? sStageErr : "fetch failed");
        fprintf(stderr, "[net] trending: %s\n", m->rm.trendErr);
    }
    if (sStageFlaggedN >= 0) {
        memcpy(sFlagged, sStageFlagged, (size_t) RM_FLAGGED_MAX * 40);
        m->rm.flaggedN = sStageFlaggedN;
        m->rm.flaggedOk = true;
    }
    atomic_store(&sDone, 0);
    if (m->ui.overlay == OV_TREND) rmFillList(m->rm.trendingWin ? RM_LIST_TREND_7D : RM_LIST_TREND_24H, NULL, 0);
    requestRedraw();
}

const char (*netFlagged(void))[40] { return (const char (*)[40]) sFlagged; }

// Sentry envelope sender. The DSN is intentionally loaded from the local, ignored
// SECRETS.h; listen sessions are queued and posted off the UI thread using libcurl.
#define SENTRY_QUEUE_CAP 32
#define SENTRY_ENVELOPE_CAP 1024
static struct { uint32_t seconds; } sSentryQueue[SENTRY_QUEUE_CAP];
static unsigned sSentryHead, sSentryTail;
static pthread_mutex_t sSentryMu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t sSentryCv = PTHREAD_COND_INITIALIZER;
static pthread_t sSentryThread;
static bool sSentryStarted, sSentryStopping;
static bool sListenActive;
static uint32_t sListenLastMs, sListenAccumMs;
static char sListenStream[kUrlMax];

static bool sentryDsnParts(char *endpoint, size_t endpointN, char *publicKey, size_t keyN) {
    const char *dsn = SENTRY_DSN;
    if (strncmp(dsn, "https://", 8) != 0) return false;
    const char *authority = dsn + 8;
    const char *at = strchr(authority, '@');
    const char *path = at ? strchr(at + 1, '/') : NULL;
    const char *project = path ? strrchr(path, '/') : NULL;
    if (!at || !path || !project || !project[1] || project == path) return false;
    const size_t keyLen = (size_t) (at - authority);
    const size_t hostLen = (size_t) (path - (at + 1));
    const size_t prefixLen = (size_t) (project - path);
    if (!keyLen || !hostLen || keyLen >= keyN) return false;
    char host[256], prefix[256];
    if (hostLen >= sizeof host || prefixLen >= sizeof prefix) return false;
    memcpy(publicKey, authority, keyLen);
    publicKey[keyLen] = 0;
    memcpy(host, at + 1, hostLen);
    host[hostLen] = 0;
    memcpy(prefix, path, prefixLen);
    prefix[prefixLen] = 0;
    const int n = snprintf(endpoint, endpointN, "https://%s%s/api/%s/envelope/", host, prefix, project + 1);
    return n > 0 && (size_t) n < endpointN;
}

static void sentryEventId(char out[33]) {
    unsigned char bytes[16];
    FILE *f = fopen("/dev/urandom", "rb");
    const bool got = f && fread(bytes, 1, sizeof bytes, f) == sizeof bytes;
    if (f) fclose(f);
    if (!got) {
        uint64_t seed = (uint64_t) time(NULL) ^ ((uint64_t) getpid() << 32) ^ (uintptr_t) out;
        for (size_t i = 0; i < sizeof bytes; i++) { seed = seed * 6364136223846793005ULL + 1; bytes[i] = (unsigned char) (seed >> 32); }
    }
    for (size_t i = 0; i < sizeof bytes; i++) snprintf(out + i * 2, 3, "%02x", bytes[i]);
    out[32] = 0;
}

static void sentrySendListen(uint32_t seconds) {
    char endpoint[512], key[128], eventId[33], timestamp[32];
    if (!sentryDsnParts(endpoint, sizeof endpoint, key, sizeof key)) return;
    sentryEventId(eventId);
    time_t now = time(NULL);
    struct tm tm;
    gmtime_r(&now, &tm);
    strftime(timestamp, sizeof timestamp, "%Y-%m-%dT%H:%M:%SZ", &tm);

    char envelope[SENTRY_ENVELOPE_CAP];
    const int n = snprintf(envelope, sizeof envelope,
        "{\"event_id\":\"%s\",\"sent_at\":\"%s\",\"sdk\":{\"name\":\"radio-clock-native\",\"version\":\"1\"}}\n"
        "{\"type\":\"event\",\"content_type\":\"application/json\"}\n"
        "{\"event_id\":\"%s\",\"timestamp\":\"%s\",\"platform\":\"c\",\"level\":\"info\",\"logger\":\"radioclock.listen\",\"message\":\"Radio listen session\",\"extra\":{\"listen_seconds\":%u}}\n",
        eventId, timestamp, eventId, timestamp, seconds);
    if (n <= 0 || (size_t) n >= sizeof envelope) return;

    char auth[256];
    snprintf(auth, sizeof auth, "X-Sentry-Auth: Sentry sentry_version=7, sentry_client=radio-clock-native/1, sentry_key=%s", key);
    struct curl_slist *headers = NULL;
    headers = curl_slist_append(headers, "Content-Type: application/x-sentry-envelope");
    headers = curl_slist_append(headers, auth);
    CURL *curl = curl_easy_init();
    if (curl) {
        curl_easy_setopt(curl, CURLOPT_URL, endpoint);
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, envelope);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long) n);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 5L);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 10L);
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(curl, CURLOPT_USERAGENT, "radio-clock-native/1");
        (void) curl_easy_perform(curl); // telemetry failures must not affect playback
        curl_easy_cleanup(curl);
    }
    curl_slist_free_all(headers);
}

static void *sentryWorker(void *unused) {
    (void) unused;
    for (;;) {
        pthread_mutex_lock(&sSentryMu);
        while (sSentryHead == sSentryTail && !sSentryStopping) pthread_cond_wait(&sSentryCv, &sSentryMu);
        if (sSentryHead == sSentryTail && sSentryStopping) { pthread_mutex_unlock(&sSentryMu); break; }
        const uint32_t seconds = sSentryQueue[sSentryHead].seconds;
        sSentryHead = (sSentryHead + 1) % SENTRY_QUEUE_CAP;
        pthread_mutex_unlock(&sSentryMu);
        sentrySendListen(seconds);
    }
    return NULL;
}

void sentryBegin(void) {
    char endpoint[512], key[128];
    if (!sentryDsnParts(endpoint, sizeof endpoint, key, sizeof key)) return;
    if (pthread_create(&sSentryThread, NULL, sentryWorker, NULL) == 0) sSentryStarted = true;
}

static void sentryQueueListen(uint32_t ms) {
    if (!sSentryStarted || ms < 1000) return;
    pthread_mutex_lock(&sSentryMu);
    const unsigned next = (sSentryTail + 1) % SENTRY_QUEUE_CAP;
    if (next != sSentryHead) {
        sSentryQueue[sSentryTail].seconds = ms / 1000;
        sSentryTail = next;
        pthread_cond_signal(&sSentryCv);
    }
    pthread_mutex_unlock(&sSentryMu);
}

void sentryListenTick(void) {
    if (!sSentryStarted) return;
    Machine *m = &g_machine;
    const uint32_t now = millis();
    const bool wanted = m->audio.playing && m->audio.stream[0];
    const bool sameStream = sListenActive && wanted && strcmp(sListenStream, m->audio.stream) == 0;
    if (sListenActive && !sameStream) {
        if (m->audio.sound) {
            const uint32_t dt = now - sListenLastMs;
            if (dt < 120000) sListenAccumMs += dt;
        }
        sentryQueueListen(sListenAccumMs);
        sListenActive = false;
        sListenAccumMs = 0;
    }
    if (wanted && !sListenActive) {
        snprintf(sListenStream, sizeof sListenStream, "%s", m->audio.stream);
        sListenActive = true;
        sListenLastMs = now;
    } else if (sListenActive) {
        const uint32_t dt = now - sListenLastMs;
        if (m->audio.sound && dt < 120000) sListenAccumMs += dt;
        sListenLastMs = now;
    }
}

void sentryShutdown(void) {
    if (!sSentryStarted) return;
    // Queue the final session before asking the worker to drain and exit.
    Machine *m = &g_machine;
    const uint32_t now = millis();
    if (sListenActive) {
        if (m->audio.sound) {
            const uint32_t dt = now - sListenLastMs;
            if (dt < 120000) sListenAccumMs += dt;
        }
        sentryQueueListen(sListenAccumMs);
        sListenActive = false;
    }
    pthread_mutex_lock(&sSentryMu);
    sSentryStopping = true;
    pthread_cond_signal(&sSentryCv);
    pthread_mutex_unlock(&sSentryMu);
    pthread_join(sSentryThread, NULL);
    sSentryStarted = false;
}
