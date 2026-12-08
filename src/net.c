// Trending + flagged lists from the web app (https://wilyarti.github.io/Radio-browser/), fetched with libcurl on
// a worker thread (never on the UI thread). The worker parses into staging buffers; netPoll() publishes the
// result into g_machine on the main thread. Parsing reuses the firmware's rm_parse.c unchanged.
#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  define NOGDI
#  define NOUSER
#endif
#include <curl/curl.h>
#include "rc.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
    curl_easy_setopt(c, CURLOPT_USERAGENT, "radioclock-native/" GIT_REV);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
#if defined(_WIN32) && defined(CURLSSLOPT_NATIVE_CA)
    curl_easy_setopt(c, CURLOPT_SSL_OPTIONS, (long) CURLSSLOPT_NATIVE_CA);
#endif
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
        while (atomic_load(&sDone)) rcSleepMs(50);   // previous not published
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
