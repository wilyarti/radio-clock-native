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
#include "icon_png.h"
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

// GLFW's init hint, if the GLFW inside / beside raylib exports it (weak: absent = not called)
extern void glfwInitHint(int hint, int value) __attribute__((weak));

static RenderTexture2D sRt;          // library handle (exempt)
static int sScale = 0;               // integer canvas scale: device px per logical px
static int sOffX, sOffY;             // letterbox offset of the canvas in the framebuffer (device px)
static float sMouseK = 1.f;          // framebuffer px per raylib screen unit (1 unless the platform scales)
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
    return (Vector2){(p.x * sMouseK - (float) sOffX) / (float) sScale, (p.y * sMouseK - (float) sOffY) / (float) sScale};
}

// The canvas is drawn at an INTEGER scale k into a render texture of exactly 800k x 480k device pixels and copied
// 1:1 (POINT filter, integer offset) into the framebuffer: no resampling anywhere, so text and lines stay sharp.
// Windowed, the window is exactly 800N x 480N; full screen letterboxes at the largest integer k that fits.
static void layout(void) {
    const int rw = GetRenderWidth(), rh = GetRenderHeight();
    int k = rw / W < rh / H ? rw / W : rh / H;
    k = k < 1 ? 1 : (k > 8 ? 8 : k);
    sOffX = (rw - W * k) / 2;
    sOffY = (rh - H * k) / 2;
    sMouseK = GetScreenWidth() > 0 ? (float) rw / (float) GetScreenWidth() : 1.f;
    if (k != sScale || sRt.id == 0) {
        if (sRt.id) UnloadRenderTexture(sRt);
        sScale = k;
        sRt = LoadRenderTexture(W * k, H * k);
        SetTextureFilter(sRt.texture, TEXTURE_FILTER_POINT);
        gfxLoadFonts((float) k);
        printf("[display] framebuffer %dx%d, canvas scale %d (%dx%d at %d,%d)\n", rw, rh, k, W * k, H * k, sOffX, sOffY);
    }
    requestRedraw();
}

