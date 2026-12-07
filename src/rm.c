// Radio Map glue: loads radiomap/ (star / geo / world / neigh via the firmware's rm_data.c) and radiodb/
// (search.bin via sdb.c), checks that both come from the same build (dataset hash), and builds the lists the
// panel shows: Trending, History, For you, Similar, Suggested and the MIX queue. Logic follows src/rm_app.cpp.
#include "rc.h"
#include "rm_data.h"
#include "rm_history.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

static uint32_t unixNow(void) {
    const time_t t = time(NULL);
    return t > 1600000000 ? (uint32_t) t : 0;
}

static void computeSetStale(void) {
    Machine *m = &g_machine;
    m->rm.setStale = false;
    if (m->rm.setHash && m->rm.searchSetHash && m->rm.setHash != m->rm.searchSetHash) m->rm.setStale = true;
    else if (m->rm.setHash && !m->rm.searchSetHash && sdbLoaded()) m->rm.setStale = true;
    else if (m->rm.neighSetHash && m->rm.setHash && m->rm.neighSetHash != m->rm.setHash) m->rm.setStale = true;
}

void rmBegin(void) {
    Machine *m = &g_machine;
    char dir[600], err[96] = "";
    snprintf(dir, sizeof dir, "%s/radiomap", m->dataDir);
    rmDataLoad(dir, err, sizeof err);
    m->rm.starN = (uint32_t) rmStarCount();
    m->rm.geoN = (uint32_t) rmGeoCount();
    m->rm.starLoaded = m->rm.starN > 0;
    m->rm.geoLoaded = m->rm.geoN > 0;
    m->rm.worldLoaded = rmWorldLoaded() != 0;
    m->rm.neighLoaded = rmNeighLoaded() != 0;
    snprintf(m->rm.mapErr, sizeof m->rm.mapErr, "%s", err);
    m->rm.setHash = rmStarSetHash();
    m->rm.neighSetHash = rmNeighSetHash();
    char hist[600];
    configPath(hist, sizeof hist, "history.bin");
    m->rm.histLoaded = rmHistoryLoad(hist) == 0;

    snprintf(dir, sizeof dir, "%s/radiodb", m->dataDir);
    char serr[96] = "";
    m->rm.searchOk = sdbLoad(dir, serr, sizeof serr);
    snprintf(m->rm.searchErr, sizeof m->rm.searchErr, "%s", m->rm.searchOk ? "" : serr);
    m->rm.searchSetHash = sdbSetHash();
    computeSetStale();
    fprintf(stderr, "[rm] data %s: star=%u geo=%u world=%d neigh=%d hist=%d search=%u | hash map=%08x search=%08x neigh=%08x -> %s%s%s\n",
            m->dataDir, (unsigned) m->rm.starN, (unsigned) m->rm.geoN, m->rm.worldLoaded, m->rm.neighLoaded, rmHistoryCount(),
            (unsigned) sdbCount(), (unsigned) m->rm.setHash, (unsigned) m->rm.searchSetHash, (unsigned) m->rm.neighSetHash,
            m->rm.setStale ? "STALE (radiomap/ and radiodb/ are from different builds)" : "ok",
            m->rm.searchOk ? "" : " | search.bin: ", m->rm.searchOk ? "" : m->rm.searchErr);
    if (err[0]) fprintf(stderr, "[rm] radiomap: %s\n", err);
}

void rmSearchMissText(char *out, size_t n) {
    if (!sdbLoaded()) snprintf(out, n, "search.bin not loaded: %s", g_machine.rm.searchErr[0] ? g_machine.rm.searchErr : "missing");
    else if (g_machine.rm.setStale) snprintf(out, n, "map data out of date");
    else snprintf(out, n, "not in search.bin");
}

int rmFlaggedUuid(const char *uuid) {
    if (!uuid || !uuid[0] || !g_machine.rm.flaggedN) return 0;
    const char (*t)[40] = netFlagged();
    for (int i = 0; i < g_machine.rm.flaggedN; i++) if (!strcasecmp(t[i], uuid)) return 1;
    return 0;
}

void rmMeta(const RdbStation *st, char *out, size_t n) {
    char br[16] = "";
    if (st->bitrate) snprintf(br, sizeof br, " %uk", (unsigned) st->bitrate);
    snprintf(out, n, "%s|%s%s%s|%s", st->country[0] ? st->country : st->cc, st->codec, st->hls ? " HLS" : "", br, st->lang);
}

