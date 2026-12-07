// Stdin console: the serial console of the firmware. One command table (kCmds) drives both dispatch and `help`.
// A reader thread queues whole lines; consolePoll() runs them on the main thread so every command touches
// g_machine from one thread only. A line also wakes the main loop (it polls the queue every frame tick).
#include "rc.h"
#include "rm_history.h"
#include <ctype.h>
#include <stdarg.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#define QMAX 16
static char sQueue[QMAX][600];   // line queue (scratch, exempt)
static int sQHead, sQTail;
static pthread_mutex_t sQLock = PTHREAD_MUTEX_INITIALIZER;

typedef void (*CmdFn)(const char *arg, char *out, size_t n);
typedef struct { const char *name, *args, *help; CmdFn fn; } Cmd;

static void say(char *out, size_t n, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void say(char *out, size_t n, const char *fmt, ...) {
    const size_t L = strlen(out);
    if (L >= n - 1) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(out + L, n - L, fmt, ap);
    va_end(ap);
}

static const char *modeName(void) {
    const Machine *m = &g_machine;
    static const char *const ov[] = {"", "fav", "trending", "suggested", "history", "foryou", "similar"};
    if (m->ui.screen == SCR_SEARCH) return "search";
    if (m->ui.overlay) return ov[m->ui.overlay];
    return m->ui.mode == HM_WORLD ? "world" : (m->ui.mode == HM_VIS ? "vis" : "clock");
}

static void printList(char *out, size_t n) {
    const Machine *m = &g_machine;
    say(out, n, "%s: %d stations\n", rmListTitle(m->rm.listKind), m->rm.listN);
    for (int i = 0; i < m->rm.listN && i < 40; i++) {
        RdbStation st;
        if (!sdbStationAt(m->rm.listRec[i], &st)) continue;
        say(out, n, "  %2d  %-40.40s %s %s %uk\n", i, st.name, st.cc, st.codec, (unsigned) st.bitrate);
    }
}

static void listCmd(int kind, int ov, const char *arg, char *out, size_t n) {
    char err[128] = "";
    int idx;
    if (arg && sscanf(arg, "play %d", &idx) == 1) {
        if (g_machine.rm.listKind != kind || !g_machine.rm.listN) rmFillList(kind, err, sizeof err);
        say(out, n, rmPlayListAt(idx) ? "Playing %d\n" : "No station %d in the list\n", idx);
        return;
    }
    uiOpenOverlay(ov, false);
    if (g_machine.rm.listKind != kind) rmFillList(kind, err, sizeof err);
    if (err[0]) say(out, n, "%s\n", err);
    printList(out, n);
}

static void cHelp(const char *a, char *o, size_t n);
static void cMode(const char *a, char *o, size_t n) {
    static const struct { const char *k; int mode, ov; } t[] = {
        {"clock", HM_CLOCK, -1}, {"world", HM_WORLD, -1}, {"map", HM_WORLD, -1}, {"vis", HM_VIS, -1},
        {"fav", -1, OV_LIKES}, {"likes", -1, OV_LIKES}, {"trending", -1, OV_TREND}, {"suggested", -1, OV_SUGGEST},
        {"history", -1, OV_HISTORY}, {"foryou", -1, OV_FORYOU}, {"similar", -1, OV_SIMILAR}, {"search", -2, -1}};
    if (!a || !*a) { say(o, n, "mode %s\n", modeName()); return; }
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) {
        if (strcasecmp(a, t[i].k)) continue;
        if (t[i].mode == -2) uiOpenSearch();
        else if (t[i].mode >= 0) { if (g_machine.ui.mode != t[i].mode || g_machine.ui.screen != SCR_MAIN) uiSetMode(t[i].mode); else { g_machine.ui.overlay = OV_NONE; requestRedraw(); } }
        else uiOpenOverlay(t[i].ov, false);
        say(o, n, "mode %s\n", modeName());
        return;
    }
    say(o, n, "usage: mode clock|world|vis|fav|trending|suggested|history|foryou|similar|search\n");
}
static void cPlay(const char *a, char *o, size_t n) {
    if (a && *a) {
        if (strstr(a, "://")) { playUrl(a, stationFindUrl(a)); say(o, n, "Playing %s\n", a); return; }
        uint32_t rec, total = 0;   // play <name>: the most listened search.bin match
        if (sdbLoaded() && sdbSearch(a, &rec, 1, &total) > 0 && rmPlayRec(rec, "SEARCH")) { say(o, n, "Playing best match for '%s'\n", a); return; }
        say(o, n, "No station matches '%s'\n", a);
        return;
    }
    startRadio();
    say(o, n, "%s\n", g_machine.audio.stream[0] ? "Playing" : "No station to play");
}
static void cStop(const char *a, char *o, size_t n) { stopRadio(); say(o, n, "Stopped\n"); }
static void cStation(const char *a, char *o, size_t n) {
    const int s = a ? atoi(a) : -1;
    if (!a || !*a || s < 0 || s >= kMaxStations || !g_machine.stationUrl[s][0]) { say(o, n, "usage: station <0-31> (a non-empty slot)\n"); return; }
    playStation(s);
    say(o, n, "Playing slot %d: %s\n", s, g_machine.stationUrl[s]);
}
static void cNext(const char *a, char *o, size_t n) { nextStation(); say(o, n, "Next: %s\n", g_machine.audio.stream); }
static void cPrev(const char *a, char *o, size_t n) { prevStation(); say(o, n, "Prev: %s\n", g_machine.audio.stream); }
static void cVol(const char *a, char *o, size_t n) {
    if (a && *a) setVolume(atoi(a));
    say(o, n, "volume %d/21\n", g_machine.audio.volume);
}
static void cVolume(const char *a, char *o, size_t n) {
    if (a && *a) setVolume((atoi(a) * 21 + 50) / 100);
    say(o, n, "volume %d%% (%d/21)\n", g_machine.audio.volume * 100 / 21, g_machine.audio.volume);
}
static void cAlarm(const char *a, char *o, size_t n) {
    Machine *m = &g_machine;
    int hhmm = -1, vol = m->alarmVolume;
    if (!a || sscanf(a, "%d %d", &hhmm, &vol) < 1 || hhmm < 0 || hhmm / 100 > 23 || hhmm % 100 > 59 || vol < 0 || vol > 21) {
        say(o, n, "usage: alarm <HHMM> [volume 0-21]\n");
        return;
    }
    m->alarmHours = hhmm / 100;
    m->alarmMinutes = hhmm % 100;
    m->alarmVolume = vol;
    m->alarmEnabled = true;
    m->alarmFiredKey = -1;
    configMarkDirty();
    requestRedraw();
    say(o, n, "Alarm set %02d:%02d volume %d\n", m->alarmHours, m->alarmMinutes, vol);
}
static void cAlarmOff(const char *a, char *o, size_t n) { g_machine.alarmEnabled = false; configMarkDirty(); requestRedraw(); say(o, n, "Alarm off\n"); }
static void cAlarmStatus(const char *a, char *o, size_t n) {
    const Machine *m = &g_machine;
    say(o, n, "Alarm %s %02d:%02d volume %d\n", m->alarmEnabled ? "ON" : "OFF", m->alarmHours, m->alarmMinutes, m->alarmVolume);
}
static void cAlarmTest(const char *a, char *o, size_t n) { alarmTrigger(); say(o, n, "Alarm triggered\n"); }
static void cList(const char *a, char *o, size_t n) {
    for (int i = 0; i < kMaxStations; i++) {
        if (!g_machine.stationUrl[i][0]) continue;
        say(o, n, "%c%2d %-24.24s %s\n", i == g_machine.currentStation ? '*' : ' ', i, g_machine.stationName[i], g_machine.stationUrl[i]);
    }
}
static void cAdd(const char *a, char *o, size_t n) {
    int s = -1, k = 0;
    if (!a || sscanf(a, "%d %n", &s, &k) < 1 || s < 0 || s >= kMaxStations || !strstr(a + k, "://")) { say(o, n, "usage: addStation <0-31> <url>\n"); return; }
    stationSave(s, a + k, "");
    say(o, n, "Saved slot %d\n", s);
}
static void cNow(const char *a, char *o, size_t n) {
    const Machine *m = &g_machine;
    say(o, n, "%s  %s\n", m->audio.playing ? (m->audio.sound ? "playing" : "connecting") : "stopped", m->audio.stream);
    if (m->rm.playName[0]) say(o, n, "station: %s (%s)\n", m->rm.playName, m->rm.playUuid);
    else if (m->audio.icyName[0]) say(o, n, "station: %s\n", m->audio.icyName);
    say(o, n, "codec %s  %d kbps  %d Hz  cache %.1fs  output %s\n", m->audio.codec[0] ? m->audio.codec : "-", m->audio.bitrateK,
        m->audio.sampleRate, (double) m->audio.cacheSec, audioOutputName());
    if (m->audio.track[0]) say(o, n, "song: %s\n", m->audio.track);
    if (m->audio.error[0]) say(o, n, "error: %s\n", m->audio.error);
}
static void cTrending(const char *a, char *o, size_t n) {
    Machine *m = &g_machine;
    if (a && !strcasecmp(a, "refresh")) { netRefresh(); say(o, n, "Refreshing trending\n"); return; }
    if (a && (!strcasecmp(a, "7d") || !strcasecmp(a, "24h"))) { m->rm.trendingWin = !strcasecmp(a, "7d"); configMarkDirty(); }
    listCmd(m->rm.trendingWin ? RM_LIST_TREND_7D : RM_LIST_TREND_24H, OV_TREND, (a && !strncasecmp(a, "play", 4)) ? a : NULL, o, n);
}
static void cHistory(const char *a, char *o, size_t n) { listCmd(RM_LIST_HISTORY, OV_HISTORY, a, o, n); }
static void cForYou(const char *a, char *o, size_t n) { listCmd(RM_LIST_FORYOU, OV_FORYOU, a, o, n); }
static void cSuggested(const char *a, char *o, size_t n) { listCmd(RM_LIST_SUGGEST, OV_SUGGEST, a, o, n); }
static void cSimilar(const char *a, char *o, size_t n) { listCmd(RM_LIST_SIMILAR, OV_SIMILAR, a, o, n); }
static void cHeart(const char *a, char *o, size_t n) { heartToggle(); say(o, n, "%s\n", g_machine.ui.warnText); }
static void cMix(const char *a, char *o, size_t n) {
    uint8_t u[16];
    if (a && *a) {
        if (!rmParseUuid(a, u)) { say(o, n, "usage: mix [uuid]\n"); return; }
        say(o, n, rmStartMix(u) ? "Mix started\n" : "Mix failed (needs star.bin + search.bin)\n");
        return;
    }
    mixCurrent();
    say(o, n, "%s\n", g_machine.play.count > 1 ? "Mix started" : g_machine.ui.warnText);
}
static void cPlayUuid(const char *a, char *o, size_t n) {
    if (!a || !*a) { say(o, n, "usage: playuuid <uuid>\n"); return; }
    say(o, n, rmPlayUuid(a) ? "Playing %s\n" : "UUID %s not in search.bin\n", a);
}
static void cSearch(const char *a, char *o, size_t n) {
    Machine *m = &g_machine;
    snprintf(m->ui.query, sizeof m->ui.query, "%s", a ? a : "");
    uiOpenSearch();
    m->ui.kbOpen = false;
    m->ui.srN = sdbLoaded() && m->ui.query[0] ? sdbSearch(m->ui.query, m->ui.srRec, kListMax, &m->ui.srTotal) : 0;
    if (m->ui.srN < 0) m->ui.srN = 0;
    m->ui.srPage = 0;
    say(o, n, "%u matches\n", (unsigned) m->ui.srTotal);
    for (int i = 0; i < m->ui.srN && i < 20; i++) {
        RdbStation st;
        if (sdbStationAt(m->ui.srRec[i], &st)) say(o, n, "  %-40.40s %s %s %s\n", st.name, st.cc, st.codec, st.uuid);
    }
}
static void cMap(const char *a, char *o, size_t n) {
    const Machine *m = &g_machine;
    say(o, n, "world map: %u stars, %u geo, world.bin %s, neigh %s, search.bin %u stations\n", (unsigned) m->rm.starN, (unsigned) m->rm.geoN,
        m->rm.worldLoaded ? "ok" : "missing", m->rm.neighLoaded ? "ok" : "missing", (unsigned) sdbCount());
    say(o, n, "dataset hash map %08x search %08x neigh %08x -> %s\n", (unsigned) m->rm.setHash, (unsigned) m->rm.searchSetHash,
        (unsigned) m->rm.neighSetHash, m->rm.setStale ? "STALE" : "ok");
}
static void cVis(const char *a, char *o, size_t n) {
    Machine *m = &g_machine;
    int t;
    if (a && sscanf(a, "timeout %d", &t) == 1) { m->ui.visTimeoutSec = t < 0 ? 0 : t; configMarkDirty(); }
    else if (a && (!strcasecmp(a, "ring") || !strcasecmp(a, "scope"))) { m->vis.style = VIS_RING; configMarkDirty(); }   // scope: old name
    else if (a && !strncasecmp(a, "ringpal", 7)) {
        char b[256];
        visRingPalCommand(a + 7);
        say(o, n, "%s\n", visRingPalText(b, sizeof b));
        return;
    }
    else if (a && (!strcasecmp(a, "spectrum") || !strcasecmp(a, "fft"))) { m->vis.style = VIS_SPECTRUM; configMarkDirty(); }
    else if (a && !strcasecmp(a, "stats")) {
        say(o, n, "vis %.1f fps  ui %.1f fps  cpu %.1f%%\n", (double) m->vis.fps, (double) m->stats.fps, m->stats.cpuPct);
        return;
    }
    if (m->ui.mode != HM_VIS || m->ui.screen != SCR_MAIN || m->ui.overlay) { m->ui.mode = HM_CLOCK; uiSetMode(HM_VIS); }
    requestRedraw();
    say(o, n, "visualiser %s, hide controls after %d s\n", m->vis.style == VIS_RING ? "ring" : "spectrum", m->ui.visTimeoutSec);
}
static void cScreen(const char *a, char *o, size_t n) {
    char p[512];
    if (a && *a) snprintf(p, sizeof p, "%s", a);
    else snprintf(p, sizeof p, "radioclock-%ld.png", (long) time(NULL));
    requestScreenshot(p);
    say(o, n, "Screenshot -> %s (next frame)\n", p);
}
static void cStats(const char *a, char *o, size_t n) {
    const Machine *m = &g_machine;
    say(o, n, "ui %.1f fps  process CPU %.1f%%  frame interval %d ms\n", (double) m->stats.fps, m->stats.cpuPct, uiFrameIntervalMs());
}
static void cSentry(const char *a, char *o, size_t n) {
    const Machine *m = &g_machine;
    if (a && !strcasecmp(a, "on")) sentrySetEnabled(true);
    else if (a && !strcasecmp(a, "off")) sentrySetEnabled(false);
    else if (a && !strcasecmp(a, "test")) {
        if (!m->sentry.configured) { say(o, n, "sentry: unconfigured (no DSN)\n"); return; }
        sentrySendTest();
        say(o, n, "sentry: queued test listen_s + stream_success (tagged test=1)\n");
        return;
    } else if (a && *a) {
        say(o, n, "usage: sentry [on|off|test]\n");
        return;
    }
    say(o, n, "sentry: %s  enabled=%s%s  sent=%u  failed=%u  queued=%u%s%s\n",
        m->sentry.configured ? "configured" : "no-dsn", m->sentry.enabled ? "on" : "off",
        m->sentry.testMode ? "  testMode=1" : "", (unsigned) m->sentry.sent, (unsigned) m->sentry.failed,
        (unsigned) m->sentry.queued, m->sentry.lastErr[0] ? "  err=" : "", m->sentry.lastErr);
}
static void cQuit(const char *a, char *o, size_t n) { g_machine.quit = true; say(o, n, "Bye\n"); }

