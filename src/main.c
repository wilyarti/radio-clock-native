// radioclock: Linux desktop port of the esp32RadioAlarmClock P4 UI.
//
// Frame pacing (CPU rule: no busy loops, low frame rate when nothing animates): raylib's own pacing is off
// (SetTargetFPS(0), no vsync hint) and the loop sleeps with clock_nanosleep. Input is polled every kPollMs while
// idle; a frame is only drawn when something asked for one (input, a stream event, a console command) or when
// the screen's own interval is due (uiFrameIntervalMs: 33 ms visualiser, 1 s clock, ...). PollInputEvents runs
// exactly once per loop iteration (by hand, or inside EndDrawing) so no click edge is lost.
//
// The UI draws on a logical 800x480 canvas. It is rendered into a texture of 800s x 480s (s = the window's fit
// scale, fonts loaded at s) through a Camera2D with zoom s, then blitted letterboxed: crisp at any window size.
#include "rc.h"
#include "rlgl.h"
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#include <time.h>

Machine g_machine;

static RenderTexture2D sRt;          // library handle (exempt)
static float sScale = 1.f, sFit = 1.f;
static int sOffX, sOffY;
static char sShotPath[512];          // pending screenshot request (scratch)
static struct timespec sT0;
static const int kPollMs = 15;

uint32_t millis(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t) ((t.tv_sec - sT0.tv_sec) * 1000 + (t.tv_nsec - sT0.tv_nsec) / 1000000);
}

void requestScreenshot(const char *path) {
    snprintf(sShotPath, sizeof sShotPath, "%s", path);
    requestRedraw();
}

Vector2 mainMouseLogical(void) {
    const Vector2 p = GetMousePosition();
    return (Vector2){(p.x - (float) sOffX) / sFit, (p.y - (float) sOffY) / sFit};
}

static void layout(void) {
    const int ww = GetScreenWidth(), wh = GetScreenHeight();
    sFit = fminf((float) ww / W, (float) wh / H);
    if (sFit <= 0.f) sFit = 1.f;
    sOffX = (int) ((ww - W * sFit) / 2.f);
    sOffY = (int) ((wh - H * sFit) / 2.f);
    // render-texture scale: the fit scale, rounded to 1/8 so tiny resizes don't reload fonts
    float s = roundf(sFit * 8.f) / 8.f;
    if (s < 0.5f) s = 0.5f;
    if (s > 4.f) s = 4.f;
    if (s != sScale || sRt.id == 0) {
        if (sRt.id) UnloadRenderTexture(sRt);
        sScale = s;
        sRt = LoadRenderTexture((int) (W * s), (int) (H * s));
        SetTextureFilter(sRt.texture, TEXTURE_FILTER_BILINEAR);
        gfxLoadFonts(s);
    }
    requestRedraw();
}

static void usage(const char *argv0) {
    printf("usage: %s [--data DIR] [--no-audio] [--no-resume] [--width W --height H] [--fullscreen]\n"
           "  --data DIR    data set: DIR/radiomap/*.bin and DIR/radiodb/{search,urls}.bin (remembered in config.ini)\n"
           "  --no-audio    decode with mpv but output to a null sink (no sound device)\n"
           "  --no-resume   do not resume the last stream on start\n"
           "Config: $XDG_CONFIG_HOME/radioclock/config.ini (default ~/.config/radioclock). Type 'help' on stdin for commands.\n",
           argv0);
}

static double cpuSeconds(void) {
    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    return (double) ru.ru_utime.tv_sec + ru.ru_utime.tv_usec / 1e6 + (double) ru.ru_stime.tv_sec + ru.ru_stime.tv_usec / 1e6;
}

static void sleepMs(int ms) {
    if (ms <= 0) return;
    struct timespec ts = {ms / 1000, (long) (ms % 1000) * 1000000L};
    while (clock_nanosleep(CLOCK_MONOTONIC, 0, &ts, &ts) == EINTR) {}
}

static void saveShot(void) {
    Image img = LoadImageFromTexture(sRt.texture);
    ImageFlipVertical(&img);
    const bool ok = ExportImage(img, sShotPath);
    UnloadImage(img);
    printf("[screenshot] %s %s (%dx%d)\n", ok ? "saved" : "FAILED", sShotPath, sRt.texture.width, sRt.texture.height);
    fflush(stdout);
    sShotPath[0] = 0;
}