static bool isHlsUrl(const char *url) {
    if (!url) return false;
    for (const char *p = url; *p; p++) {
        if (p[0] == '.' && (p[1] == 'm' || p[1] == 'M') && p[2] == '3' &&
            (p[3] == 'u' || p[3] == 'U') && p[4] == '8')
            return true;
    }
    return false;
}

static void finishTtfs(const char *outcome) {
    Machine *m = &g_machine;
    if (!m->rm.ttfsActive) return;
    const uint32_t dt = millis() - m->rm.ttfsStartMs;
    const char *codec = m->rm.ttfsCodec[0] ? m->rm.ttfsCodec : (m->audio.codec[0] ? m->audio.codec : "unknown");
    sentryMetricTtfs(outcome, m->rm.ttfsHls, codec, (double) dt);
    m->rm.ttfsActive = false;
}

// ---- listen accounting -> history.bin + Sentry listen_s (30 s batches + stop / switch / focus) ----
static void flushListen(int end) {
    Machine *m = &g_machine;
    if (!m->rm.listenOpen) return;
    const uint32_t now = millis();
    if (m->rm.heard && m->audio.sound && m->rm.lastListenMs) {
        const uint32_t dt = now - m->rm.lastListenMs;
        if (dt < 120000) m->rm.listenAccumMs += dt;
    }
    m->rm.lastListenMs = now;
    const uint32_t add = m->rm.listenAccumMs - m->rm.listenFlushedMs;
    uint8_t u[16];
    if (add >= 250 && rmParseUuid(m->rm.playUuid, u)) {
        rmHistoryNote(u, (add + 50) / 100, 0, 0, unixNow());
        const char *codec = m->rm.playCodec[0] ? m->rm.playCodec : m->audio.codec;
        sentryMetricListen(m->rm.playUuid, m->rm.playName, m->rm.playLang, m->rm.playCc, codec, m->rm.playFg,
                           (double) add / 1000.0);
        m->rm.listenFlushedMs += add;
    }
    if (end) {
        if (m->rm.listenAccumMs < 10000 && rmParseUuid(m->rm.playUuid, u)) rmHistoryNote(u, 0, 0, 1, unixNow());
        m->rm.listenOpen = false;
        m->rm.heard = false;
    }
}

void rmOnPlayStart(const char *uuid, const char *name, const char *lang, const char *cc, const char *codec, bool hls) {
    Machine *m = &g_machine;
    flushListen(1);
    finishTtfs("superseded");
    snprintf(m->rm.playUuid, sizeof m->rm.playUuid, "%s", uuid ? uuid : "");
    snprintf(m->rm.playName, sizeof m->rm.playName, "%s", name ? name : "");
    snprintf(m->rm.playLang, sizeof m->rm.playLang, "%s", lang ? lang : "");
    snprintf(m->rm.playCc, sizeof m->rm.playCc, "%s", cc ? cc : "");
    snprintf(m->rm.playCodec, sizeof m->rm.playCodec, "%s", codec ? codec : "");
    m->rm.playHls = hls;
    m->rm.playSeq++;
    m->rm.streamSuccessSent = false;
    m->rm.streamFailureSent = false;
    m->rm.listenOpen = true;
    m->rm.heard = false;
    m->rm.listenAccumMs = m->rm.listenFlushedMs = 0;
    const uint32_t now = millis();
    m->rm.lastListenMs = now;
    m->rm.ttfsActive = true;
    m->rm.ttfsStartMs = now;
    m->rm.ttfsHls = hls;
    snprintf(m->rm.ttfsCodec, sizeof m->rm.ttfsCodec, "%s", codec ? codec : "");
    uint8_t u[16];
    if (uuid && rmParseUuid(uuid, u)) rmHistoryNote(u, 0, 1, 0, unixNow());
}

