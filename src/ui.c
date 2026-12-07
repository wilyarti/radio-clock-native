// The touch UI, mouse = finger. Port of src/ui_p4.cpp + ui_p4_home.inl (home screen: Clock | World map |
// Visualiser modes, list overlays, the persistent bottom panel), the alarm editor, the 32-slot editor, a search
// screen over search.bin with an on-screen keyboard, and a small settings screen.
//
//   expanded panel  y 300..479   grabber / mode row y 320..363 / now-playing card y 372..479
//   slim panel      y 432..479   the four mode buttons + name + play / next / heart
//   hidden          (world / vis only, after "Hide controls after") nothing; the first tap only restores it
#include "rc.h"
#include "rm_data.h"
#include "rm_history.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

// ---- button registry: per-frame scratch, rebuilt by every render (exempt from g_machine) ----
typedef struct { int16_t x, y, w, h; int id; bool repeat; } UiBtn;
static UiBtn sBtn[160];
static int sBtnN;

enum {
    B_PREV = 1, B_PLAY, B_NEXT, B_VOL_DN, B_VOL_UP, B_ALARM_CARD, B_STATIONS, B_BACK, B_SETTINGS,
    B_HOUR_UP, B_HOUR_DN, B_MIN_UP, B_MIN_DN, B_ALARM_TOGGLE, B_ALARM_VOL_DN, B_ALARM_VOL_UP,
    B_ST_PREV, B_ST_NEXT,
    B_STATION0 = 100,            // .. +7
    B_ST_REMOVE0 = 120,          // .. +7
    B_SET_TMO_DN = 200, B_SET_TMO_UP, B_SET_VIS_FFT, B_SET_VIS_RING, B_SET_PANEL, B_SET_FULL, B_SET_TREND,
    B_SR_FIELD = 300, B_SR_CLEAR, B_SR_KB, B_SR_PREV, B_SR_NEXT, B_SR_SHIFT, B_SR_BKSP, B_SR_SPACE, B_SR_DONE,
    B_SR_ROW0 = 320,             // .. +9
    B_KEY0 = 400,                // + ASCII
    B_HOME_WORLD = 900, B_HOME_CLOCK, B_HOME_SEARCH, B_HOME_VIS, B_HOME_LIKES, B_HOME_TREND, B_HOME_SUGGEST, B_HOME_GRAB,
    B_NP_PREV, B_NP_PLAY, B_NP_NEXT, B_NP_VOLDN, B_NP_VOLUP,
    B_OV_SUG, B_OV_SIM, B_OV_FOR, B_OV_HIST, B_OV_PREV, B_OV_NEXT,
    B_FAV_ROW0 = 940,            // .. +9
};

static const int kPanelTop = 300, kSlimTop = 432;

void requestRedraw(void) { g_machine.ui.redraw = true; }

bool hotspot(int id, int x, int y, int w, int h) {
    if (sBtnN < (int) (sizeof sBtn / sizeof sBtn[0])) sBtn[sBtnN++] = (UiBtn){(int16_t) x, (int16_t) y, (int16_t) w, (int16_t) h, id, false};
    return g_machine.ui.pressedId == id;
}

bool button(int id, int x, int y, int w, int h, Color base, bool repeat) {
    if (sBtnN < (int) (sizeof sBtn / sizeof sBtn[0])) sBtn[sBtnN++] = (UiBtn){(int16_t) x, (int16_t) y, (int16_t) w, (int16_t) h, id, repeat};
    const bool p = g_machine.ui.pressedId == id;
    fillRound(x, y, w, h, 12, p ? C_PRESS : base);
    strokeRound(x, y, w, h, 12, p ? C_TEXT : C_EDGE);
    return p;
}

static void card(int x, int y, int w, int h) {
    fillRound(x, y, w, h, 12, C_CARD);
    strokeRound(x, y, w, h, 12, C_EDGE);
}

void uiWarn(const char *msg, uint32_t ms) {
    snprintf(g_machine.ui.warnText, sizeof g_machine.ui.warnText, "%s", msg);
    g_machine.ui.warnUntilMs = millis() + ms;
    requestRedraw();
}

static bool warnActive(void) { return g_machine.ui.warnUntilMs && (int32_t) (g_machine.ui.warnUntilMs - millis()) > 0; }

static void localNow(struct tm *tm) {
    const time_t t = time(NULL);
    localtime_r(&t, tm);
}

static void hostOf(const char *url, char *out, size_t n) {
    const char *s = strstr(url, "://");
    s = s ? s + 3 : url;
    const char *e = strchr(s, '/');
    const size_t L = e ? (size_t) (e - s) : strlen(s);
    snprintf(out, n, "%.*s", (int) L, s);
}

static void pathOf(const char *url, char *out, size_t n) {
    const char *s = strstr(url, "://");
    s = s ? s + 3 : url;
    const char *e = strchr(s, '/');
    snprintf(out, n, "%s", e ? e : "/");
}

// ================================================================================================
// stations (the 32 slots) and playback actions
// ================================================================================================
int stationFindUrl(const char *url) {
    if (!url || !url[0]) return -1;
    for (int i = 0; i < kMaxStations; i++) if (!strcmp(g_machine.stationUrl[i], url)) return i;
    return -1;
}

int stationFirstEmpty(void) {
    for (int i = 8; i < kMaxStations; i++) if (!g_machine.stationUrl[i][0]) return i;
    for (int i = 0; i < 8; i++) if (!g_machine.stationUrl[i][0]) return i;
    return -1;
}

bool stationIsCustom(int slot) { return slot >= 0 && slot < kMaxStations && strcmp(g_machine.stationUrl[slot], g_machine.defaultUrl[slot]) != 0; }

void stationSave(int slot, const char *url, const char *name) {
    if (slot < 0 || slot >= kMaxStations || !url) return;
    snprintf(g_machine.stationUrl[slot], kUrlMax, "%s", url);
    snprintf(g_machine.stationName[slot], sizeof g_machine.stationName[slot], "%s", name ? name : "");
    configMarkDirty();
}

void stationRestoreDefault(int slot) {
    if (slot < 0 || slot >= kMaxStations) return;
    memcpy(g_machine.stationUrl[slot], g_machine.defaultUrl[slot], kUrlMax);
    g_machine.stationName[slot][0] = 0;
    if (g_machine.currentStation == slot && strcmp(g_machine.audio.stream, g_machine.stationUrl[slot]) != 0) g_machine.currentStation = -1;
    configMarkDirty();
}

// > 0 saved (slot + 1), < 0 removed (-(slot + 1)), 0 no room / nothing to do (firmware stationToggleUrl)
int stationToggleUrl(const char *url, const char *name) {
    if (!url || !url[0]) return 0;
    const int have = stationFindUrl(url);
    if (have >= 0) {
        if (!stationIsCustom(have)) return have + 1;   // factory preset: leave it
        stationRestoreDefault(have);
        return -(have + 1);
    }
    const int slot = stationFirstEmpty();
    if (slot < 0) return 0;
    stationSave(slot, url, name);
    return slot + 1;
}

void tuneUrl(const char *url) {
    Machine *m = &g_machine;
    if (url != m->audio.stream) snprintf(m->audio.stream, kUrlMax, "%s", url);
    m->audio.playing = true;
    m->audio.stopped = false;
    rmOnTuneUrl(m->audio.stream);
    audioPlayUrl(url);
    configMarkDirty();
    requestRedraw();
}

// A saved slot or a typed URL: no Radio Map identity unless search.bin knows the slot (resolved lazily).
void playUrl(const char *url, int slot) {
    Machine *m = &g_machine;
    if (!url || !url[0]) return;
    m->currentStation = slot;
    m->play.source = PLAYSRC_PRESETS;
    m->play.count = 0;
    rmClearPlay();
    tuneUrl(url);
}

void playStation(int slot) {
    if (slot < 0 || slot >= kMaxStations || !g_machine.stationUrl[slot][0]) return;
    playUrl(g_machine.stationUrl[slot], slot);
}

void startRadio(void) {
    Machine *m = &g_machine;
    if (!m->audio.stream[0]) {
        if (m->currentStation >= 0) playStation(m->currentStation);
        return;
    }
    char uuid[40], name[128];
    snprintf(uuid, sizeof uuid, "%s", m->rm.playUuid);
    snprintf(name, sizeof name, "%s", m->rm.playName);
    if (uuid[0]) {
        const int rec = sdbFindUuidStr(uuid);
        RdbStation st;
        if (rec >= 0 && sdbStationAt((uint32_t) rec, &st)) rmOnPlayStart(st.uuid, st.name, st.lang, st.cc, st.codec, st.hls);
        else rmOnPlayStart(uuid, name, "", "", "", strcasestr(m->audio.stream, ".m3u8") != NULL);
    }
    tuneUrl(m->audio.stream);
}

void stopRadio(void) {
    Machine *m = &g_machine;
    m->audio.playing = false;
    m->audio.stopped = true;
    rmOnStop();
    audioStop();
    configMarkDirty();
    requestRedraw();
}

void playPause(void) {
    if (g_machine.audio.playing) stopRadio();
    else startRadio();
}

static void stepStation(int dir) {
    Machine *m = &g_machine;
    if (m->play.source == PLAYSRC_RMAP && m->play.count > 1) {
        m->play.index = (m->play.index + dir + m->play.count) % m->play.count;
        const uint32_t rec = m->play.recs[m->play.index];
        RdbStation s;
        if (sdbStationAt(rec, &s) && sdbLoadUrl(&s)) {
            m->currentStation = -1;
            rmOnPlayStart(s.uuid, s.name, s.lang, s.cc, s.codec, s.hls);
            tuneUrl(s.url);
        }
        return;
    }
    int cur = m->currentStation;
    if (cur < 0) cur = dir > 0 ? -1 : 0;
    for (int k = 1; k <= kMaxStations; k++) {
        const int s = ((cur + dir * k) % kMaxStations + kMaxStations) % kMaxStations;
        if (m->stationUrl[s][0]) { playStation(s); return; }
    }
}

void nextStation(void) { stepStation(1); }
void prevStation(void) { stepStation(-1); }

void setVolume(int v) {
    v = v < 0 ? 0 : (v > 21 ? 21 : v);
    g_machine.audio.volume = v;
    audioApplyVolume();
    configMarkDirty();
    requestRedraw();
}

// The heart saves / removes the playing stream in the STATIONS slots, whatever it came from (one path, keyed by URL).
void heartToggle(void) {
    Machine *m = &g_machine;
    if (!m->audio.stream[0] || m->audio.stopped) { uiWarn("Nothing playing to save", 2500); return; }
    const char *name = m->rm.playName[0] ? m->rm.playName : m->audio.icyName;
    const int r = stationToggleUrl(m->audio.stream, name);
    char msg[64];
    if (r > 0) {
        snprintf(msg, sizeof msg, "Saved in slot %d", r);
        if (stationIsCustom(r - 1) || m->currentStation < 0) m->currentStation = r - 1;
    } else if (r < 0) snprintf(msg, sizeof msg, "Removed from STATIONS");
    else snprintf(msg, sizeof msg, "No empty station slot (32/32)");
    uiWarn(msg, 2500);
}