static const Cmd kCmds[] = {
    {"help", "", "This list", cHelp},
    {"mode", "[clock|world|vis|fav|trending|suggested|history|foryou|similar|search]", "Home screen mode or list; no arg = status", cMode},
    {"play", "[url|name]", "Start playing the current station, a URL, or the best search.bin match", cPlay},
    {"startRadio", "", "Same as play", cPlay},
    {"stop", "", "Stop playback", cStop},
    {"stopRadio", "", "Same as stop", cStop},
    {"station", "<0-31>", "Play saved station N", cStation},
    {"next", "", "Next station of the current source (presets or the queue)", cNext},
    {"prev", "", "Previous station of the current source", cPrev},
    {"vol", "[0-21]", "Volume on the firmware's 0..21 scale", cVol},
    {"volume", "[0-100]", "Volume in percent", cVolume},
    {"alarm", "<HHMM> [volume]", "Set and enable the alarm, e.g. alarm 0630 10", cAlarm},
    {"alarmOff", "", "Disable the alarm", cAlarmOff},
    {"alarmStatus", "", "Show the alarm", cAlarmStatus},
    {"alarmTest", "", "Fire the alarm now", cAlarmTest},
    {"listStations", "", "List the saved stations", cList},
    {"addStation", "<0-31> <url>", "Save a stream URL in slot N", cAdd},
    {"nowPlaying", "", "Station, codec, bitrate and song now playing", cNow},
    {"trending", "[24h|7d|play N|refresh]", "Trending stations (trending.json)", cTrending},
    {"history", "[play N]", "Listen history (most recent first)", cHistory},
    {"foryou", "[play N]", "Recommended from your listen history (needs star.bin)", cForYou},
    {"suggested", "[play N]", "Neighbours of the playing station and your saved slots (neigh.bin)", cSuggested},
    {"similar", "[play N]", "Stations similar to the one playing (needs star.bin)", cSimilar},
    {"heart", "", "Add or remove the playing station from a slot", cHeart},
    {"mix", "[uuid]", "Play a mix of similar stations", cMix},
    {"playuuid", "<uuid>", "Play a station by Radio Browser UUID (needs search.bin)", cPlayUuid},
    {"search", "<text>", "Search search.bin and show the search screen", cSearch},
    {"worldmap", "", "World-map data status", cMap},
    {"map", "", "Alias for worldmap", cMap},
    {"vis", "[spectrum|ring|ringpal [lock|auto|0-3]|timeout N|stats]", "Visualiser style (FFT bars / RING), RING palette, hide timeout; or switch to the visualiser", cVis},
    {"screenshot", "[file.png]", "Save the 800x480 canvas (at window scale) as PNG", cScreen},
    {"stats", "", "Frame rate and CPU use", cStats},
    {"sentry", "[on|off|test]", "Sentry telemetry status, toggle, or send a test event (test=1)", cSentry},
    {"quit", "", "Save and exit", cQuit},
};