void rmOnTuneUrl(const char *url) {
    Machine *m = &g_machine;
    const bool hls = isHlsUrl(url);
    const uint32_t now = millis();
    // If rmOnPlayStart just initiated TTFS for this tune, keep its metadata and just OR in URL-based HLS detection.
    if (m->rm.ttfsActive && m->rm.listenOpen && !m->rm.heard && (now - m->rm.ttfsStartMs) < 50) {
        if (hls) { m->rm.ttfsHls = true; m->rm.playHls = true; }
        return;
    }
    finishTtfs("superseded");
    m->rm.playSeq++;
    m->rm.streamSuccessSent = false;
    m->rm.streamFailureSent = false;
    m->rm.ttfsActive = true;
    m->rm.ttfsStartMs = now;
    m->rm.ttfsHls = hls;
    m->rm.ttfsCodec[0] = 0;
}

void rmOnSound(void) {
    Machine *m = &g_machine;
    const uint32_t now = millis();
    if (m->rm.listenOpen) {
        if (!m->rm.heard) m->rm.heard = true;
        m->rm.lastListenMs = now;
    }
    if (m->rm.ttfsActive) {
        if (!m->rm.ttfsCodec[0] && m->audio.codec[0])
            snprintf(m->rm.ttfsCodec, sizeof m->rm.ttfsCodec, "%s", m->audio.codec);
        finishTtfs("sound");
    }
    if (m->rm.playUuid[0] && !m->rm.streamSuccessSent) {
        m->rm.streamSuccessSent = true;
        sentryStreamEvent(true, m->rm.playUuid, "sound");
    }
}

void rmOnStreamError(const char *reason) {
    Machine *m = &g_machine;
    flushListen(1);
    finishTtfs("error");
    if (m->rm.playUuid[0] && !m->rm.streamFailureSent) {
        m->rm.streamFailureSent = true;
        sentryStreamEvent(false, m->rm.playUuid, (reason && reason[0]) ? reason : "failed");
    }
}

void rmOnFocusChange(bool fg) {
    Machine *m = &g_machine;
    if (fg == m->rm.playFg) return;
    if (m->rm.listenOpen && m->rm.heard && m->audio.sound) flushListen(0);
    m->rm.playFg = fg;
}

void rmClearPlay(void) {
    flushListen(1);
    finishTtfs("superseded");
    Machine *m = &g_machine;
    m->rm.playUuid[0] = m->rm.playName[0] = m->rm.playLang[0] = m->rm.playCc[0] = m->rm.playCodec[0] = 0;
    m->rm.playHls = false;
}

void rmOnStop(void) {
    flushListen(1);
    finishTtfs("superseded");
}

void rmHistorySaveNow(void) {
    if (!rmHistoryDirty()) return;
    char p[600];
    configPath(p, sizeof p, "history.bin");
    rmHistorySave(p);
}

void rmTick(void) {
    Machine *m = &g_machine;
    const uint32_t now = millis();
    if (m->rm.listenOpen && m->rm.heard) {
        if (m->audio.sound && m->rm.lastListenMs) {
            const uint32_t dt = now - m->rm.lastListenMs;
            if (dt < 120000) m->rm.listenAccumMs += dt;
        }
        m->rm.lastListenMs = now;
        if (m->rm.listenAccumMs - m->rm.listenFlushedMs >= 30000) flushListen(0);
    }
    static uint32_t lastSave;   // pacing only
    if (rmHistoryDirty() && now - lastSave > 60000) { lastSave = now; rmHistorySaveNow(); }
}

// ---- lists ----
const char *rmListTitle(int kind) {
    switch (kind) {
        case RM_LIST_TREND_24H: case RM_LIST_TREND_7D: return "TRENDING";
        case RM_LIST_HISTORY: return "HISTORY";
        case RM_LIST_FORYOU: return "FOR YOU";
        case RM_LIST_SIMILAR: return "SIMILAR";
        case RM_LIST_SUGGEST: return "SUGGESTED";
        default: return "LIST";
    }
}

static int pushRec(uint32_t rec) {
    Machine *m = &g_machine;
    if (m->rm.listN >= kListMax) return 0;
    m->rm.listRec[m->rm.listN++] = rec;
    return 1;
}

static void pushStars(const int32_t *star, int n) {
    for (int i = 0; i < n; i++) {
        const RmStarRec *s = rmStarAt((uint32_t) star[i]);
        if (!s) continue;
        const int rec = sdbFindUuid(s->uuid);
        if (rec >= 0) pushRec((uint32_t) rec);
    }
}

