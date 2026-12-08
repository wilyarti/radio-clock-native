// Radio clock, Linux desktop port. One header for the whole program.
//
// Style (same rules as the firmware): every setting and every piece of logical runtime state lives in the one
// global super struct g_machine (Casey Muratori style). Frame buffers, scratch, the PCM rings, loaded file
// blobs and library handles (raylib fonts / textures, the mpv handle, curl) are exempt and stay file-static.
//
// The UI is drawn immediate-mode on a logical 800x480 canvas, the same coordinates as the P4 firmware
// (src/ui_p4*.cpp/.inl), so layouts can be compared number for number.
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "raylib.h"
#include "plat.h"
#include "rm_fmt.h"
#include "rm_parse.h"

#define W 800
#define H 480
#define kMaxStations 32
#define kStationPageSize 8
#define kUrlMax 512
#define kListMax 128
#define kPlayQueueMax 128
#define kVisBands 64
#define kSearchMax 60

// ---- screens / modes / overlays (numbers match the firmware where they exist) ----
enum Screen { SCR_MAIN = 0, SCR_ALARM = 1, SCR_STATIONS = 2, SCR_SETTINGS = 3, SCR_SEARCH = 9 };
enum HomeMode { HM_CLOCK = 0, HM_WORLD = 1, HM_VIS = 2 };
enum HomeOverlay { OV_NONE = 0, OV_LIKES, OV_TREND, OV_SUGGEST, OV_HISTORY, OV_FORYOU, OV_SIMILAR };
enum { RM_LIST_TREND_24H = 0, RM_LIST_TREND_7D, RM_LIST_HISTORY, RM_LIST_FORYOU, RM_LIST_SIMILAR, RM_LIST_SUGGEST };
enum { PLAYSRC_PRESETS = 0, PLAYSRC_RMAP = 1 };
enum { VIS_SPECTRUM = 0, VIS_RING = 1, VIS_STYLE_COUNT = 2 };   // config visStyle=1 (the old SCOPE) is RING