int main(int argc, char **argv) {
    clock_gettime(CLOCK_MONOTONIC, &sT0);
    setvbuf(stdout, NULL, _IOLBF, 0);
    Machine *m = &g_machine;
    configDefaults();
    int winW = W, winH = H;
    bool full = false, resume = true;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--data") && i + 1 < argc) snprintf(m->dataDir, sizeof m->dataDir, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--no-audio")) m->noAudio = true;
        else if (!strcmp(argv[i], "--no-resume")) resume = false;
        else if (!strcmp(argv[i], "--fullscreen")) full = true;
        else if (!strcmp(argv[i], "--width") && i + 1 < argc) winW = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--height") && i + 1 < argc) winH = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) { usage(argv[0]); return 0; }
        else { fprintf(stderr, "unknown argument %s\n", argv[i]); usage(argv[0]); return 2; }
    }
    configLoad();
    if (!m->dataDir[0]) {   // no --data and none remembered: the repo's build output next to the binary, then cwd
        char exe[400] = "";
        const ssize_t L = readlink("/proc/self/exe", exe, sizeof exe - 1);
        if (L > 0) { exe[L] = 0; char *sl = strrchr(exe, '/'); if (sl) *sl = 0; }
        const char *cands[] = {"%s/../tools/out", "%s/../tools/sdcard", "tools/out", "../tools/out", "tools/sdcard", "../tools/sdcard"};
        for (size_t i = 0; i < sizeof cands / sizeof cands[0] && !m->dataDir[0]; i++) {
            char d[512], probe[600];
            snprintf(d, sizeof d, cands[i], exe);
            snprintf(probe, sizeof probe, "%s/radiomap", d);
            struct stat st;
            if (stat(probe, &st) == 0 && S_ISDIR(st.st_mode)) {
                char *r = realpath(d, NULL);
                snprintf(m->dataDir, sizeof m->dataDir, "%s", r ? r : d);
                free(r);
            }
        }
        if (!m->dataDir[0]) snprintf(m->dataDir, sizeof m->dataDir, "%s", "tools/out");
        printf("[data] using %s (override with --data DIR)\n", m->dataDir);
    }
    if (strlen(m->dataDir) > 120)   // rm_data.c (shared with the firmware) builds paths in char[160]
        fprintf(stderr, "[data] warning: data path is long (%zu chars); keep it under 120 for star.bin / world.bin\n", strlen(m->dataDir));

    SetTraceLogLevel(LOG_WARNING);
    SetConfigFlags(FLAG_WINDOW_RESIZABLE);
    InitWindow(winW, winH, "Radio clock");
    SetWindowMinSize(400, 240);
    SetTargetFPS(0);
    SetExitKey(KEY_NULL);   // Esc is "back"; quit is Ctrl+Q / the window close button
    rlDisableBackfaceCulling();
    if (full) { m->ui.fullscreen = true; }
    layout();

    rmBegin();
    if (!audioInit(m->noAudio)) fprintf(stderr, "[audio] mpv unavailable: playback disabled\n");
    netBegin();
    consoleBegin();
    printf("radioclock " GIT_REV ": type 'help' for commands\n");
    if (resume && !m->audio.stopped && (m->audio.stream[0] || m->currentStation >= 0)) startRadio();

    bool polled = false, fullApplied = false;
    uint32_t lastFrame = 0, nextAlarmCheck = 0, statWin = millis();
    double cpuWin = cpuSeconds();
    int framesWin = 0;
    m->ui.lastInteractionMs = millis();
    requestRedraw();
    while (!m->quit) {
        if (!polled) PollInputEvents();
        polled = false;
        if (WindowShouldClose()) break;
        const uint32_t now = millis();
        m->nowMs = now;
        if (m->ui.fullscreen != fullApplied) {
            ToggleBorderlessWindowed();
            fullApplied = m->ui.fullscreen;
            layout();
        }
        if (IsWindowResized()) layout();

        consolePoll();
        audioPoll();
        netPoll();
        uiInput();
        uiTick();
        rmTick();
        if (now >= nextAlarmCheck) { alarmCheck(); nextAlarmCheck = now + 500; }
        if (m->dirty && now - m->dirtyMs > 2000) configSave();

        const int interval = uiFrameIntervalMs();
        bool due = now - lastFrame >= (uint32_t) interval;
        if (interval >= 1000) {   // clocks: redraw on the wall-clock second / minute boundary, not N ms after the last frame
            static time_t lastSlot;
            const time_t slot = time(NULL) / (interval / 1000);
            due = slot != lastSlot;
            if (due) lastSlot = slot;
        }
        if (m->ui.redraw || due || sShotPath[0]) {
            m->ui.redraw = false;
            lastFrame = now;
            if (m->ui.mode == HM_VIS && m->ui.screen == SCR_MAIN) visUpdate();
            BeginTextureMode(sRt);
            BeginMode2D((Camera2D){.zoom = sScale});
            uiRender();
            EndMode2D();
            EndTextureMode();
            if (sShotPath[0]) saveShot();
            BeginDrawing();
            ClearBackground(BLACK);
            DrawTexturePro(sRt.texture, (Rectangle){0, 0, (float) sRt.texture.width, (float) -sRt.texture.height},
                           (Rectangle){(float) sOffX, (float) sOffY, W * sFit, H * sFit}, (Vector2){0, 0}, 0.f, WHITE);
            EndDrawing();   // also polls input
            polled = true;
            framesWin++;
        }
        if (now - statWin >= 2000) {
            const double c = cpuSeconds();
            m->stats.cpuPct = 100.0 * (c - cpuWin) / ((now - statWin) / 1000.0);
            m->stats.fps = framesWin * 1000.f / (float) (now - statWin);
            cpuWin = c;
            statWin = now;
            framesWin = 0;
        }
        // sleep until the next frame is due, but no longer than the input poll period
        int wait = kPollMs;
        if (interval < 1000) {
            const int left = interval - (int) (millis() - lastFrame);
            if (left < wait) wait = left;
        }
        if (m->ui.redraw) wait = 0;
        sleepMs(wait);
    }
    if (m->dirty) configSave();
    rmHistorySaveNow();
    audioShutdown();
    gfxUnloadFonts();
    if (sRt.id) UnloadRenderTexture(sRt);
    CloseWindow();
    return 0;
}