int rmFillList(int kind, char *err, size_t errn) {
    Machine *m = &g_machine;
    if (err && errn) err[0] = 0;
    m->rm.listKind = kind;
    m->rm.listN = 0;
    m->rm.listPage = 0;
    m->rm.listSel = -1;
    snprintf(m->rm.listTitle, sizeof m->rm.listTitle, "%s", rmListTitle(kind));
    if (kind == RM_LIST_TREND_24H || kind == RM_LIST_TREND_7D) {
        const int w = kind == RM_LIST_TREND_7D;
        if (!m->rm.trendingOk) {
            if (err) {
                if (m->rm.trendState == 1) snprintf(err, errn, "loading trending...");
                else if (m->rm.trendState == 3) snprintf(err, errn, "%s", m->rm.trendErr);
                else snprintf(err, errn, "trending not fetched yet");
            }
            return 0;
        }
        for (int i = 0; i < m->rm.trending.n[w]; i++) {
            const int rec = sdbFindUuidStr(m->rm.trending.item[w][i].uuid);
            if (rec >= 0) pushRec((uint32_t) rec);
        }
        if (!m->rm.listN && err) {
            if (!sdbLoaded()) rmSearchMissText(err, errn);
            else if (m->rm.trending.n[w]) snprintf(err, errn, "%u trending, none in search.bin%s", (unsigned) m->rm.trending.n[w],
                                                  m->rm.setStale ? " (map data out of date)" : "");
            else snprintf(err, errn, "trending list is empty");
        }
        return m->rm.listN;
    }
    if (kind == RM_LIST_HISTORY) {
        const RmHistRec *rows[128];
        const int n = rmHistoryListRecent(rows, 128);
        for (int i = 0; i < n; i++) {
            const int rec = sdbFindUuid(rows[i]->uuid);
            if (rec >= 0) pushRec((uint32_t) rec);
        }
        return m->rm.listN;
    }
    if (kind == RM_LIST_SUGGEST) {
        int32_t star[128];
        int seeds = 0;
        const int n = rmSuggest(star, 128, &seeds);
        pushStars(star, n);
        if (!m->rm.listN && err) {
            if (!m->rm.starLoaded) snprintf(err, errn, "needs star.bin in radiomap/");
            else if (!seeds) snprintf(err, errn, "play a station or save some with the heart first");
            else snprintf(err, errn, "no neighbours found (neigh.bin missing?)");
        }
        return m->rm.listN;
    }
    if (kind == RM_LIST_SIMILAR || kind == RM_LIST_FORYOU) {
        int32_t star[128];
        uint8_t u[16];
        int n;
        if (kind == RM_LIST_SIMILAR) {
            if (!rmParseUuid(m->rm.playUuid, u)) { if (err) snprintf(err, errn, "no current station uuid"); return 0; }
            n = rmSimilar(u, star, 64);
        } else n = rmForYou(star, 64);
        pushStars(star, n);
        return m->rm.listN;
    }
    return 0;
}

static bool playRecRaw(uint32_t rec) {
    RdbStation s;
    if (!sdbStationAt(rec, &s) || !sdbLoadUrl(&s)) return false;
    g_machine.currentStation = -1;
    g_machine.play.source = PLAYSRC_RMAP;
    rmOnPlayStart(s.uuid, s.name, s.lang, s.cc, s.codec, s.hls);
    tuneUrl(s.url);
    return true;
}

bool rmPlayUuid(const char *uuid) {
    const int rec = sdbFindUuidStr(uuid);
    if (rec < 0) return false;
    g_machine.play.count = 0;
    return playRecRaw((uint32_t) rec);
}

bool rmPlayRec(uint32_t rec, const char *label) {
    g_machine.play.count = 0;
    snprintf(g_machine.play.label, sizeof g_machine.play.label, "%s", label ? label : "");
    return playRecRaw(rec);
}

bool rmPlayListAt(int index) {
    Machine *m = &g_machine;
    if (index < 0 || index >= m->rm.listN) return false;
    const int n = m->rm.listN > kPlayQueueMax ? kPlayQueueMax : m->rm.listN;
    for (int i = 0; i < n; i++) m->play.recs[i] = m->rm.listRec[i];
    m->play.count = n;
    m->play.index = index;
    snprintf(m->play.label, sizeof m->play.label, "%s", m->rm.listTitle);
    m->rm.listSel = index;
    return playRecRaw(m->rm.listRec[index]);
}