void mixCurrent(void) {
    Machine *m = &g_machine;
    uint8_t u[16];
    bool ok = false;
    if (rmParseUuid(m->rm.playUuid, u)) ok = true;
    else {
        for (int i = 0; i < 16; i++) if (m->rm.selUuid[i]) ok = true;
        if (ok) memcpy(u, m->rm.selUuid, 16);
    }
    if (ok && rmStartMix(u)) return;
    char miss[96];
    if (!sdbLoaded()) rmSearchMissText(miss, sizeof miss);
    else snprintf(miss, sizeof miss, ok ? "Mix needs star.bin and search.bin" : "MIX: play a map / list / search station first");
    uiWarn(miss, 3000);
}

// ---- alarm: plays the current station at the alarm volume when the clock reaches HH:MM (once per minute) ----
void alarmTrigger(void) {
    Machine *m = &g_machine;
    uiWake();
    m->volumeBeforeAlarm = m->audio.volume;
    setVolume(m->alarmVolume);
    if (!m->audio.playing) {
        if (m->audio.stream[0]) startRadio();
        else playStation(m->currentStation >= 0 ? m->currentStation : 0);
    }
    uiWarn("Alarm!", 10000);
    fprintf(stderr, "[alarm] %02d:%02d fired (volume %d)\n", m->alarmHours, m->alarmMinutes, m->alarmVolume);
}

void alarmCheck(void) {
    Machine *m = &g_machine;
    if (!m->alarmEnabled) return;
    struct tm tm;
    localNow(&tm);
    const int key = tm.tm_yday * 1440 + tm.tm_hour * 60 + tm.tm_min;
    if (tm.tm_hour == m->alarmHours && tm.tm_min == m->alarmMinutes && key != m->alarmFiredKey) {
        m->alarmFiredKey = key;
        alarmTrigger();
    }
}

// ================================================================================================
// station identity for the now-playing card (uniform for every source)
// ================================================================================================
static const Color kTilePal[14] = {
    {0xff, 0x7e, 0xb6, 255}, {0x4d, 0xa3, 0xff, 255}, {0xff, 0x4d, 0x4d, 255}, {0xff, 0xcf, 0x3f, 255},
    {0x3f, 0xe0, 0xc5, 255}, {0x9b, 0x8c, 0xff, 255}, {0xff, 0x9f, 0x43, 255}, {0xc8, 0xd6, 0xe5, 255},
    {0xf3, 0x68, 0xe0, 255}, {0x7b, 0xed, 0x9f, 255}, {0x2e, 0xd5, 0x73, 255}, {0x1d, 0xd1, 0xa1, 255},
    {0xa4, 0xb0, 0xbe, 255}, {0xe1, 0xb1, 0x2c, 255}};

static Color tileColour(const char *key) {
    uint32_t h = 2166136261u;
    for (; key && *key; key++) { h ^= (uint8_t) tolower((uint8_t) *key); h *= 16777619u; }
    return kTilePal[h % 14];
}