typedef struct {
    // ---- configuration (command line + config file) ----
    char dataDir[512];          // contains radiomap/ and radiodb/
    char configDir[512];        // ~/.config/radioclock
    int winScale;               // --scale N: fixed window of 800N x 480N device pixels (0 = from the display DPI)
    bool noAudio;               // --no-audio: decode with mpv but do not open a sound device (tests / headless)
    bool dirty;                 // config needs saving
    uint32_t dirtyMs;

    uint32_t nowMs;             // monotonic ms since start, set once per frame
    bool quit;

    // ---- saved stations (the 32 STATIONS slots) ----
    char stationUrl[kMaxStations][kUrlMax];
    char stationName[kMaxStations][128];
    char defaultUrl[kMaxStations][kUrlMax];
    int currentStation;         // slot playing, -1 = not a slot

    // ---- playback ----
    struct {
        char stream[kUrlMax];   // URL tuned (or last tuned)
        bool playing;           // a stream is wanted (firmware audioIsPlaying)
        bool stopped;           // firmware playerStopped
        bool sound;             // decoded audio is reaching the output
        int buffering;          // 0..100 while connecting / re-buffering, -1 otherwise
        int volume;             // 0..21 (firmware scale)
        char codec[24];
        int bitrateK;
        int sampleRate;
        float cacheSec;         // demuxer cache ahead of playback (BUFFER meter)
        char icyName[96];       // stream's own station name
        char track[160];        // now-playing title (icy-title / media title)
        char error[128];
        uint32_t startMs;
        uint32_t lastPcmMs;
    } audio;

    // play queue (MIX / list), firmware g_machine.play
    struct {
        int source;
        uint32_t recs[kPlayQueueMax];
        int count, index;
        char label[16];
    } play;

    // ---- alarm ----
    int alarmHours, alarmMinutes, alarmVolume;
    bool alarmEnabled;
    int alarmFiredKey;          // yday*1440+minute of the last trigger (fires once per minute)
    int volumeBeforeAlarm;

    // ---- UI ----
    struct {
        int screen;
        int mode, overlay;
        bool panelCollapsed, ctlHidden;
        uint32_t lastInteractionMs;
        int pressedId;
        uint32_t nextRepeatMs;
        bool touchWasDown, swallowTouch;
        int touchX, touchY;
        int favPage, listRows, stationPage;
        int stRemoveSlot;
        uint32_t stRemoveMs;
        char warnText[128];
        uint32_t warnUntilMs;
        bool redraw;
        int visTimeoutSec;      // "Hide controls after" (world / vis only), 0 = never
        bool fullscreen;
        // search screen
        char query[kSearchMax + 4];
        bool kbOpen, kbShift;
        int srPage;
        int srN;
        uint32_t srTotal;
        uint32_t srRec[kListMax];
        int srRows;
        uint32_t srGen, srDoneGen;
    } ui;

    // ---- Radio Map (world map, lists, trending) ----
    struct {
        bool starLoaded, geoLoaded, worldLoaded, neighLoaded, histLoaded;
        uint32_t starN, geoN;
        char mapErr[96];
        uint32_t setHash, searchSetHash, neighSetHash;
        bool setStale;
        bool searchOk;
        char searchErr[96];
        // camera (map units: x 0..1, y 0..0.5)
        int mapMode;
        float camS, camX, camY;
        bool dragging, tapArmed;
        int tapX, tapY;
        float downCamX, downCamY;
        uint8_t selUuid[16];
        int selStar, selGeo;
        // now playing (Radio Map identity)
        char playUuid[40], playName[128], playLang[24], playCc[4], playCodec[16];
        bool playHls, playFg;
        bool listenOpen, heard;
        uint32_t listenAccumMs, listenFlushedMs, lastListenMs;
        // TTFS + stream-health telemetry state (mirrors Radio-browser app.js)
        bool ttfsActive;
        uint32_t ttfsStartMs;
        bool ttfsHls;
        char ttfsCodec[16];
        uint32_t playSeq;
        bool streamSuccessSent, streamFailureSent;
        // trending / flagged
        RmTrending trending;
        bool trendingOk;
        int trendState;         // 0 idle, 1 loading, 2 ok, 3 error
        char trendErr[96];
        int trendingWin;        // 0 = 24H, 1 = 7D
        int flaggedN;
        bool flaggedOk;
        // the list shown in an overlay
        int listKind, listN, listPage, listSel;
        uint32_t listRec[kListMax];
        char listTitle[16];
        // saved slot -> star row cache (Suggested)
        int32_t slotStar[kMaxStations];
        uint32_t slotStarKey[kMaxStations];
    } rm;

    // ---- visualiser ----
    struct {
        int style;
        float level[kVisBands], smooth[kVisBands], peak[kVisBands], peakSmooth[kVisBands], peakVel[kVisBands];
        uint32_t peakHoldUntil[kVisBands];
        float specPeak, specFloor;
        float ref;              // RING auto-gain reference (dB), firmware updateLevels
        float ringBass;         // smoothed bass (pulses the ring radius)
        int ringPal, ringPalTo; // RING palette crossfade (firmware ringPal*)
        float ringPalFade;
        uint32_t ringPalAt;
        bool ringPalLock;
        uint32_t lastMs;
        float fps;
    } vis;

    // ---- Sentry telemetry ----
    struct {
        bool enabled;           // user toggle (default true when DSN configured)
        bool configured;        // true when a valid DSN was parsed
        bool testMode;          // tags metrics/events with test=1 (--no-audio / --test / RADIOCLOCK_TEST=1)
        uint32_t sent;
        uint32_t failed;
        uint32_t queued;
        char lastErr[96];
    } sentry;

    // ---- stats ----
    struct {
        uint32_t frames, framesWindow, windowMs;
        float fps;
        double cpuPct;
        uint32_t cpuMs;
        double cpuLast;
    } stats;
} Machine;

extern Machine g_machine;

// ---- time ----
uint32_t millis(void);