bool rmStartMix(const uint8_t uuid[16]) {
    Machine *m = &g_machine;
    int32_t stars[64];
    int n = 0;
    const int32_t self = rmStarIndexByUuid(uuid);
    if (self >= 0 && rmNeighLoaded()) n = rmNeighAt((uint32_t) self, stars, 63);
    if (n <= 0) n = rmSimilar(uuid, stars, 63);
    m->rm.listKind = RM_LIST_SIMILAR;
    m->rm.listN = 0;
    m->rm.listPage = 0;
    m->rm.listSel = 0;
    snprintf(m->rm.listTitle, sizeof m->rm.listTitle, "MIX");
    const int rec = sdbFindUuid(uuid);
    if (rec >= 0) m->rm.listRec[m->rm.listN++] = (uint32_t) rec;
    for (int i = 0; i < n && m->rm.listN < kListMax; i++) {
        const RmStarRec *s = rmStarAt((uint32_t) stars[i]);
        if (!s) continue;
        const int r = sdbFindUuid(s->uuid);
        if (r >= 0 && r != rec) m->rm.listRec[m->rm.listN++] = (uint32_t) r;
    }
    if (!m->rm.listN) return false;
    return rmPlayListAt(0);
}

// top-k by cosine over star.bin vectors (scalar scan, 50k x 64)
static int topK(const int8_t *q, int skip, bool historyPenalty, int32_t *starOut, int maxn) {
    int32_t bestI[128];
    float bestS[128];
    const int k = maxn < 128 ? maxn : 128;
    int nbest = 0;
    const int N = rmStarCount();
    for (int i = 0; i < N; i++) {
        if (i == skip) continue;
        const RmStarRec *s = rmStarAt((uint32_t) i);
        if (!s || (s->x == 65535 && s->y == 65535)) continue;
        int32_t dot = 0;
        for (int d = 0; d < RM_DIM; d++) dot += (int32_t) q[d] * s->vec[d];
        float sc = (float) dot * s->inv_norm;
        if (historyPenalty) {
            const RmHistRec *h = rmHistoryByUuid(s->uuid);
            if (h) sc *= (h->n && h->k * 2 >= h->n) ? 0.3f : 0.7f;
        }
        int j = nbest;
        if (nbest < k) nbest++;
        else if (sc <= bestS[k - 1]) continue;
        else j = k - 1;
        while (j > 0 && bestS[j - 1] < sc) { bestS[j] = bestS[j - 1]; bestI[j] = bestI[j - 1]; j--; }
        bestS[j] = sc;
        bestI[j] = i;
    }
    for (int i = 0; i < nbest; i++) starOut[i] = bestI[i];
    return nbest;
}

int rmSimilar(const uint8_t uuid[16], int32_t *starOut, int maxn) {
    if (!uuid || maxn <= 0 || !rmStarCount()) return 0;
    const int32_t self = rmStarIndexByUuid(uuid);
    if (self < 0) return 0;
    const RmStarRec *q = rmStarAt((uint32_t) self);
    return q ? topK(q->vec, self, false, starOut, maxn) : 0;
}

int rmForYou(int32_t *starOut, int maxn) {
    if (maxn <= 0 || !rmStarCount() || !rmHistoryCount()) return 0;
    float taste[RM_DIM] = {0};
    const uint32_t now = unixNow();
    int used = 0;
    for (int i = 0; i < rmHistoryCount(); i++) {
        const RmHistRec *h = rmHistoryAt(i);
        if (!h) continue;
        const RmStarRec *s = rmStarByUuid(h->uuid);
        if (!s) continue;
        const float days = (now && h->t && now > h->t) ? (now - h->t) / 86400.f : 0;
        const float decay = powf(0.5f, days / 30.f);
        const float w = logf(1.f + h->s10 / 10.f) * decay - 0.7f * fminf((float) h->k, 3.f) * decay;
        for (int d = 0; d < RM_DIM; d++) taste[d] += w * (float) s->vec[d] * s->inv_norm;
        used++;
    }
    if (!used) return 0;
    float mx = 0;
    for (int d = 0; d < RM_DIM; d++) if (fabsf(taste[d]) > mx) mx = fabsf(taste[d]);
    int8_t q[RM_DIM];
    for (int d = 0; d < RM_DIM; d++) q[d] = (int8_t) lroundf(mx > 0 ? taste[d] / mx * 127.f : 0);
    return topK(q, -1, true, starOut, maxn);
}