static bool isWordCp(int cp) {
    if ((cp >= '0' && cp <= '9') || (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z')) return true;
    if (cp >= 0xC0 && cp <= 0x024F && cp != 0xD7 && cp != 0xF7) return true;   // Latin-1 / Ext
    if (cp >= 0x0370 && cp <= 0x058F) return true;                              // Greek, Cyrillic, Armenian
    if (cp >= 0x0590 && cp <= 0x06FF) return true;                              // Hebrew, Arabic
    if (cp >= 0x0900 && cp <= 0x10FF) return true;                              // Indic, Thai, Tibetan, Georgian
    if (cp >= 0x3040 && cp <= 0x30FF) return true;                              // Hiragana, Katakana
    if (cp >= 0x3400 && cp <= 0x9FFF) return true;                              // CJK Unified
    if (cp >= 0xAC00 && cp <= 0xD7AF) return true;                              // Hangul
    if (cp >= 0xF900 && cp <= 0xFAFF) return true;                              // CJK Compatibility
    if (cp >= 0xFF10 && cp <= 0xFF5A) return true;                              // Fullwidth alnum
    return false;
}

static int upperCp(int cp) {
    if (cp >= 'a' && cp <= 'z') return cp - 32;
    if ((cp >= 0xE0 && cp <= 0xF6) || (cp >= 0xF8 && cp <= 0xFE)) return cp - 32;
    if (cp >= 0x0430 && cp <= 0x044F) return cp - 0x20;   // Cyrillic а..я -> А..Я
    if (cp == 0x0451) return 0x0401;                      // ё -> Ё
    if (cp >= 0x0454 && cp <= 0x0457) return cp - 0x50;   // є..ї -> Є..Ї
    if (cp >= 0x03B1 && cp <= 0x03CB) return cp - 0x20;   // Greek α..ϋ -> Α..Ϋ
    return cp;
}

static void initialsOf(const char *name, char *out, size_t cap) {
    if (!cap) return;
    out[0] = 0;
    if (!name) return;
    int cps[2], count = 0;
    bool inWord = false;
    for (const char *p = name; *p && count < 2; ) {
        int sz = 0;
        const int cp = GetCodepointNext(p, &sz);
        if (sz <= 0) break;
        p += sz;
        const bool word = isWordCp(cp);
        if (word && !inWord) {
            cps[count++] = upperCp(cp);
            if (count == 1 && cp >= 0x0590) break;   // 1 wide glyph (CJK / Hangul / Arabic / Hebrew / Thai / Indic)
        }
        inWord = word;
    }
    size_t pos = 0;
    for (int i = 0; i < count; i++) {
        int sz = 0;
        const char *u = CodepointToUTF8(cps[i], &sz);
        if (sz <= 0 || pos + (size_t) sz >= cap) break;
        memcpy(out + pos, u, (size_t) sz);
        pos += (size_t) sz;
    }
    out[pos] = 0;
}

typedef struct { char name[128], meta[160], key[kUrlMax], ini[16], cc[4]; bool have, haveUuid; } NpInfo;

static void npInfo(NpInfo *ni) {
    Machine *m = &g_machine;
    memset(ni, 0, sizeof *ni);
    if (!m->audio.stream[0] && !m->rm.playUuid[0]) return;
    ni->have = true;
    if (m->rm.playUuid[0]) {
        snprintf(ni->key, sizeof ni->key, "%s", m->rm.playUuid);
        snprintf(ni->name, sizeof ni->name, "%s", m->rm.playName);
        snprintf(ni->cc, sizeof ni->cc, "%s", m->rm.playCc);
        const int rec = sdbFindUuidStr(m->rm.playUuid);
        RdbStation st;
        if (rec >= 0 && sdbStationAt((uint32_t) rec, &st)) {
            if (!ni->name[0]) snprintf(ni->name, sizeof ni->name, "%s", st.name);
            rmMeta(&st, ni->meta, sizeof ni->meta);
            snprintf(ni->cc, sizeof ni->cc, "%s", st.cc);
        } else snprintf(ni->meta, sizeof ni->meta, "%s|%s", m->rm.playCc, m->rm.playCodec);
        ni->haveUuid = true;
    } else {
        const char *url = m->audio.stream;
        snprintf(ni->key, sizeof ni->key, "%s", url);
        const int slot = m->currentStation;
        char host[128];
        hostOf(url, host, sizeof host);
        if (slot >= 0 && m->stationName[slot][0]) snprintf(ni->name, sizeof ni->name, "%s", m->stationName[slot]);
        else if (m->audio.icyName[0] && strcasecmp(m->audio.icyName, "no name") && strcasecmp(m->audio.icyName, "Unspecified name"))
            snprintf(ni->name, sizeof ni->name, "%s", m->audio.icyName);   // (Icecast's placeholder names are not names)
        else snprintf(ni->name, sizeof ni->name, "%s", host);
        char br[16] = "";
        if (m->audio.bitrateK > 0) snprintf(br, sizeof br, "%dk", m->audio.bitrateK);
        if (slot >= 0) snprintf(ni->meta, sizeof ni->meta, "Slot %d|%s|%s %s", slot + 1, host, m->audio.codec, br);
        else snprintf(ni->meta, sizeof ni->meta, "%s|%s %s", host, m->audio.codec, br);
    }
    initialsOf(ni->name, ni->ini, sizeof ni->ini);
}

// ================================================================================================
// home screen: panel
// ================================================================================================
int uiPanelTop(void) {
    if (g_machine.ui.screen != SCR_MAIN) return H;
    if (g_machine.ui.ctlHidden && g_machine.ui.mode != HM_CLOCK) return H;
    return g_machine.ui.panelCollapsed ? kSlimTop : kPanelTop;
}

bool uiMapLive(void) {
    return g_machine.ui.screen == SCR_MAIN && g_machine.ui.mode == HM_WORLD && g_machine.ui.overlay == OV_NONE &&
           !g_machine.ui.ctlHidden;
}

static bool roundBtn(int id, int cx, int cy, int r, Color edge) {
    const bool p = hotspot(id, cx - r, cy - r, 2 * r, 2 * r);
    fillCircle(cx, cy, r, p ? P_SEG_ON : P_BTN);
    strokeCircle(cx, cy, r, p ? P_FG : edge);
    return p;
}

static void segFace(int x, int y, int w, int h, bool on, bool pressed) {
    if (on || pressed) fillRound(x + 3, y + 3, w - 6, h - 6, 9, pressed ? P_LINE : P_SEG_ON);
}

static void drawModeGroup(int x, int y, int sw, int h, int is) {
    const Machine *m = &g_machine;
    fillRound(x, y, sw * 4, h, 12, P_SEG);
    strokeRound(x, y, sw * 4, h, 12, P_LINE);
    const int ids[4] = {B_HOME_WORLD, B_HOME_CLOCK, B_HOME_SEARCH, B_HOME_VIS};
    for (int i = 0; i < 4; i++) {
        const int bx = x + i * sw;
        const bool on = (i == 0 && m->ui.mode == HM_WORLD) || (i == 1 && m->ui.mode == HM_CLOCK) ||
                        (i == 2 && m->ui.screen == SCR_SEARCH) || (i == 3 && m->ui.mode == HM_VIS);
        const bool p = hotspot(ids[i], bx, y, sw, h);
        segFace(bx, y, sw, h, on, p);
        const Color c = p ? P_FG : (on ? P_ACC : P_DIM);
        const int cx = bx + sw / 2, cy = y + h / 2;
        if (i == 0) iconGlobe(cx, cy, is, c);
        else if (i == 1) iconClock(cx, cy, is, c);
        else if (i == 2) iconSearch(cx, cy, is, c);
        else {
            iconBars(cx, cy - (h > 40 ? 4 : 0), is - 4, c);
            if (h > 40) txt(F_TINY, m->vis.style == VIS_RING ? "RING" : "FFT", cx, y + h - 4, P_ACC, A_CENTER);
        }
    }
}

static void drawListGroup(int x, int y, int sw, int h) {
    const Machine *m = &g_machine;
    fillRound(x, y, sw * 3, h, 12, P_SEG);
    strokeRound(x, y, sw * 3, h, 12, P_LINE);
    const int ids[3] = {B_HOME_LIKES, B_HOME_TREND, B_HOME_SUGGEST};
    for (int i = 0; i < 3; i++) {
        const int bx = x + i * sw;
        const bool on = (i == 0 && m->ui.overlay == OV_LIKES) || (i == 1 && m->ui.overlay == OV_TREND) ||
                        (i == 2 && m->ui.overlay >= OV_SUGGEST);
        const bool p = hotspot(ids[i], bx, y, sw, h);
        segFace(bx, y, sw, h, on, p);
        const Color c = p ? P_FG : (on ? P_ACC : P_DIM);
        const int cx = bx + sw / 2, cy = y + h / 2;
        if (i == 0) iconHeart(cx, cy - 3, 24, c, on);
        else if (i == 1) iconTrend(cx, cy, 24, c);
        else iconSparkle(cx, cy, 24, c);
    }
}

static void drawNpStatus(int x, int baseline, int maxW) {
    const Machine *m = &g_machine;
    if (warnActive()) { txtFit(F_S9, m->ui.warnText, x, baseline, P_RED, maxW); return; }
    if (m->audio.stopped || !m->audio.playing) {
        txt(F_S9, m->audio.stream[0] ? "Stopped" : "Pick a station on the map or from a list", x, baseline, P_DIM, A_LEFT);
        return;
    }
    char line[256];
    if (!m->audio.sound) snprintf(line, sizeof line, "Connecting... %d%%", m->audio.buffering < 0 ? 0 : m->audio.buffering);
    else {
        int o = snprintf(line, sizeof line, "Playing");
        if (m->play.source == PLAYSRC_RMAP && m->play.count > 1)
            o += snprintf(line + o, sizeof line - (size_t) o, "|%d/%d %s", m->play.index + 1, m->play.count, m->play.label);
        if (m->audio.track[0] && o < (int) sizeof line - 2) snprintf(line + o, sizeof line - (size_t) o, "|%s", m->audio.track);
    }
    iconNote(x + 5, baseline - 6, 12, P_ACC);
    txtDots(F_S9, line, x + 16, baseline, P_ACC, maxW - 16);
}

static void drawFullPanel(int top) {
    const Machine *m = &g_machine;
    fillRound(0, top, W, H - top + 20, 16, P_PANEL);
    hline(16, top, W - 32, P_LINE);
    hotspot(B_HOME_GRAB, 330, top, 140, 18);
    fillRound(378, top + 6, 44, 5, 2, m->ui.pressedId == B_HOME_GRAB ? P_FG : P_GRAB);
    const int ry = top + 20, rh = 44;
    drawModeGroup(12, ry, 60, rh, 26);
    drawListGroup(608, ry, 60, rh);
    if (m->ui.mode != HM_CLOCK || m->ui.overlay != OV_NONE) {   // the clock face already shows the time
        struct tm tm;
        localNow(&tm);
        char b[40];
        snprintf(b, sizeof b, "%02d:%02d", tm.tm_hour, tm.tm_min);
        txt(F_B12, b, 424, ry + 30, P_FG, A_RIGHT);
        if (m->alarmEnabled) snprintf(b, sizeof b, "alarm %02d:%02d", m->alarmHours, m->alarmMinutes);
        else snprintf(b, sizeof b, "alarm off");
        txt(F_S9, b, 436, ry + 29, P_DIM, A_LEFT);
    }
    NpInfo ni;
    npInfo(&ni);
    const int cy = top + 102;
    drawTile(14, top + 78, 64, ni.have ? tileColour(ni.key) : RGB(42, 48, 60), ni.have ? ni.ini : "", ni.cc, true);
    const int tx = 90, tw = 292;
    txtFit(F_B12, ni.have ? ni.name : "Nothing playing", tx, top + 96, P_FG, tw);
    if (ni.have) txtDots(F_S9, ni.meta, tx, top + 116, P_DIM, tw);
    else txt(F_S9, "Tap the globe, a list, or search", tx, top + 116, P_DIM, A_LEFT);
    drawNpStatus(tx, top + 136, tw);
    {   // decoder line (the firmware shows its sound sampler here)
        char b[128];
        if (m->audio.sound) snprintf(b, sizeof b, "%s %d Hz -> %s", m->audio.codec[0] ? m->audio.codec : "audio", m->audio.sampleRate, audioOutputName());
        else snprintf(b, sizeof b, "output: %s", audioOutputName());
        txtFit(F_S9, b, 14, top + 168, P_DIM, 370);
    }
    bool p = roundBtn(B_NP_PREV, 414, cy, 22, P_LINE);
    iconPrev(414, cy, 16, p ? RGB(255, 255, 255) : P_FG);
    p = hotspot(B_NP_PLAY, 444, cy - 22, 76, 44);
    fillRound(444, cy - 22, 76, 44, 22, p ? P_ACC_DN : P_ACC);
    if (m->audio.playing) iconPause(482, cy, 20, P_ON_ACC);
    else iconPlay(484, cy, 20, P_ON_ACC);
    p = roundBtn(B_NP_NEXT, 550, cy, 22, P_LINE);
    iconNext(550, cy, 16, p ? RGB(255, 255, 255) : P_FG);
    const bool saved = stationFindUrl(m->audio.stream) >= 0;
    p = roundBtn(B_RMAP_HEART, 602, cy, 22, saved ? P_ACC : P_LINE);
    iconHeart(602, cy - 2, 22, saved ? P_ACC : (p ? P_FG : P_DIM), saved);
    p = hotspot(B_RMAP_MIX, 632, cy - 22, 56, 44);
    fillRound(632, cy - 22, 56, 44, 22, p ? P_SEG_ON : P_BTN);
    strokeRound(632, cy - 22, 56, 44, 22, P_LINE);
    txt(F_S9, "MIX", 660, cy + 6, ni.haveUuid ? P_FG : P_DIM, A_CENTER);
    p = hotspot(B_NP_VOLDN, 698, cy - 20, 40, 40);
    fillCircle(718, cy, 20, p ? P_SEG_ON : P_BTN);
    strokeCircle(718, cy, 20, P_LINE);
    iconMinus(718, cy, 14, P_FG);
    p = hotspot(B_NP_VOLUP, 746, cy - 20, 40, 40);
    fillCircle(766, cy, 20, p ? P_SEG_ON : P_BTN);
    strokeCircle(766, cy, 20, P_LINE);
    iconPlus(766, cy, 14, P_FG);
    const int vol = m->audio.volume;
    fillRound(698, cy + 30, 88, 4, 2, P_SEG_ON);
    fillRound(698, cy + 30, 88 * vol / 21 > 4 ? 88 * vol / 21 : 4, 4, 2, P_ACC);
    char vb[12];
    snprintf(vb, sizeof vb, "vol %d", vol);
    txt(F_S9, vb, 742, cy + 54, P_DIM, A_CENTER);
}

static void drawSlimPanel(int top) {
    const Machine *m = &g_machine;
    fillRound(0, top, W, H - top + 20, 16, P_PANEL);
    hline(16, top, W - 32, P_LINE);
    drawModeGroup(12, top + 8, 48, 36, 22);
    hotspot(B_HOME_GRAB, 210, top, 360, H - top);
    fillRound(378, top + 3, 44, 4, 2, m->ui.pressedId == B_HOME_GRAB ? P_FG : P_GRAB);
    NpInfo ni;
    npInfo(&ni);
    txtFit(F_B12, ni.have ? ni.name : "Nothing playing", 216, top + 34, P_FG, 350);
    const int cy = top + 26;
    bool p = hotspot(B_NP_PLAY, 584, cy - 18, 64, 36);
    fillRound(584, cy - 18, 64, 36, 18, p ? P_ACC_DN : P_ACC);
    if (m->audio.playing) iconPause(616, cy, 16, P_ON_ACC);
    else iconPlay(618, cy, 16, P_ON_ACC);
    p = roundBtn(B_NP_NEXT, 678, cy, 18, P_LINE);
    iconNext(678, cy, 14, p ? RGB(255, 255, 255) : P_FG);
    const bool saved = stationFindUrl(m->audio.stream) >= 0;
    p = roundBtn(B_RMAP_HEART, 724, cy, 18, saved ? P_ACC : P_LINE);
    iconHeart(724, cy - 2, 18, saved ? P_ACC : (p ? P_FG : P_DIM), saved);
    thickLine(762, cy + 4, 772, cy - 4, 2, P_DIM);
    thickLine(772, cy - 4, 782, cy + 4, 2, P_DIM);
    hotspot(B_HOME_GRAB, 752, top, 48, H - top);
}

static void drawPanel(int top) {
    if (top >= H) return;
    if (top >= kSlimTop) drawSlimPanel(top);
    else drawFullPanel(top);
}

// ================================================================================================
// home screen: clock mode (always a clock: never auto-hides, the alarm card and Settings stay)
// ================================================================================================
static void meter(int x, int y, int w, int h, int n, int val, int scheme) {
    const int gap = 3, sw = (w - (n - 1) * gap) / n;
    for (int b = 1; b <= n; b++) {
        Color col = C_SEG_OFF;
        if (val > 0 && b <= val) col = scheme == 0 ? rainbowColor(63 - 63 * b / n) : rainbowColor(63 * b / n);
        fillRect(x + (b - 1) * (sw + gap), y, sw, h, col);
    }
}

static void drawStatusBarMain(void) {
    const Machine *m = &g_machine;
    fillRect(0, 0, W, 48, C_BAR);
    hline(0, 48, W, C_EDGE);
    // stream health bars where the firmware has Wi-Fi bars: lit while sound flows, scaled by buffered seconds
    int bars = 0;
    if (m->audio.sound) bars = 1 + (int) (m->audio.cacheSec / 2.f);
    if (bars > 5) bars = 5;
    for (int i = 0; i < 5; i++) {
        const int bh = 8 + i * 6;
        fillRect(12 + i * 13, 40 - bh, 9, bh, i < bars ? rainbowColor((i + 1) * 63 / 5) : C_SEG_OFF);
    }
    char line[256], host[128] = "";
    char hn[64] = "linux";
    gethostname(hn, sizeof hn);
    if (m->play.source == PLAYSRC_RMAP && m->play.count > 1)
        snprintf(line, sizeof line, "%s    Queue %d/%d", hn, m->play.index + 1, m->play.count);
    else if (m->currentStation >= 0) snprintf(line, sizeof line, "%s    Station #%d", hn, m->currentStation + 1);
    else snprintf(line, sizeof line, "%s    %s", hn, m->rm.playUuid[0] ? "Radio Map" : "URL");
    txt(F_S9, line, 88, 20, C_TEXT, A_LEFT);
    if (warnActive()) txtFit(F_S9, m->ui.warnText, 88, 42, C_BAD, 370);
    else {
        hostOf(m->audio.stream, host, sizeof host);
        if (strlen(host) > 24) strcpy(host + 21, "...");
        snprintf(line, sizeof line, "%s  %s  %dkbps", host, m->audio.codec, m->audio.bitrateK);
        txtFit(F_S9, line, 88, 42, C_DIM, 370);
    }
    iconBell(470, 4, 2, m->alarmEnabled ? C_GOOD : C_BAD);
    struct tm tm;
    localNow(&tm);
    char date[32];
    strftime(date, sizeof date, "%a %d %b %Y", &tm);
    txt(F_S12, date, W - 12, 24, C_TEXT, A_RIGHT);
}

static void drawClockCard(void) {
    card(8, 56, 552, 208);
    struct tm tm;
    localNow(&tm);
    const Color hc = rainbowColor((tm.tm_hour % 12) * 159 / 12), mc = rainbowColor(tm.tm_min * 159 / 60),
                sc = rainbowColor(tm.tm_sec * 159 / 60);
    const int y = 72, dh = 140, dw = 80, t = 20;
    digit7(20, y, dw, dh, t, tm.tm_hour / 10, hc);
    digit7(114, y, dw, dh, t, tm.tm_hour % 10, hc);
    colon7(208, y, dh, t, C_TEXT);
    digit7(242, y, dw, dh, t, tm.tm_min / 10, mc);
    digit7(336, y, dw, dh, t, tm.tm_min % 10, mc);
    digit7(436, y + 64, 44, 76, 11, tm.tm_sec / 10, sc);
    digit7(488, y + 64, 44, 76, 11, tm.tm_sec % 10, sc);
    char tz[16];
    const long off = tm.tm_gmtoff / 3600;
    snprintf(tz, sizeof tz, "UTC%+ld", off);
    txt(F_S9, tz, 436, y + 14, C_DIM, A_LEFT);
    char date[40];
    strftime(date, sizeof date, "%A, %d %B", &tm);
    txt(F_B18, date, 8 + 552 / 2, 252, C_ACCENT, A_CENTER);
}

static void drawAlarmCard(void) {
    const Machine *m = &g_machine;
    button(B_ALARM_CARD, 568, 56, 224, 84, C_CARD, false);
    txt(F_S9, "ALARM", 580, 78, C_DIM, A_LEFT);
    txt(F_S9, "tap to edit", 780, 78, C_DIM, A_RIGHT);
    char buf[16];
    if (m->alarmEnabled) {
        snprintf(buf, sizeof buf, "%02d:%02d", m->alarmHours, m->alarmMinutes);
        txt(F_B24, buf, 580, 124, C_GOOD, A_LEFT);
        snprintf(buf, sizeof buf, "vol %d", m->alarmVolume);
        txt(F_S12, buf, 780, 124, C_DIM, A_RIGHT);
    } else txt(F_B24, "OFF", 580, 124, C_BAD, A_LEFT);
}

static void drawMeters(void) {
    const Machine *m = &g_machine;
    card(568, 146, 224, 82);
    const int x = 580, bw = 200;
    char buf[32];
    const int vol = m->audio.volume;
    txt(F_S9, "VOLUME", x, 164, C_DIM, A_LEFT);
    snprintf(buf, sizeof buf, "%d/21", vol);
    txt(F_S9, buf, x + bw, 164, rainbowColor(vol * 63 / 21), A_RIGHT);
    meter(x, 170, bw, 12, 20, vol * 20 / 21, 0);
    txt(F_S9, "BUFFER", x, 202, C_DIM, A_LEFT);
    const bool buffering = m->audio.playing && !m->audio.sound;
    if (buffering) snprintf(buf, sizeof buf, "Buffering %d%%", m->audio.buffering < 0 ? 0 : m->audio.buffering);
    else snprintf(buf, sizeof buf, "%.0fs", (double) m->audio.cacheSec);
    txt(F_S9, buf, x + bw, 202, buffering ? C_ACCENT : C_TEXT, A_RIGHT);
    int seg = (int) (m->audio.cacheSec * 20.f / 15.f);
    meter(x, 208, bw, 12, 20, seg > 20 ? 20 : seg, 1);
}

static void renderClockHome(int top) {
    const Machine *m = &g_machine;
    drawStatusBarMain();
    drawClockCard();
    drawAlarmCard();
    drawMeters();
    const bool p = button(B_SETTINGS, 568, 234, 224, 58, C_BTN, false);
    iconGear(600, 263, 26, p ? C_TEXT : C_ACCENT, p ? C_PRESS : C_BTN);
    txt(F_B12, "SETTINGS", 628, 272, C_TEXT, A_LEFT);
    const bool haveTrack = !m->audio.stopped && m->audio.track[0];
    if (top >= kSlimTop) {
        NpInfo ni;
        npInfo(&ni);
        txtFit(F_B18, ni.have ? ni.name : "nothing playing", 12, 318, C_ACCENT, 776);
        if (haveTrack) {
            char l1[256], l2[256];
            wrap2(F_S12, m->audio.track, 776, l1, l2, sizeof l1);
            txt(F_S12, l1, 12, 360, C_TEXT, A_LEFT);
            if (l2[0]) txt(F_S12, l2, 12, 392, C_TEXT, A_LEFT);
        }
    } else if (haveTrack) txtFit(F_S12, m->audio.track, 14, 290, C_TEXT, 540);
}

// ================================================================================================
// list overlays (above the panel)
// ================================================================================================
static int overlayListKind(int ov) {
    switch (ov) {
        case OV_TREND: return g_machine.rm.trendingWin ? RM_LIST_TREND_7D : RM_LIST_TREND_24H;
        case OV_HISTORY: return RM_LIST_HISTORY;
        case OV_FORYOU: return RM_LIST_FORYOU;
        case OV_SIMILAR: return RM_LIST_SIMILAR;
        default: return RM_LIST_SUGGEST;
    }
}

static bool tabBtn(int id, int x, int y, int w, int h, const char *lab, bool on) {
    const bool p = hotspot(id, x, y, w, h);
    fillRound(x, y, w, h, 10, p ? P_LINE : (on ? P_SEG_ON : P_SEG));
    strokeRound(x, y, w, h, 10, on ? P_ACC : P_LINE);
    txt(F_S9, lab, x + w / 2, y + h / 2 + 5, on ? P_ACC : P_FG, A_CENTER);
    return p;
}

static void pagerBtns(int page, int pages) {
    char b[16];
    snprintf(b, sizeof b, "%d / %d", page + 1, pages < 1 ? 1 : pages);
    txt(F_S9, b, 640, 30, P_DIM, A_RIGHT);
    bool p = hotspot(B_OV_PREV, 656, 6, 64, 36);
    fillRound(656, 6, 64, 36, 10, p ? P_LINE : P_SEG);
    iconBack(688, 24, 16, page > 0 ? P_FG : P_LINE);
    p = hotspot(B_OV_NEXT, 724, 6, 64, 36);
    fillRound(724, 6, 64, 36, 10, p ? P_LINE : P_SEG);
    iconPlay(756, 24, 16, page + 1 < pages ? P_FG : P_LINE);
}

static void listRow(int id, int y, bool cur, const char *key, const char *name, const char *meta) {
    const bool p = hotspot(id, 8, y, 784, 44);
    fillRound(8, y, 784, 44, 10, p ? P_LINE : (cur ? P_ROW_CUR : P_ROW));
    char ini[16];
    initialsOf(name, ini, sizeof ini);
    drawTile(14, y + 4, 36, tileColour(key), ini, NULL, false);
    txtFit(F_B12, name, 60, y + 21, cur ? P_ACC : P_FG, 720);
    txtDots(F_S9, meta, 60, y + 39, P_DIM, 720);
}

static void renderOverlay(int top) {
    Machine *m = &g_machine;
    fillRect(0, 0, W, top, P_BG);
    int rows = (top - 52) / 48;
    if (rows < 1) rows = 1;
    if (rows > 10) rows = 10;
    m->ui.listRows = rows;
    if (m->ui.overlay == OV_LIKES) {
        int slots[kMaxStations], n = 0;
        for (int i = 0; i < kMaxStations; i++) if (m->stationUrl[i][0]) slots[n++] = i;
        char t[32];
        snprintf(t, sizeof t, "LIKES  (%d saved)", n);
        txt(F_B12, t, 16, 32, P_FG, A_LEFT);
        tabBtn(B_STATIONS, 380, 6, 120, 36, "EDIT SLOTS", false);
        const int pages = (n + rows - 1) / rows;
        if (m->ui.favPage >= pages) m->ui.favPage = pages ? pages - 1 : 0;
        if (m->ui.favPage < 0) m->ui.favPage = 0;
        pagerBtns(m->ui.favPage, pages);
        if (!n) txt(F_S12, "No saved stations yet: tap the heart while one plays.", 24, 120, P_DIM, A_LEFT);
        for (int i = 0; i < rows; i++) {
            const int k = m->ui.favPage * rows + i;
            if (k >= n) break;
            const int slot = slots[k];
            char host[128], meta[200];
            hostOf(m->stationUrl[slot], host, sizeof host);
            snprintf(meta, sizeof meta, "Slot %d|%s%s", slot + 1, host, stationIsCustom(slot) ? "" : "|preset");
            listRow(B_FAV_ROW0 + i, 52 + i * 48, slot == m->currentStation, m->stationUrl[slot],
                    m->stationName[slot][0] ? m->stationName[slot] : host, meta);
        }
        return;
    }
    if (m->ui.overlay == OV_TREND) {
        txt(F_B12, "TRENDING", 16, 32, P_FG, A_LEFT);
        const bool on7 = m->rm.listKind == RM_LIST_TREND_7D;
        tabBtn(B_RMAP_WIN24, 160, 6, 64, 36, "24H", !on7);
        tabBtn(B_RMAP_WIN7, 228, 6, 64, 36, "7D", on7);
    } else {
        tabBtn(B_OV_SUG, 8, 6, 118, 36, "SUGGESTED", m->ui.overlay == OV_SUGGEST);
        tabBtn(B_OV_SIM, 130, 6, 92, 36, "SIMILAR", m->ui.overlay == OV_SIMILAR);
        tabBtn(B_OV_FOR, 226, 6, 92, 36, "FOR YOU", m->ui.overlay == OV_FORYOU);
        tabBtn(B_OV_HIST, 322, 6, 92, 36, "HISTORY", m->ui.overlay == OV_HISTORY);
        if (m->rm.listKind == RM_LIST_SIMILAR && !strcmp(m->rm.listTitle, "MIX")) txt(F_S9, "MIX queue", 424, 30, P_ACC, A_LEFT);
    }
    const int pages = (m->rm.listN + rows - 1) / rows;
    if (m->rm.listPage >= pages) m->rm.listPage = pages ? pages - 1 : 0;
    if (m->rm.listPage < 0) m->rm.listPage = 0;
    pagerBtns(m->rm.listPage, pages);
    if (!m->rm.listN) {
        char err[128] = "Nothing to show yet.";
        const int kind = m->rm.listKind;
        if (kind == RM_LIST_TREND_24H || kind == RM_LIST_TREND_7D) {
            if (m->rm.trendState == 1) snprintf(err, sizeof err, "Loading trending...");
            else if (m->rm.trendState == 3 && m->rm.trendErr[0]) snprintf(err, sizeof err, "Trending: %s", m->rm.trendErr);
            else if (!m->rm.trendingOk) snprintf(err, sizeof err, "Trending not fetched yet (needs internet).");
            else if (!sdbLoaded()) rmSearchMissText(err, sizeof err);
            else snprintf(err, sizeof err, "Trending list is empty%s.", m->rm.setStale ? " (map data out of date)" : "");
        } else if (!m->rm.starLoaded) snprintf(err, sizeof err, "Needs star.bin in <data>/radiomap.");
        else if (kind == RM_LIST_SIMILAR && !m->rm.playUuid[0]) snprintf(err, sizeof err, "Play a map / list station first.");
        else if ((kind == RM_LIST_HISTORY || kind == RM_LIST_FORYOU) && !rmHistoryCount()) snprintf(err, sizeof err, "Nothing played yet.");
        else if (kind == RM_LIST_SUGGEST) snprintf(err, sizeof err, "Play a station or save some with the heart first.");
        txt(F_S12, err, 24, 120, P_DIM, A_LEFT);
        return;
    }
    for (int i = 0; i < rows; i++) {
        const int idx = m->rm.listPage * rows + i;
        if (idx >= m->rm.listN) break;
        RdbStation st;
        if (!sdbStationAt(m->rm.listRec[idx], &st)) continue;
        char meta[200];
        rmMeta(&st, meta, sizeof meta);
        if (rmFlaggedUuid(st.uuid)) strncat(meta, "|flagged", sizeof meta - strlen(meta) - 1);
        const bool cur = m->rm.playUuid[0] && !strcasecmp(st.uuid, m->rm.playUuid);
        listRow(B_RMAP_ROW0 + i, 52 + i * 48, cur, st.uuid, st.name, meta);
    }
}

// ================================================================================================
// other screens
// ================================================================================================
static void header(const char *title, const char *backLabel) {
    fillRect(0, 0, W, 64, C_BAR);
    hline(0, 64, W, C_EDGE);
    const bool p = button(B_BACK, 8, 8, 170, 48, C_BTN, false);
    iconBack(34, 32, 24, p ? C_TEXT : C_ACCENT);
    txt(F_B12, backLabel, 52, 41, C_TEXT, A_LEFT);
    txt(F_B24, title, W / 2, 46, C_TEXT, A_CENTER);
    struct tm tm;
    localNow(&tm);
    char buf[12];
    snprintf(buf, sizeof buf, "%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
    txt(F_S12, buf, W - 12, 40, C_DIM, A_RIGHT);
}

static void renderAlarm(void) {
    const Machine *m = &g_machine;
    header("ALARM", "BACK");
    const Color digitCol = m->alarmEnabled ? C_TEXT : C_DIM;
    const int hx = 40, mx = 302, bw = 198;
    bool p;
    p = button(B_HOUR_UP, hx, 82, bw, 62, C_BTN, true);
    iconUp(hx + bw / 2, 113, 36, p ? C_TEXT : C_ACCENT);
    p = button(B_MIN_UP, mx, 82, bw, 62, C_BTN, true);
    iconUp(mx + bw / 2, 113, 36, p ? C_TEXT : C_ACCENT);
    p = button(B_HOUR_DN, hx, 330, bw, 62, C_BTN, true);
    iconDown(hx + bw / 2, 361, 36, p ? C_TEXT : C_ACCENT);
    p = button(B_MIN_DN, mx, 330, bw, 62, C_BTN, true);
    iconDown(mx + bw / 2, 361, 36, p ? C_TEXT : C_ACCENT);
    const int dy = 158, dh = 160, dw = 92, t = 22;
    digit7(hx, dy, dw, dh, t, m->alarmHours / 10, digitCol);
    digit7(hx + dw + 14, dy, dw, dh, t, m->alarmHours % 10, digitCol);
    colon7(262, dy, dh, t, digitCol);
    digit7(mx, dy, dw, dh, t, m->alarmMinutes / 10, digitCol);
    digit7(mx + dw + 14, dy, dw, dh, t, m->alarmMinutes % 10, digitCol);
    txt(F_S9, "HOURS", hx + bw / 2, 76, C_DIM, A_CENTER);
    txt(F_S9, "MINUTES", mx + bw / 2, 76, C_DIM, A_CENTER);
    const bool on = m->alarmEnabled;
    button(B_ALARM_TOGGLE, 528, 82, 264, 100, on ? RGB(30, 120, 70) : RGB(110, 40, 40), false);
    txt(F_B24, on ? "ON" : "OFF", 528 + 132, 150, C_TEXT, A_CENTER);
    txt(F_S9, "ALARM", 528 + 132, 106, C_TEXT, A_CENTER);
    card(528, 194, 264, 198);
    txt(F_S12, "ALARM VOLUME", 528 + 132, 224, C_DIM, A_CENTER);
    char buf[8];
    snprintf(buf, sizeof buf, "%d", m->alarmVolume);
    txt(F_B48, buf, 528 + 132, 300, C_TEXT, A_CENTER);
    p = button(B_ALARM_VOL_DN, 540, 316, 116, 64, C_BTN, true);
    iconMinus(540 + 58, 348, 36, p ? C_TEXT : C_ACCENT);
    p = button(B_ALARM_VOL_UP, 664, 316, 116, 64, C_BTN, true);
    iconPlus(664 + 58, 348, 36, p ? C_TEXT : C_ACCENT);
    button(B_BACK, 8, 402, 784, 66, RGB(30, 90, 170), false);
    txt(F_B18, "SAVE & BACK", W / 2, 446, C_TEXT, A_CENTER);
}

static void renderStations(void) {
    Machine *m = &g_machine;
    header("STATIONS", "BACK");
    if (m->ui.stRemoveSlot >= 0 && millis() - m->ui.stRemoveMs > 4000) m->ui.stRemoveSlot = -1;
    const int pages = (kMaxStations + kStationPageSize - 1) / kStationPageSize;
    if (m->ui.stationPage < 0) m->ui.stationPage = 0;
    if (m->ui.stationPage >= pages) m->ui.stationPage = pages - 1;
    const int page = m->ui.stationPage, base = page * kStationPageSize;
    for (int i = 0; i < kStationPageSize; i++) {
        const int slot = base + i;
        const int col = i % 2, row = i / 2;
        const int x = 8 + col * 396, y = 70 + row * 86, w = 388, h = 82;
        const bool current = slot == m->currentStation;
        const bool p = button(B_STATION0 + i, x, y, w, h, current ? RGB(24, 70, 52) : C_BTN, false);
        if (current) strokeRound(x + 1, y + 1, w - 2, h - 2, 12, C_GOOD);
        const char *url = m->stationUrl[slot];
        char head[16];
        snprintf(head, sizeof head, "%d", slot + 1);
        txt(F_B24, head, x + 40, y + 52, current ? C_GOOD : (p ? C_TEXT : C_ACCENT), A_CENTER);
        const bool removable = stationIsCustom(slot);
        const int textW = w - 100;
        if (!url[0]) txt(F_S12, "(empty)", x + 80, y + 48, C_DIM, A_LEFT);
        else {
            char host[128], path[256];
            hostOf(url, host, sizeof host);
            pathOf(url, path, sizeof path);
            const char *name = m->stationName[slot];
            txtFit(F_B12, name[0] ? name : host, x + 80, y + 32, C_TEXT, textW);
            txtFit(F_S9, name[0] ? host : path, x + 80, y + 58, C_DIM, removable ? w - 190 : textW);
        }
        if (current && m->audio.playing) iconPlay(x + w - 28, y + 22, 22, C_GOOD);
        if (removable) {
            const bool confirm = m->ui.stRemoveSlot == slot;
            const bool rp = button(B_ST_REMOVE0 + i, x + w - 100, y + h - 32, 90, 26, confirm ? RGB(150, 40, 40) : C_BG, false);
            txt(F_S9, confirm ? "SURE?" : "REMOVE", x + w - 55, y + h - 13, rp || confirm ? C_TEXT : C_BAD, A_CENTER);
        }
    }
    const bool canPrev = page > 0, canNext = page + 1 < pages;
    bool pp = button(B_ST_PREV, 8, 420, 140, 52, canPrev ? C_BTN : C_SEG_OFF, false);
    iconBack(40, 446, 24, pp ? C_TEXT : (canPrev ? C_ACCENT : C_DIM));
    txt(F_S9, "PREV", 86, 452, pp || canPrev ? C_TEXT : C_DIM, A_LEFT);
    bool np = button(B_ST_NEXT, 652, 420, 140, 52, canNext ? C_BTN : C_SEG_OFF, false);
    txt(F_S9, "NEXT", 690, 452, np || canNext ? C_TEXT : C_DIM, A_LEFT);
    iconPlay(760, 446, 24, np ? C_TEXT : (canNext ? C_ACCENT : C_DIM));
    char lab[40];
    snprintf(lab, sizeof lab, "PAGE %d / %d", page + 1, pages);
    txt(F_B12, lab, W / 2, 442, C_TEXT, A_CENTER);
    snprintf(lab, sizeof lab, "%d-%d of %d", base + 1, base + kStationPageSize, kMaxStations);
    txt(F_S9, lab, W / 2, 464, C_DIM, A_CENTER);
}

static const int kTimeouts[] = {0, 10, 20, 30, 60, 120, 300, 600, 1800, 3600};

static void renderSettings(void) {
    const Machine *m = &g_machine;
    header("SETTINGS", "BACK");
    char b[256];
    card(8, 74, 388, 118);
    txt(F_S9, "HIDE CONTROLS AFTER (world map / visualiser)", 20, 98, C_DIM, A_LEFT);
    bool p = button(B_SET_TMO_DN, 20, 112, 70, 64, C_BTN, false);
    iconMinus(55, 144, 26, p ? C_TEXT : C_ACCENT);
    p = button(B_SET_TMO_UP, 314, 112, 70, 64, C_BTN, false);
    iconPlus(349, 144, 26, p ? C_TEXT : C_ACCENT);
    if (m->ui.visTimeoutSec) snprintf(b, sizeof b, "%d s", m->ui.visTimeoutSec);
    else snprintf(b, sizeof b, "never");
    txt(F_B18, b, 202, 156, C_TEXT, A_CENTER);

    card(404, 74, 388, 118);
    txt(F_S9, "VISUALISER STYLE", 416, 98, C_DIM, A_LEFT);
    button(B_SET_VIS_FFT, 416, 112, 176, 64, m->vis.style == VIS_SPECTRUM ? RGB(24, 70, 52) : C_BTN, false);
    txt(F_B12, "SPECTRUM", 504, 151, m->vis.style == VIS_SPECTRUM ? C_GOOD : C_TEXT, A_CENTER);
    button(B_SET_VIS_RING, 604, 112, 176, 64, m->vis.style == VIS_RING ? RGB(24, 70, 52) : C_BTN, false);
    txt(F_B12, "RING", 692, 151, m->vis.style == VIS_RING ? C_GOOD : C_TEXT, A_CENTER);

    button(B_SET_PANEL, 8, 200, 254, 56, C_BTN, false);
    txt(F_B12, m->ui.panelCollapsed ? "PANEL: SLIM" : "PANEL: FULL", 135, 236, C_TEXT, A_CENTER);
    button(B_SET_FULL, 270, 200, 254, 56, C_BTN, false);
    txt(F_B12, m->ui.fullscreen ? "WINDOWED (F11)" : "FULL SCREEN (F11)", 397, 236, C_TEXT, A_CENTER);
    button(B_SET_TREND, 532, 200, 260, 56, C_BTN, false);
    txt(F_B12, m->rm.trendState == 1 ? "FETCHING..." : "REFRESH TRENDING", 662, 236, C_TEXT, A_CENTER);

    card(8, 264, 784, 208);
    int y = 286;
    snprintf(b, sizeof b, "Data: %s", m->dataDir);
    txtFit(F_S9, b, 20, y, C_TEXT, 760); y += 22;
    snprintf(b, sizeof b, "radiomap: %u stars, %u geo, world %s, neigh %s     radiodb: %u stations%s%s", (unsigned) m->rm.starN,
             (unsigned) m->rm.geoN, m->rm.worldLoaded ? "ok" : "missing", m->rm.neighLoaded ? "ok" : "missing",
             (unsigned) sdbCount(), m->rm.searchOk ? "" : "  ", m->rm.searchOk ? "" : m->rm.searchErr);
    txtFit(F_S9, b, 20, y, C_DIM, 760); y += 22;
    snprintf(b, sizeof b, "Dataset hash: map %08x  search %08x  neigh %08x  ->  %s", (unsigned) m->rm.setHash,
             (unsigned) m->rm.searchSetHash, (unsigned) m->rm.neighSetHash, m->rm.setStale ? "OUT OF DATE (rebuild both from one build)" : "matching");
    txtFit(F_S9, b, 20, y, m->rm.setStale ? C_BAD : C_GOOD, 760); y += 22;
    snprintf(b, sizeof b, "Trending: %s   flagged: %d   history: %d stations", m->rm.trendingOk ? "ok" : (m->rm.trendState == 1 ? "loading" : m->rm.trendErr),
             m->rm.flaggedN, rmHistoryCount());
    txtFit(F_S9, b, 20, y, C_DIM, 760); y += 22;
    if (!m->sentry.configured)
        snprintf(b, sizeof b, "Sentry: unconfigured (no DSN)");
    else if (!m->sentry.enabled)
        snprintf(b, sizeof b, "Sentry: off   (console: sentry on)");
    else
        snprintf(b, sizeof b, "Sentry: on%s   sent %u   failed %u   queued %u%s%s",
                 m->sentry.testMode ? " [test=1]" : "", (unsigned) m->sentry.sent, (unsigned) m->sentry.failed,
                 (unsigned) m->sentry.queued, m->sentry.lastErr[0] ? "  err: " : "", m->sentry.lastErr);
    txtFit(F_S9, b, 20, y, m->sentry.failed ? C_BAD : C_DIM, 760); y += 22;
    snprintf(b, sizeof b, "Audio: mpv decode -> %s", audioOutputName());
    txtFit(F_S9, b, 20, y, C_DIM, 760); y += 22;
    snprintf(b, sizeof b, "Config: %s/config.ini", m->configDir);
    txtFit(F_S9, b, 20, y, C_DIM, 760); y += 22;
    snprintf(b, sizeof b, "Font: %s", gfxFontInfo());
    txtFit(F_S9, b, 20, y, C_DIM, 760); y += 22;
    snprintf(b, sizeof b, "radioclock " GIT_REV "   %.0f fps   CPU %.1f%%", (double) m->stats.fps, m->stats.cpuPct);
    txtFit(F_S9, b, 20, y, C_DIM, 760);
}

// ---- search (search.bin) with an on-screen keyboard ----
static void searchRun(void) {
    Machine *m = &g_machine;
    m->ui.srN = 0;
    m->ui.srTotal = 0;
    m->ui.srPage = 0;
    if (!m->ui.query[0] || !sdbLoaded()) return;
    const int n = sdbSearch(m->ui.query, m->ui.srRec, kListMax, &m->ui.srTotal);
    m->ui.srN = n < 0 ? 0 : n;
}

static void searchType(int c) {
    Machine *m = &g_machine;
    const size_t L = strlen(m->ui.query);
    if (c == '\b') {
        if (!L) return;
        size_t k = L - 1;
        while (k > 0 && ((unsigned char) m->ui.query[k] & 0xC0) == 0x80) k--;
        m->ui.query[k] = 0;
    } else if (c >= 32 && L + 4 < kSearchMax) {
        if (c < 0x80) { m->ui.query[L] = (char) c; m->ui.query[L + 1] = 0; }
        else {
            int sz = 0;
            const char *u = CodepointToUTF8(c, &sz);
            memcpy(m->ui.query + L, u, (size_t) sz);
            m->ui.query[L + (size_t) sz] = 0;
        }
    }
    searchRun();
    requestRedraw();
}

static void keyFace(int id, int x, int y, int w, int h, const char *lab, Color base) {
    const bool p = button(id, x, y, w, h, base, false);
    txt(F_B12, lab, x + w / 2, y + h / 2 + 8, p ? C_TEXT : C_TEXT, A_CENTER);
}

static void renderSearch(void) {
    Machine *m = &g_machine;
    header("SEARCH", "BACK");
    bool p = button(B_SR_FIELD, 8, 72, 640, 50, C_CARD, false);
    (void) p;
    const bool cursorOn = ((millis() / 500) & 1) == 0;
    if (m->ui.query[0]) {
        char shown[kSearchMax + 8];
        snprintf(shown, sizeof shown, "%s%s", m->ui.query, cursorOn ? "_" : "");
        txtFit(F_B12, shown, 22, 105, C_TEXT, 560);
        const bool cp = button(B_SR_CLEAR, 594, 77, 48, 40, C_BTN, false);
        txt(F_B12, "X", 594 + 24, 105, cp ? C_TEXT : C_BAD, A_CENTER);
    } else txt(F_S12, cursorOn ? "Type a station name..._" : "Type a station name...", 22, 105, C_DIM, A_LEFT);
    button(B_SR_KB, 656, 72, 136, 50, m->ui.kbOpen ? RGB(24, 70, 52) : C_BTN, false);
    txt(F_B12, m->ui.kbOpen ? "HIDE KB" : "KEYBOARD", 724, 104, C_TEXT, A_CENTER);
    char info[160];
    if (!sdbLoaded()) snprintf(info, sizeof info, "search.bin not loaded: %s", m->rm.searchErr);
    else if (!m->ui.query[0]) snprintf(info, sizeof info, "%u stations in search.bin. Tap a result to play it.", (unsigned) sdbCount());
    else snprintf(info, sizeof info, "%u matches%s", (unsigned) m->ui.srTotal, m->ui.srTotal > kListMax ? " (most listened first)" : "");
    txtFit(F_S9, info, 12, 142, sdbLoaded() ? C_DIM : C_BAD, 776);
    const int rows = m->ui.kbOpen ? 2 : 5;
    m->ui.srRows = rows;
    const int pages = (m->ui.srN + rows - 1) / rows;
    if (m->ui.srPage >= pages) m->ui.srPage = pages ? pages - 1 : 0;
    for (int i = 0; i < rows; i++) {
        const int idx = m->ui.srPage * rows + i;
        if (idx >= m->ui.srN) break;
        RdbStation st;
        if (!sdbStationAt(m->ui.srRec[idx], &st)) continue;
        char meta[200];
        rmMeta(&st, meta, sizeof meta);
        const int y = 152 + i * 54;
        const bool cur = m->rm.playUuid[0] && !strcasecmp(st.uuid, m->rm.playUuid);
        const bool rp = hotspot(B_SR_ROW0 + i, 8, y, 784, 50);
        fillRound(8, y, 784, 50, 10, rp ? P_LINE : (cur ? P_ROW_CUR : P_ROW));
        char ini[16];
        initialsOf(st.name, ini, sizeof ini);
        drawTile(14, y + 5, 40, tileColour(st.uuid), ini, NULL, false);
        txtFit(F_B12, st.name, 64, y + 23, cur ? P_ACC : P_FG, 716);
        txtDots(F_S9, meta, 64, y + 43, P_DIM, 716);
    }
    if (!m->ui.kbOpen) {
        bool pp = button(B_SR_PREV, 8, 424, 140, 48, m->ui.srPage > 0 ? C_BTN : C_SEG_OFF, false);
        iconBack(78, 448, 22, pp ? C_TEXT : C_ACCENT);
        bool np = button(B_SR_NEXT, 652, 424, 140, 48, m->ui.srPage + 1 < pages ? C_BTN : C_SEG_OFF, false);
        iconPlay(722, 448, 22, np ? C_TEXT : C_ACCENT);
        char lab[32];
        snprintf(lab, sizeof lab, "%d / %d", m->ui.srPage + 1, pages ? pages : 1);
        txt(F_B12, lab, W / 2, 455, C_TEXT, A_CENTER);
        return;
    }
    // keyboard: 4 rows, 50 px keys on a 54 px pitch (y 262..478)
    static const char *const rowsK[3] = {"1234567890", "qwertyuiop", "asdfghjkl"};
    const int ky = 262, kh = 50, pitch = 54, kw = 73, step = 79;
    for (int r = 0; r < 3; r++) {
        const char *keys = rowsK[r];
        const int x0 = 8;
        for (int i = 0; keys[i]; i++) {
            char c = keys[i];
            if (m->ui.kbShift && c >= 'a' && c <= 'z') c = (char) (c - 32);
            char s[2] = {c, 0};
            keyFace(B_KEY0 + c, x0 + i * step, ky + r * pitch, kw, kh, s, C_BTN);
        }
    }
    keyFace(B_SR_BKSP, 8 + 9 * step, ky + 2 * pitch, kw, kh, "DEL", RGB(110, 40, 40));
    keyFace(B_SR_SHIFT, 8, ky + 3 * pitch, 100, kh, "SHIFT", m->ui.kbShift ? C_PRESS : C_BTN);
    static const char *row4 = "zxcvbnm";
    for (int i = 0; row4[i]; i++) {
        char c = row4[i];
        if (m->ui.kbShift) c = (char) (c - 32);
        char s[2] = {c, 0};
        keyFace(B_KEY0 + c, 114 + i * 66, ky + 3 * pitch, 60, kh, s, C_BTN);
    }
    keyFace(B_SR_SPACE, 114 + 7 * 66, ky + 3 * pitch, 112, kh, "SPACE", C_BTN);
    keyFace(B_SR_DONE, 114 + 7 * 66 + 118, ky + 3 * pitch, 792 - (114 + 7 * 66 + 118), kh, "DONE", RGB(30, 90, 170));
}

// ================================================================================================
// render + dispatch
// ================================================================================================
void uiRender(void) {
    Machine *m = &g_machine;
    sBtnN = 0;
    ClearBackground(C_BG);
    switch (m->ui.screen) {
        case SCR_ALARM: renderAlarm(); return;
        case SCR_STATIONS: renderStations(); return;
        case SCR_SETTINGS: renderSettings(); return;
        case SCR_SEARCH: renderSearch(); return;
        default: break;
    }
    const int top = uiPanelTop();
    if (m->ui.overlay != OV_NONE) renderOverlay(top);
    else if (m->ui.mode == HM_WORLD) mapRender();
    else if (m->ui.mode == HM_VIS) visRender(top);
    else renderClockHome(top);
    drawPanel(top);
}

static void goTo(int s) {
    g_machine.ui.screen = s;
    g_machine.ui.pressedId = -1;
    requestRedraw();
}

void uiWake(void) {
    g_machine.ui.lastInteractionMs = millis();
    if (g_machine.ui.ctlHidden) { g_machine.ui.ctlHidden = false; requestRedraw(); }
}

void uiSetMode(int md) {
    Machine *m = &g_machine;
    if (md < HM_CLOCK || md > HM_VIS) return;
    m->ui.overlay = OV_NONE;
    m->ui.ctlHidden = false;
    if (md == HM_WORLD && m->rm.mapMode != 1) mapResetCam();
    if (md == HM_VIS && m->ui.mode == HM_VIS && m->ui.screen == SCR_MAIN) {   // tap VIS again: next style
        m->vis.style = (m->vis.style + 1) % VIS_STYLE_COUNT;
        configMarkDirty();
    }
    if (m->ui.mode != md) { m->ui.mode = md; configMarkDirty(); }
    m->ui.lastInteractionMs = millis();
    goTo(SCR_MAIN);
}

void uiOpenOverlay(int ov, bool toggle) {
    Machine *m = &g_machine;
    const bool same = m->ui.overlay == ov || (ov == OV_SUGGEST && m->ui.overlay >= OV_SUGGEST);
    m->ui.ctlHidden = false;
    if (toggle && same && m->ui.screen == SCR_MAIN) { m->ui.overlay = OV_NONE; goTo(SCR_MAIN); return; }
    m->ui.overlay = ov;
    if (ov == OV_LIKES) m->ui.favPage = 0;
    else rmFillList(overlayListKind(ov), NULL, 0);
    goTo(SCR_MAIN);
}

void uiOpenSearch(void) {
    g_machine.ui.ctlHidden = false;
    g_machine.ui.kbOpen = true;
    goTo(SCR_SEARCH);
}

static void searchPlay(int idx) {
    Machine *m = &g_machine;
    if (idx < 0 || idx >= m->ui.srN) return;
    // the results become the play queue, so next / prev walk them (like the firmware's PLAY ALL)
    for (int i = 0; i < m->ui.srN; i++) m->play.recs[i] = m->ui.srRec[i];
    m->play.count = m->ui.srN;
    m->play.index = idx;
    snprintf(m->play.label, sizeof m->play.label, "SEARCH");
    RdbStation s;
    if (!sdbStationAt(m->ui.srRec[idx], &s) || !sdbLoadUrl(&s)) { uiWarn("No stream URL for that station", 3000); return; }
    m->currentStation = -1;
    m->play.source = PLAYSRC_RMAP;
    rmOnPlayStart(s.uuid, s.name, s.lang, s.cc, s.codec, s.hls);
    tuneUrl(s.url);
}

static void dispatch(int id) {
    Machine *m = &g_machine;
    m->ui.lastInteractionMs = millis();
    switch (id) {
        case B_PREV: case B_NP_PREV: prevStation(); break;
        case B_PLAY: case B_NP_PLAY: playPause(); break;
        case B_NEXT: case B_NP_NEXT: nextStation(); break;
        case B_VOL_DN: case B_NP_VOLDN: setVolume(m->audio.volume - 1); break;
        case B_VOL_UP: case B_NP_VOLUP: setVolume(m->audio.volume + 1); break;
        case B_ALARM_CARD: goTo(SCR_ALARM); break;
        case B_STATIONS:
            if (m->currentStation >= 0) m->ui.stationPage = m->currentStation / kStationPageSize;
            goTo(SCR_STATIONS);
            break;
        case B_SETTINGS: goTo(SCR_SETTINGS); break;
        case B_BACK:
            if (m->ui.screen == SCR_ALARM || m->ui.screen == SCR_SETTINGS) configMarkDirty();
            goTo(SCR_MAIN);
            break;
        case B_HOUR_UP: m->alarmHours = (m->alarmHours + 1) % 24; configMarkDirty(); break;
        case B_HOUR_DN: m->alarmHours = (m->alarmHours + 23) % 24; configMarkDirty(); break;
        case B_MIN_UP: m->alarmMinutes = (m->alarmMinutes + 1) % 60; configMarkDirty(); break;
        case B_MIN_DN: m->alarmMinutes = (m->alarmMinutes + 59) % 60; configMarkDirty(); break;
        case B_ALARM_TOGGLE: m->alarmEnabled = !m->alarmEnabled; m->alarmFiredKey = -1; configMarkDirty(); break;
        case B_ALARM_VOL_DN: if (m->alarmVolume > 0) m->alarmVolume--; configMarkDirty(); break;
        case B_ALARM_VOL_UP: if (m->alarmVolume < 21) m->alarmVolume++; configMarkDirty(); break;
        case B_ST_PREV: if (m->ui.stationPage > 0) m->ui.stationPage--; break;
        case B_ST_NEXT: m->ui.stationPage++; break;
        case B_SET_TMO_DN: case B_SET_TMO_UP: {
            const int n = (int) (sizeof kTimeouts / sizeof kTimeouts[0]);
            int k = 0;
            while (k < n - 1 && kTimeouts[k] < m->ui.visTimeoutSec) k++;
            k += id == B_SET_TMO_UP ? 1 : -1;
            k = k < 0 ? 0 : (k >= n ? n - 1 : k);
            m->ui.visTimeoutSec = kTimeouts[k];
            configMarkDirty();
            break;
        }
        case B_SET_VIS_FFT: m->vis.style = VIS_SPECTRUM; configMarkDirty(); break;
        case B_SET_VIS_RING: m->vis.style = VIS_RING; configMarkDirty(); break;
        case B_SET_PANEL: m->ui.panelCollapsed = !m->ui.panelCollapsed; configMarkDirty(); break;
        case B_SET_FULL: m->ui.fullscreen = !m->ui.fullscreen; break;   // applied by main.c
        case B_SET_TREND: netRefresh(); break;
        case B_SR_FIELD: m->ui.kbOpen = true; break;
        case B_SR_CLEAR: m->ui.query[0] = 0; searchRun(); break;
        case B_SR_KB: m->ui.kbOpen = !m->ui.kbOpen; break;
        case B_SR_DONE: m->ui.kbOpen = false; break;
        case B_SR_PREV: if (m->ui.srPage > 0) m->ui.srPage--; break;
        case B_SR_NEXT: m->ui.srPage++; break;
        case B_SR_SHIFT: m->ui.kbShift = !m->ui.kbShift; break;
        case B_SR_BKSP: searchType('\b'); break;
        case B_SR_SPACE: searchType(' '); break;
        case B_HOME_WORLD: uiSetMode(HM_WORLD); break;
        case B_HOME_CLOCK: uiSetMode(HM_CLOCK); break;
        case B_HOME_VIS: uiSetMode(HM_VIS); break;
        case B_HOME_SEARCH: if (m->ui.screen == SCR_SEARCH) goTo(SCR_MAIN); else uiOpenSearch(); break;
        case B_HOME_LIKES: uiOpenOverlay(OV_LIKES, true); break;
        case B_HOME_TREND: uiOpenOverlay(OV_TREND, true); break;
        case B_HOME_SUGGEST: uiOpenOverlay(OV_SUGGEST, true); break;
        case B_OV_SUG: uiOpenOverlay(OV_SUGGEST, false); break;
        case B_OV_SIM: uiOpenOverlay(OV_SIMILAR, false); break;
        case B_OV_FOR: uiOpenOverlay(OV_FORYOU, false); break;
        case B_OV_HIST: uiOpenOverlay(OV_HISTORY, false); break;
        case B_HOME_GRAB: m->ui.panelCollapsed = !m->ui.panelCollapsed; configMarkDirty(); break;
        case B_OV_PREV:
            if (m->ui.overlay == OV_LIKES) { if (m->ui.favPage > 0) m->ui.favPage--; }
            else if (m->rm.listPage > 0) m->rm.listPage--;
            break;
        case B_OV_NEXT:
            if (m->ui.overlay == OV_LIKES) m->ui.favPage++;
            else m->rm.listPage++;
            break;
        default:
            if (mapDispatch(id)) break;
            if (id >= B_STATION0 && id < B_STATION0 + kStationPageSize) {
                playStation(m->ui.stationPage * kStationPageSize + (id - B_STATION0));
                goTo(SCR_MAIN);
            } else if (id >= B_ST_REMOVE0 && id < B_ST_REMOVE0 + kStationPageSize) {
                const int slot = m->ui.stationPage * kStationPageSize + (id - B_ST_REMOVE0);
                if (m->ui.stRemoveSlot == slot) { stationRestoreDefault(slot); m->ui.stRemoveSlot = -1; }
                else { m->ui.stRemoveSlot = slot; m->ui.stRemoveMs = millis(); }
            } else if (id >= B_FAV_ROW0 && id < B_FAV_ROW0 + 10) {
                const int k = m->ui.favPage * m->ui.listRows + (id - B_FAV_ROW0);
                for (int i = 0, n = 0; i < kMaxStations; i++) {
                    if (!m->stationUrl[i][0]) continue;
                    if (n++ == k) { playStation(i); break; }
                }
            } else if (id >= B_SR_ROW0 && id < B_SR_ROW0 + 10) {
                searchPlay(m->ui.srPage * m->ui.srRows + (id - B_SR_ROW0));
            } else if (id >= B_KEY0 && id < B_KEY0 + 128) {
                searchType(id - B_KEY0);
                if (m->ui.kbShift) m->ui.kbShift = false;
            }
            break;
    }
    requestRedraw();
}

static int hitTest(int x, int y, int slop) {
    for (int i = sBtnN - 1; i >= 0; i--) {   // later buttons are drawn on top
        const UiBtn *b = &sBtn[i];
        if (x >= b->x - slop && x < b->x + b->w + slop && y >= b->y - slop && y < b->y + b->h + slop) return i;
    }
    return -1;
}

// ---- input: the mouse behaves like the GT911 finger (press highlights, release fires, steppers repeat) ----
extern Vector2 mainMouseLogical(void);   // main.c: window -> 800x480

// Keys come from raylib's key-press queue (GetKeyPressed), not IsKeyPressed: a tap shorter than one input poll
// still arrives. Held up / down / backspace auto-repeat via IsKeyPressedRepeat.
static void keyboardShortcuts(void) {
    Machine *m = &g_machine;
    const bool ctrl = IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL);
    if (m->ui.screen == SCR_SEARCH) {
        int c;
        while ((c = GetCharPressed()) > 0) if (!ctrl) searchType(c);
        if (IsKeyPressedRepeat(KEY_BACKSPACE)) searchType('\b');
    } else
        while (GetCharPressed() > 0) {}
    for (int k = GetKeyPressed(); k; k = GetKeyPressed()) {
        if (m->ui.ctlHidden) uiWake();
        requestRedraw();
        if (ctrl && k == KEY_Q) { m->quit = true; return; }
        if (k == KEY_F11) { m->ui.fullscreen = !m->ui.fullscreen; continue; }
        if (m->ui.screen == SCR_SEARCH) {
            switch (k) {
                case KEY_BACKSPACE: searchType('\b'); break;
                case KEY_ENTER: case KEY_KP_ENTER:
                    if (m->ui.srN > 0) searchPlay(m->ui.srPage * m->ui.srRows);
                    m->ui.kbOpen = false;
                    break;
                case KEY_ESCAPE: goTo(SCR_MAIN); break;
                case KEY_PAGE_DOWN: case KEY_DOWN: m->ui.srPage++; break;
                case KEY_PAGE_UP: case KEY_UP: if (m->ui.srPage > 0) m->ui.srPage--; break;
                default: break;
            }
            continue;
        }
        const bool map = uiMapLive(), list = m->ui.screen == SCR_MAIN && m->ui.overlay != OV_NONE;
        switch (k) {
            case KEY_SPACE: case KEY_K: playPause(); break;
            case KEY_RIGHT: case KEY_N: nextStation(); break;
            case KEY_LEFT: case KEY_P: prevStation(); break;
            case KEY_UP: case KEY_EQUAL: case KEY_KP_ADD: setVolume(m->audio.volume + 1); break;
            case KEY_DOWN: case KEY_MINUS: case KEY_KP_SUBTRACT: setVolume(m->audio.volume - 1); break;
            case KEY_ONE: case KEY_W: uiSetMode(HM_WORLD); break;
            case KEY_TWO: case KEY_HOME: uiSetMode(HM_CLOCK); break;
            case KEY_THREE: case KEY_SLASH: uiOpenSearch(); break;
            case KEY_F: if (ctrl) uiOpenSearch(); else if (map) mapResetCam(); break;
            case KEY_FOUR: case KEY_V: uiSetMode(HM_VIS); break;
            case KEY_L: uiOpenOverlay(OV_LIKES, true); break;
            case KEY_T: uiOpenOverlay(OV_TREND, true); break;
            case KEY_G: uiOpenOverlay(OV_SUGGEST, true); break;
            case KEY_H: heartToggle(); break;
            case KEY_M: mixCurrent(); break;
            case KEY_C: m->ui.panelCollapsed = !m->ui.panelCollapsed; configMarkDirty(); break;
            case KEY_A: goTo(SCR_ALARM); break;
            case KEY_S: goTo(SCR_SETTINGS); break;
            case KEY_E: goTo(SCR_STATIONS); break;
            case KEY_PAGE_UP: case KEY_RIGHT_BRACKET:
                if (map) mapZoomAt(400, uiPanelTop() / 2, 1.25f);
                else if (list) dispatch(B_OV_PREV);
                break;
            case KEY_PAGE_DOWN: case KEY_LEFT_BRACKET:
                if (map) mapZoomAt(400, uiPanelTop() / 2, 0.8f);
                else if (list) dispatch(B_OV_NEXT);
                break;
            case KEY_ESCAPE:
                if (m->ui.screen != SCR_MAIN) goTo(SCR_MAIN);
                else if (m->ui.overlay != OV_NONE) m->ui.overlay = OV_NONE;
                break;
            default: break;
        }
    }
    if (m->ui.screen != SCR_SEARCH) {
        if (IsKeyPressedRepeat(KEY_UP)) setVolume(m->audio.volume + 1);
        if (IsKeyPressedRepeat(KEY_DOWN)) setVolume(m->audio.volume - 1);
    }
}

void uiInput(void) {
    Machine *m = &g_machine;
    const uint32_t now = millis();
    keyboardShortcuts();
    const Vector2 mp = mainMouseLogical();
    const int x = (int) mp.x, y = (int) mp.y;
    const bool down = IsMouseButtonDown(MOUSE_BUTTON_LEFT);
    const bool pressed = IsMouseButtonPressed(MOUSE_BUTTON_LEFT) || (down && !m->ui.touchWasDown);
    const float wheel = GetMouseWheelMove();
    if (wheel != 0.f) {
        m->ui.lastInteractionMs = now;
        if (m->ui.ctlHidden) uiWake();
        else if (uiMapLive()) mapZoomAt(x, y, powf(1.25f, wheel));
        else if (m->ui.screen == SCR_MAIN && m->ui.overlay != OV_NONE) dispatch(wheel < 0 ? B_OV_NEXT : B_OV_PREV);
        else if (m->ui.screen == SCR_SEARCH) { if (wheel < 0) m->ui.srPage++; else if (m->ui.srPage > 0) m->ui.srPage--; requestRedraw(); }
    }
    if (pressed) {
        m->ui.lastInteractionMs = now;
        m->rm.tapArmed = false;
        if (m->ui.ctlHidden) {   // the first tap only brings the controls back
            m->ui.ctlHidden = false;
            m->ui.swallowTouch = true;
            requestRedraw();
        }
        const int idx = m->ui.swallowTouch ? -1 : hitTest(x, y, 0);
        if (idx >= 0) {
            m->ui.pressedId = sBtn[idx].id;
            m->ui.nextRepeatMs = now + 450;
            if (sBtn[idx].repeat) dispatch(m->ui.pressedId);
            requestRedraw();
        } else {
            m->ui.pressedId = -1;
            if (!m->ui.swallowTouch) mapTouch(x, y, 0);
        }
    } else if (down && m->ui.touchWasDown) {
        if (m->ui.pressedId >= 0) {
            int idx = -1;
            for (int i = 0; i < sBtnN; i++) if (sBtn[i].id == m->ui.pressedId) idx = i;
            if (idx < 0) m->ui.pressedId = -1;
            else if (hitTest(x, y, 24) < 0 || hitTest(x, y, 24) != hitTest(sBtn[idx].x + 1, sBtn[idx].y + 1, 0)) {
                if (hitTest(x, y, 24) < 0) { m->ui.pressedId = -1; requestRedraw(); }   // slid off: cancel
            } else if (sBtn[idx].repeat && now >= m->ui.nextRepeatMs) {
                dispatch(m->ui.pressedId);
                m->ui.nextRepeatMs = now + 110;
            }
        } else if (!m->ui.swallowTouch) mapTouch(x, y, 1);
    } else if (!down && m->ui.touchWasDown) {
        if (m->ui.pressedId >= 0) {
            const int id = m->ui.pressedId;
            bool repeat = false;
            for (int i = 0; i < sBtnN; i++) if (sBtn[i].id == id) repeat = sBtn[i].repeat;
            m->ui.pressedId = -1;
            if (!repeat) dispatch(id);
            requestRedraw();
        } else if (!m->ui.swallowTouch) mapTouch(m->ui.touchX, m->ui.touchY, 2);
    }
    if (down) { m->ui.touchX = x; m->ui.touchY = y; }
    if (!down) m->ui.swallowTouch = false;
    m->ui.touchWasDown = down;
}

void uiTick(void) {
    Machine *m = &g_machine;
    const uint32_t now = millis();
    if (m->ui.screen == SCR_MAIN && m->ui.mode != HM_CLOCK && m->ui.overlay == OV_NONE && !m->ui.ctlHidden &&
        m->ui.visTimeoutSec > 0 && m->ui.pressedId < 0 && !m->rm.dragging && !m->ui.touchWasDown &&
        now - m->ui.lastInteractionMs > (uint32_t) m->ui.visTimeoutSec * 1000u) {
        m->ui.ctlHidden = true;
        requestRedraw();
    }
    static uint32_t warnSeen;   // pacing only: redraw once when a warning expires
    if (m->ui.warnUntilMs != warnSeen && !warnActive()) { warnSeen = m->ui.warnUntilMs; requestRedraw(); }
    if (m->ui.stRemoveSlot >= 0 && now - m->ui.stRemoveMs > 4000) { m->ui.stRemoveSlot = -1; requestRedraw(); }
}

int uiFrameIntervalMs(void) {
    const Machine *m = &g_machine;
    if (m->ui.screen == SCR_MAIN && m->ui.mode == HM_VIS && m->ui.overlay == OV_NONE) return 33;     // ~30 fps like the P4
    if (m->ui.pressedId >= 0 || m->rm.dragging) return 16;
    if (m->audio.playing && !m->audio.sound) return 250;   // "Connecting... N%"
    if (m->ui.screen == SCR_SEARCH) return 500;            // cursor blink
    if (m->ui.screen == SCR_MAIN && (m->ui.mode != HM_CLOCK || m->ui.overlay != OV_NONE))
        return 60000;                                      // world map / lists only show HH:MM
    return 1000;                                           // clock seconds (and the HH:MM:SS headers)
}