// ---- gfx.c: fonts, text, shapes, icons (logical 800x480 coordinates) ----
enum FontId { F_S9 = 0, F_S12, F_B9, F_B12, F_B18, F_B24, F_B48, F_TINY, F_COUNT };
enum Align { A_LEFT = 0, A_CENTER = 1, A_RIGHT = 2 };
#define RGB(r, g, b) ((Color){(unsigned char) (r), (unsigned char) (g), (unsigned char) (b), 255})
void gfxLoadFonts(float scale);
void gfxUnloadFonts(void);
const char *gfxFontInfo(void);
int textWidth(int f, const char *s);
void txt(int f, const char *s, int x, int baseline, Color c, int align);
void fitText(int f, const char *s, int maxW, char *out, size_t n);
void txtFit(int f, const char *s, int x, int baseline, Color c, int maxW);
void wrap2(int f, const char *s, int maxW, char *l1, char *l2, size_t n);
void txtDots(int f, const char *s, int x, int baseline, Color c, int maxW);
void fillRect(int x, int y, int w, int h, Color c);
void hline(int x, int y, int w, Color c);
void vline(int x, int y, int h, Color c);
void line(float x0, float y0, float x1, float y1, Color c);
void thickLine(float x0, float y0, float x1, float y1, float w, Color c);
void fillRound(int x, int y, int w, int h, int r, Color c);
void strokeRound(int x, int y, int w, int h, int r, Color c);
void fillCircle(float cx, float cy, float r, Color c);
void strokeCircle(float cx, float cy, float r, Color c);
void ring(float cx, float cy, float r, float w, Color c);
void fillTri(float x0, float y0, float x1, float y1, float x2, float y2, Color c);
Color mixc(Color a, Color b, int t256);
Color rainbowColor(int spectrum);
void hseg(float xL, float xR, float cy, float t, Color c);
void vseg(float cx, float yT, float yB, float t, Color c);
void digit7(int x, int y, int w, int h, int t, int d, Color on);
void colon7(int x, int y, int h, int t, Color c);
void drawTile(int x, int y, int s, Color col, const char *ini, const char *cc, bool big);
void iconPlay(int cx, int cy, int s, Color c);
void iconPause(int cx, int cy, int s, Color c);
void iconPrev(int cx, int cy, int s, Color c);
void iconNext(int cx, int cy, int s, Color c);
void iconMinus(int cx, int cy, int s, Color c);
void iconPlus(int cx, int cy, int s, Color c);
void iconUp(int cx, int cy, int s, Color c);
void iconDown(int cx, int cy, int s, Color c);
void iconBack(int cx, int cy, int s, Color c);
void iconHeart(int cx, int cy, int s, Color c, bool filled);
void iconGear(int cx, int cy, int s, Color c, Color bg);
void iconGlobe(int cx, int cy, int s, Color c);
void iconClock(int cx, int cy, int s, Color c);
void iconSearch(int cx, int cy, int s, Color c);
void iconBars(int cx, int cy, int s, Color c);
void iconTrend(int cx, int cy, int s, Color c);
void iconSparkle(int cx, int cy, int s, Color c);
void iconNote(int cx, int cy, int s, Color c);
void iconBell(int x, int y, int s, Color c);

// palette (firmware ui_p4.cpp + the web palette of ui_p4_home.inl)
#define C_BG     RGB(8, 10, 18)
#define C_BAR    RGB(18, 24, 40)
#define C_CARD   RGB(22, 28, 46)
#define C_EDGE   RGB(52, 64, 96)
#define C_BTN    RGB(38, 50, 82)
#define C_PRESS  RGB(30, 120, 230)
#define C_TEXT   RGB(255, 255, 255)
#define C_DIM    RGB(130, 140, 165)
#define C_ACCENT RGB(60, 220, 255)
#define C_GOOD   RGB(70, 230, 110)
#define C_BAD    RGB(240, 70, 70)
#define C_SEG_OFF RGB(24, 30, 46)
#define P_BG     RGB(13, 15, 20)
#define P_PANEL  RGB(22, 26, 34)
#define P_LINE   RGB(42, 48, 60)
#define P_FG     RGB(232, 235, 241)
#define P_DIM    RGB(138, 147, 166)
#define P_ACC    RGB(255, 184, 77)
#define P_ACC_DN RGB(225, 160, 64)
#define P_SEG    RGB(17, 20, 27)
#define P_SEG_ON RGB(42, 48, 60)
#define P_GRAB   RGB(58, 65, 80)
#define P_BTN    RGB(30, 35, 46)
#define P_ON_ACC RGB(27, 20, 4)
#define P_ROW    RGB(20, 24, 32)
#define P_ROW_CUR RGB(46, 38, 22)
#define P_RED    RGB(255, 110, 110)

// ---- ui.c ----
void uiRender(void);
void uiInput(void);            // mouse + keyboard for this frame
void uiTick(void);             // timers: hide controls, warn expiry
int  uiFrameIntervalMs(void);   // how soon the next frame is needed when nothing else happens
void uiWarn(const char *msg, uint32_t ms);
void uiSetMode(int m);
void uiOpenOverlay(int ov, bool toggle);
void uiOpenSearch(void);
void uiWake(void);
int  uiPanelTop(void);
bool uiMapLive(void);
void requestRedraw(void);
// button registry (per-frame scratch, exempt from g_machine)
bool button(int id, int x, int y, int w, int h, Color base, bool repeat);
bool hotspot(int id, int x, int y, int w, int h);

// ---- map.c ----
void mapRender(void);
void mapResetCam(void);
void mapClampCam(void);
void mapZoomAt(int sx, int sy, float factor);
bool mapTouch(int x, int y, int phase);   // 0 down, 1 move, 2 up
bool mapDispatch(int id);
enum { B_RMAP_ZOOMIN = 800, B_RMAP_ZOOMOUT, B_RMAP_FIT, B_RMAP_MIX, B_RMAP_HEART, B_RMAP_WIN24, B_RMAP_WIN7,
       B_RMAP_ROW0 = 820 };