static uint32_t strHash(const char *s) {
    uint32_t h = 2166136261u;
    for (; s && *s; s++) { h ^= (uint8_t) *s; h *= 16777619u; }
    return h ? h : 1;
}

// Saved slot -> star row: search search.bin for the slot's saved name, keep the hit whose URL matches exactly.
static int32_t slotStar(int slot) {
    Machine *m = &g_machine;
    const char *url = m->stationUrl[slot];
    if (!url[0]) return -1;
    const uint32_t key = strHash(url) ^ strHash(m->stationName[slot]);
    if (m->rm.slotStarKey[slot] == key) return m->rm.slotStar[slot];
    m->rm.slotStarKey[slot] = key;
    m->rm.slotStar[slot] = -1;
    if (!m->stationName[slot][0] || !sdbLoaded()) return -1;
    uint32_t recs[4], total = 0;
    const int n = sdbSearch(m->stationName[slot], recs, 4, &total);
    for (int i = 0; i < n; i++) {
        RdbStation st;
        if (!sdbStationAt(recs[i], &st) || !sdbLoadUrl(&st) || strcmp(st.url, url) != 0) continue;
        uint8_t u[16];
        if (rmParseUuid(st.uuid, u)) m->rm.slotStar[slot] = rmStarIndexByUuid(u);
        break;
    }
    return m->rm.slotStar[slot];
}

// Sound-similarity hook (0 until the sampler's profiles are compared; applies to every candidate the same way).
static float suggestSoundTerm(int32_t star) { (void) star; return 0.f; }

int rmSuggest(int32_t *starOut, int maxn, int *seedsOut) {
    Machine *m = &g_machine;
    if (seedsOut) *seedsOut = 0;
    if (maxn <= 0 || !rmStarCount()) return 0;
    typedef struct { int32_t star; float w; } Seed;
    Seed seeds[33];
    int ns = 0;
    uint8_t u[16];
    if (rmParseUuid(m->rm.playUuid, u)) {
        const int32_t s = rmStarIndexByUuid(u);
        if (s >= 0) seeds[ns++] = (Seed){s, 2.f};
    }
    for (int i = 0; i < kMaxStations && ns < 33; i++) {
        const int32_t s = slotStar(i);
        if (s < 0) continue;
        int dup = 0;
        for (int j = 0; j < ns; j++) if (seeds[j].star == s) { seeds[j].w += (i == m->currentStation) ? 1.f : 0.f; dup = 1; }
        if (!dup) seeds[ns++] = (Seed){s, (i == m->currentStation) ? 2.f : 1.f};
    }
    if (seedsOut) *seedsOut = ns;
    if (!ns) return 0;
    static int32_t cand[33 * 24];   // scratch
    static float score[33 * 24];
    int nc = 0;
    int32_t nb[64];
    for (int si = 0; si < ns; si++) {
        int k = 0;
        if (rmNeighLoaded()) k = rmNeighAt((uint32_t) seeds[si].star, nb, 24);
        else if (si == 0) {
            const RmStarRec *q = rmStarAt((uint32_t) seeds[si].star);
            if (q) k = rmSimilar(q->uuid, nb, 24);
        }
        for (int r = 0; r < k; r++) {
            const int32_t c = nb[r];
            int isSeed = 0;
            for (int j = 0; j < ns; j++) if (seeds[j].star == c) { isSeed = 1; break; }
            if (isSeed) continue;
            const float add = seeds[si].w * (1.f - (float) r / (float) (k + 1));
            int j = 0;
            for (; j < nc; j++) if (cand[j] == c) break;
            if (j == nc) {
                if (nc >= (int) (sizeof cand / sizeof cand[0])) continue;
                cand[nc] = c;
                score[nc] = 0;
                nc++;
            }
            score[j] += add;
        }
    }
    for (int j = 0; j < nc; j++) score[j] += 0.5f * suggestSoundTerm(cand[j]);
    int out = 0;
    while (out < maxn && out < nc) {
        int best = out;
        for (int j = out + 1; j < nc; j++) if (score[j] > score[best]) best = j;
        const int32_t tc = cand[out]; cand[out] = cand[best]; cand[best] = tc;
        const float ts = score[out]; score[out] = score[best]; score[best] = ts;
        starOut[out] = cand[out];
        out++;
    }
    return out;
}