static void usage(const char *argv0) {
    printf("usage: %s [--data DIR] [--scale 1-4] [--fullscreen] [--no-audio] [--no-resume] [--test]\n"
           "  --data DIR    data set: DIR/radiomap/*.bin and DIR/radiodb/{search,urls}.bin (remembered in config.ini)\n"
           "  --no-audio    decode with mpv but output to a null sink (no sound device; implies --test)\n"
           "  --no-resume   do not resume the last stream on start\n"
           "  --test        tag Sentry telemetry with test=1 so it is excluded from public trending stats\n"
           "  --scale N     fixed window of 800N x 480N pixels, N = 1..4 (remembered; default: the display's DPI scale)\n"
           "  --fullscreen  full screen, canvas centred at the largest whole-number scale that fits (F11 toggles)\n"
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
    int argScale = 0;
    bool full = false, resume = true;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--data") && i + 1 < argc) snprintf(m->dataDir, sizeof m->dataDir, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--no-audio")) m->noAudio = true;
        else if (!strcmp(argv[i], "--no-resume")) resume = false;
        else if (!strcmp(argv[i], "--test")) m->sentry.testMode = true;
        else if (!strcmp(argv[i], "--fullscreen")) full = true;
        else if (!strcmp(argv[i], "--scale") && i + 1 < argc) {
            argScale = atoi(argv[++i]);
            if (argScale < 1 || argScale > 4) { fprintf(stderr, "--scale must be 1..4\n"); return 2; }
            m->winScale = argScale;   // wins over config.ini, and is saved there
        } else if ((!strcmp(argv[i], "--width") || !strcmp(argv[i], "--height")) && i + 1 < argc) {
            i++;
            fprintf(stderr, "note: %s is ignored: the window is a fixed 800x480 times --scale\n", argv[i - 1]);
        }
        else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) { usage(argv[0]); return 0; }
        else { fprintf(stderr, "unknown argument %s\n", argv[i]); usage(argv[0]); return 2; }
    }
    configLoad();
    if (!m->dataDir[0]) {   // no --data and none remembered: the repo's build output next to the binary, then cwd
        char exe[400] = "";
        const ssize_t L = readlink("/proc/self/exe", exe, sizeof exe - 1);
        if (L > 0) { exe[L] = 0; char *sl = strrchr(exe, '/'); if (sl) *sl = 0; }
        const char *cands[] = {"%s/data", "data", "%s/../tools/out", "tools/out", "../tools/out", "tools/sdcard"};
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
        if (!m->dataDir[0]) snprintf(m->dataDir, sizeof m->dataDir, "%s", "data");
        printf("[data] using %s (override with --data DIR)\n", m->dataDir);
    }
    if (strlen(m->dataDir) > 120)   // rm_data.c (shared with the firmware) builds paths in char[160]
        fprintf(stderr, "[data] warning: data path is long (%zu chars); keep it under 120 for star.bin / world.bin\n", strlen(m->dataDir));

    SetTraceLogLevel(LOG_WARNING);
    // Window identity for the desktop: GLFW uses the title passed at creation as the X11 WM_CLASS
    // (res_class) and RESOURCE_NAME as res_name, so create it as "radioclock" (matches StartupWMClass in
    // radioclock.desktop) and set the visible title afterwards. Wayland's app_id can't be set through raylib
    // (it resets window hints), so prefer GLFW's X11 backend (XWayland on GNOME) when this GLFW has a choice.
    setenv("RESOURCE_NAME", "radioclock", 1);
    if (glfwInitHint) glfwInitHint(0x00050003 /* GLFW_PLATFORM */, 0x00060004 /* GLFW_PLATFORM_X11 */);
    SetConfigFlags(0);   // fixed size: no FLAG_WINDOW_RESIZABLE
    InitWindow(W, H, "radioclock");
    SetWindowTitle("Radio Clock");
    {
        Image icon = LoadImageFromMemory(".png", kIconPng, (int) sizeof kIconPng);
        if (icon.data) { SetWindowIcon(icon); UnloadImage(icon); }
    }
    {   // window size: 800N x 480N, N from --scale / config, else the display's DPI scale; never larger than the monitor
        const int mon = GetCurrentMonitor();
        const Vector2 dpi = GetWindowScaleDPI();
        int n = m->winScale;
        if (n < 1 || n > 4) n = (int) lroundf(dpi.x);
        n = n < 1 ? 1 : (n > 4 ? 4 : n);
        const int mw = GetMonitorWidth(mon), mh = GetMonitorHeight(mon);
        while (n > 1 && mw > 0 && mh > 0 && (W * n > mw || H * n > mh - 48)) n--;
        if (m->winScale && n != m->winScale) fprintf(stderr, "[display] --scale %d does not fit the %dx%d monitor: using %d\n", m->winScale, mw, mh, n);
        if (n != 1) {
            SetWindowSize(W * n, H * n);
            if (mw > 0) SetWindowPosition((mw - W * n) / 2, (mh - H * n) / 2);
        }
        if (argScale) configMarkDirty();
    }
    SetTargetFPS(0);
    SetExitKey(KEY_NULL);   // Esc is "back"; quit is Ctrl+Q / the window close button
    rlDisableBackfaceCulling();
    if (full) { m->ui.fullscreen = true; }
    PollInputEvents();   // let the resize land so the first layout() already has the final framebuffer size
    layout();

    rmBegin();
    if (!audioInit(m->noAudio)) fprintf(stderr, "[audio] mpv unavailable: playback disabled\n");
    netBegin();
    sentryBegin();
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
        rmOnFocusChange(IsWindowFocused() && !IsWindowHidden() && !IsWindowMinimized());

        consolePoll();
        audioPoll();
        netPoll();
        sentryPoll();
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
            DrawTextureRec(sRt.texture, (Rectangle){0, 0, (float) sRt.texture.width, (float) -sRt.texture.height},
                           (Vector2){(float) sOffX, (float) sOffY}, WHITE);   // 1:1, integer offset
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
    rmOnStop();
    if (m->dirty) configSave();
    rmHistorySaveNow();
    sentryShutdown();
    audioShutdown();
    gfxUnloadFonts();
    if (sRt.id) UnloadRenderTexture(sRt);
    CloseWindow();
    return 0;
}