// ---- vis.c ----
void visRender(int top);
void visUpdate(void);
const char *visRingPalText(char *out, size_t n);
void visRingPalCommand(const char *arg);

// ---- audio.c ----
bool audioInit(bool noDevice);
void audioShutdown(void);
void audioPoll(void);
void audioPlayUrl(const char *url);
void audioStop(void);
void audioApplyVolume(void);
int  audioPcmMono(float *out, int n);     // latest n output samples (what is being heard), returns count
const char *audioOutputName(void);

// ---- sdb.c: search.bin + urls.bin (C port of src/radiodb_bin.cpp) ----
typedef struct {
    char uuid[40];
    char name[128];
    char url[kUrlMax];
    char country[48];
    char cc[4];
    char lang[24];
    char codec[12];
    uint16_t bitrate;
    bool hls;
    uint32_t clicks;
    uint32_t urlOff;
    uint16_t urlLen;
} RdbStation;
bool sdbLoad(const char *dir, char *err, size_t errn);
void sdbUnload(void);
bool sdbLoaded(void);
uint32_t sdbCount(void);
uint32_t sdbSetHash(void);
int  sdbFindUuid(const uint8_t uuid[16]);
int  sdbFindUuidStr(const char *uuid);
bool sdbStationAt(uint32_t rec, RdbStation *out);
bool sdbLoadUrl(RdbStation *s);
int  sdbSearch(const char *name, uint32_t *recOut, int maxOut, uint32_t *total);

// ---- rm.c: Radio Map glue (lists, suggest, mix, history, trending results) ----
void rmBegin(void);
void rmTick(void);
int  rmFillList(int kind, char *err, size_t errn);
bool rmPlayUuid(const char *uuid);
bool rmPlayListAt(int index);
bool rmPlayRec(uint32_t rec, const char *label);
bool rmStartMix(const uint8_t uuid[16]);
int  rmSimilar(const uint8_t uuid[16], int32_t *starOut, int maxn);
int  rmForYou(int32_t *starOut, int maxn);
int  rmSuggest(int32_t *starOut, int maxn, int *seedsOut);
void rmOnPlayStart(const char *uuid, const char *name, const char *lang, const char *cc, const char *codec, bool hls);
void rmOnTuneUrl(const char *url);
void rmOnSound(void);
void rmOnStreamError(const char *reason);
void rmOnFocusChange(bool fg);
void rmClearPlay(void);
void rmOnStop(void);
int  rmFlaggedUuid(const char *uuid);
void rmSearchMissText(char *out, size_t n);
const char *rmListTitle(int kind);
void rmHistorySaveNow(void);
void rmMeta(const RdbStation *st, char *out, size_t n);

// ---- playback actions (ui.c) ----
void playUrl(const char *url, int slot);
void tuneUrl(const char *url);          // low level: start the stream, no source bookkeeping
void playStation(int slot);
void playPause(void);
void startRadio(void);
void stopRadio(void);
void nextStation(void);
void prevStation(void);
void setVolume(int v);
void heartToggle(void);
void mixCurrent(void);
int  stationFindUrl(const char *url);
int  stationFirstEmpty(void);
bool stationIsCustom(int slot);
int  stationToggleUrl(const char *url, const char *name);
void stationSave(int slot, const char *url, const char *name);
void stationRestoreDefault(int slot);
void alarmCheck(void);
void alarmTrigger(void);

// ---- config.c ----
void configDefaults(void);
void configLoad(void);
void configSave(void);
void configMarkDirty(void);
void configPath(char *out, size_t n, const char *file);

// ---- net.c ----
void netBegin(void);
void netRefresh(void);
void netPoll(void);
const char (*netFlagged(void))[40];

// ---- sentry.c ----
void sentryBegin(void);
void sentryShutdown(void);
void sentryPoll(void);
void sentrySetEnabled(bool on);
void sentryMetricListen(const char *uuid, const char *name, const char *lang, const char *cc,
                        const char *codec, bool fg, double secs);
void sentryMetricTtfs(const char *outcome, bool hls, const char *codec, double ms);
void sentryStreamEvent(bool success, const char *uuid, const char *reason);
void sentrySendTest(void);

// ---- console.c ----
void consoleBegin(void);
void consolePoll(void);
void consoleExec(const char *line, char *reply, size_t n);

// ---- main.c ----
void requestScreenshot(const char *path);