static void cHelp(const char *a, char *o, size_t n) {
    say(o, n, "Commands:\n");
    for (size_t i = 0; i < sizeof kCmds / sizeof kCmds[0]; i++)
        say(o, n, "  %-12s %-28s %s\n", kCmds[i].name, kCmds[i].args, kCmds[i].help);
}

void consoleExec(const char *lineIn, char *reply, size_t n) {
    reply[0] = 0;
    char line[600];
    snprintf(line, sizeof line, "%s", lineIn);
    char *s = line;
    while (isspace((unsigned char) *s)) s++;
    if (*s == '/') s++;   // Telegram style /cmd
    size_t L = strlen(s);
    while (L && isspace((unsigned char) s[L - 1])) s[--L] = 0;
    if (!*s) return;
    char *arg = s;
    while (*arg && !isspace((unsigned char) *arg)) arg++;
    if (*arg) { *arg++ = 0; while (isspace((unsigned char) *arg)) arg++; }
    for (size_t i = 0; i < sizeof kCmds / sizeof kCmds[0]; i++) {
        if (strcasecmp(s, kCmds[i].name)) continue;
        kCmds[i].fn(*arg ? arg : NULL, reply, n);
        requestRedraw();
        return;
    }
    say(reply, n, "Unknown command '%s' (try help)\n", s);
}

static void *readerThread(void *p) {
    (void) p;
    char buf[600];
    while (fgets(buf, sizeof buf, stdin)) {
        pthread_mutex_lock(&sQLock);
        const int next = (sQTail + 1) % QMAX;
        if (next != sQHead) { snprintf(sQueue[sQTail], sizeof sQueue[0], "%s", buf); sQTail = next; }
        pthread_mutex_unlock(&sQLock);
    }
    return NULL;
}

void consoleBegin(void) {
    pthread_t t;
    if (pthread_create(&t, NULL, readerThread, NULL) == 0) pthread_detach(t);
}

void consolePoll(void) {
    for (;;) {
        char line[600];
        pthread_mutex_lock(&sQLock);
        const bool have = sQHead != sQTail;
        if (have) { memcpy(line, sQueue[sQHead], sizeof line); sQHead = (sQHead + 1) % QMAX; }
        pthread_mutex_unlock(&sQLock);
        if (!have) return;
        static char reply[16384];   // scratch
        consoleExec(line, reply, sizeof reply);
        if (reply[0]) { fputs(reply, stdout); fflush(stdout); }
    }
}
