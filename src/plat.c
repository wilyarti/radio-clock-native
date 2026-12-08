// OS-specific implementations for Linux, macOS, and Windows.
// <windows.h>, CoreText, and Fontconfig live only here so they never collide with raylib.h.
#include "plat.h"
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <bcrypt.h>
#  include <direct.h>
#  include <process.h>
#  include <sys/stat.h>
#elif defined(__APPLE__)
#  include <CoreFoundation/CoreFoundation.h>
#  include <CoreText/CoreText.h>
#  include <fcntl.h>
#  include <mach-o/dyld.h>
#  include <poll.h>
#  include <sys/resource.h>
#  include <sys/stat.h>
#  include <unistd.h>
#else
#  include <fcntl.h>
#  include <fontconfig/fontconfig.h>
#  include <poll.h>
#  include <sys/resource.h>
#  include <sys/stat.h>
#  include <unistd.h>
#endif

// ---- string helpers ----
const char *rcStrcasestr(const char *hay, const char *needle) {
    if (!hay || !needle) return NULL;
    if (!needle[0]) return hay;
    const size_t nlen = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nlen && p[i] && tolower((unsigned char) p[i]) == tolower((unsigned char) needle[i])) i++;
        if (i == nlen) return p;
    }
    return NULL;
}

static bool fileExists(const char *p) {
    if (!p || !p[0]) return false;
    FILE *f = fopen(p, "rb");
    if (!f) return false;
    fclose(f);
    return true;
}

// ---- time & sleep ----
uint64_t rcNowMonotonicNs(void) {
#if defined(_WIN32)
    static LARGE_INTEGER freq;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER cnt;
    QueryPerformanceCounter(&cnt);
    const uint64_t sec = (uint64_t) (cnt.QuadPart / freq.QuadPart);
    const uint64_t rem = (uint64_t) (cnt.QuadPart % freq.QuadPart);
    return sec * 1000000000ull + (rem * 1000000000ull) / (uint64_t) freq.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t) ts.tv_sec * 1000000000ull + (uint64_t) ts.tv_nsec;
#endif
}

double rcUnixTimeSec(void) {
#if defined(_WIN32)
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER u;
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    // 100-ns intervals since 1601-01-01 -> Unix epoch 1970-01-01
    return (double) (u.QuadPart - 116444736000000000ull) * 1e-7;
#else
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (double) ts.tv_sec + (double) ts.tv_nsec * 1e-9;
#endif
}

void rcSleepMs(int ms) {
    if (ms <= 0) return;
#if defined(_WIN32)
    Sleep((DWORD) ms);
#else
    struct timespec ts = {ms / 1000, (long) (ms % 1000) * 1000000L};
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {}
#endif
}

void rcSleepUntilNs(uint64_t targetNs) {
    const uint64_t now = rcNowMonotonicNs();
    if (targetNs <= now) return;
    const uint64_t diff = targetNs - now;
#if defined(_WIN32)
    const DWORD ms = (DWORD) (diff / 1000000ull);
    if (ms > 0) Sleep(ms);
#else
    struct timespec ts = {(time_t) (diff / 1000000000ull), (long) (diff % 1000000000ull)};
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {}
#endif
}

void rcLocalTime(time_t t, struct tm *out) {
#if defined(_WIN32)
    localtime_s(out, &t);
#else
    localtime_r(&t, out);
#endif
}

void rcUtcTime(time_t t, struct tm *out) {
#if defined(_WIN32)
    gmtime_s(out, &t);
#else
    gmtime_r(&t, out);
#endif
}

long rcUtcOffsetSec(void) {
    const time_t now = time(NULL);
    struct tm loc, utc;
    rcLocalTime(now, &loc);
#if defined(_WIN32)
    rcUtcTime(now, &utc);
    loc.tm_isdst = -1;
    utc.tm_isdst = -1;
    // Compute local - UTC in seconds using calendar difference
    const time_t tLoc = mktime(&loc);
    const time_t tUtc = mktime(&utc);
    return (long) difftime(tLoc, tUtc);
#else
    (void) utc;
    return loc.tm_gmtoff;
#endif
}

// ---- process & filesystem ----
double rcCpuSeconds(void) {
#if defined(_WIN32)
    FILETIME cr, ex, kn, us;
    if (!GetProcessTimes(GetCurrentProcess(), &cr, &ex, &kn, &us)) return 0.0;
    ULARGE_INTEGER k, u;
    k.LowPart = kn.dwLowDateTime; k.HighPart = kn.dwHighDateTime;
    u.LowPart = us.dwLowDateTime; u.HighPart = us.dwHighDateTime;
    return (double) (k.QuadPart + u.QuadPart) * 1e-7;
#else
    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    return (double) ru.ru_utime.tv_sec + ru.ru_utime.tv_usec / 1e6 +
           (double) ru.ru_stime.tv_sec + ru.ru_stime.tv_usec / 1e6;
#endif
}

void rcExeDir(char *out, size_t n) {
    if (!n) return;
    out[0] = 0;
#if defined(_WIN32)
    char buf[1024];
    const DWORD L = GetModuleFileNameA(NULL, buf, (DWORD) sizeof buf - 1);
    if (L > 0 && L < sizeof buf) {
        buf[L] = 0;
        for (char *p = buf; *p; p++) if (*p == '\\') *p = '/';
        char *sl = strrchr(buf, '/');
        if (sl) *sl = 0;
        snprintf(out, n, "%s", buf);
    }
#elif defined(__APPLE__)
    char buf[1024];
    uint32_t sz = (uint32_t) sizeof buf;
    if (_NSGetExecutablePath(buf, &sz) == 0) {
        char real[1024];
        const char *src = realpath(buf, real) ? real : buf;
        snprintf(out, n, "%s", src);
        char *sl = strrchr(out, '/');
        if (sl) *sl = 0;
    }
#else
    char buf[1024];
    const ssize_t L = readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (L > 0) {
        buf[L] = 0;
        char *sl = strrchr(buf, '/');
        if (sl) *sl = 0;
        snprintf(out, n, "%s", buf);
    }
#endif
}

void rcRealPath(const char *in, char *out, size_t n) {
    if (!n) return;
    out[0] = 0;
    if (!in || !in[0]) return;
#if defined(_WIN32)
    char buf[1024];
    if (_fullpath(buf, in, sizeof buf)) {
        for (char *p = buf; *p; p++) if (*p == '\\') *p = '/';
        snprintf(out, n, "%s", buf);
    } else snprintf(out, n, "%s", in);
#else
    char *r = realpath(in, NULL);
    snprintf(out, n, "%s", r ? r : in);
    free(r);
#endif
}

void rcHostName(char *out, size_t n) {
    if (!n) return;
#if defined(_WIN32)
    DWORD sz = (DWORD) n;
    if (!GetComputerNameA(out, &sz)) snprintf(out, n, "windows");
#elif defined(__APPLE__)
    if (gethostname(out, n) != 0 || !out[0]) snprintf(out, n, "macos");
    out[n - 1] = 0;
#else
    if (gethostname(out, n) != 0 || !out[0]) snprintf(out, n, "linux");
    out[n - 1] = 0;
#endif
}

void rcDefaultConfigDir(char *out, size_t n) {
#if defined(_WIN32)
    const char *app = getenv("APPDATA");
    if (app && app[0]) snprintf(out, n, "%s/radioclock", app);
    else {
        const char *up = getenv("USERPROFILE");
        snprintf(out, n, "%s/.config/radioclock", (up && up[0]) ? up : ".");
    }
    for (char *p = out; *p; p++) if (*p == '\\') *p = '/';
#elif defined(__APPLE__)
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && xdg[0]) snprintf(out, n, "%s/radioclock", xdg);
    else {
        const char *home = getenv("HOME");
        snprintf(out, n, "%s/Library/Application Support/radioclock", (home && home[0]) ? home : ".");
    }
#else
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && xdg[0]) snprintf(out, n, "%s/radioclock", xdg);
    else {
        const char *home = getenv("HOME");
        snprintf(out, n, "%s/.config/radioclock", (home && home[0]) ? home : ".");
    }
#endif
}

void rcMkdirs(const char *path) {
    if (!path || !path[0]) return;
    char tmp[600];
    snprintf(tmp, sizeof tmp, "%s", path);
#if defined(_WIN32)
    for (char *p = tmp; *p; p++) if (*p == '\\') *p = '/';
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            if (p > tmp && p[-1] == ':') continue;   // drive letter C:/
            *p = 0;
            _mkdir(tmp);
            *p = '/';
        }
    }
    _mkdir(tmp);
#else
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    mkdir(tmp, 0755);
#endif
}

bool rcReplaceFile(const char *tmpPath, const char *dstPath) {
#if defined(_WIN32)
    return MoveFileExA(tmpPath, dstPath, MOVEFILE_REPLACE_EXISTING) != 0;
#else
    return rename(tmpPath, dstPath) == 0;
#endif
}

void rcRandomBytes(uint8_t *dst, size_t n) {
    size_t got = 0;
#if defined(_WIN32)
    if (BCryptGenRandom(NULL, dst, (ULONG) n, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0) got = n;
#else
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        while (got < n) {
            ssize_t r = read(fd, dst + got, n - got);
            if (r <= 0) break;
            got += (size_t) r;
        }
        close(fd);
    }
#endif
    if (got < n) {
        uint64_t x = rcNowMonotonicNs() ^ ((uint64_t) time(NULL) << 32) ^ 0x9e3779b97f4a7c15ull;
        if (!x) x = 0x9e3779b97f4a7c15ull;
        for (size_t i = got; i < n; i++) {
            x ^= x >> 12; x ^= x << 25; x ^= x >> 27;
            dst[i] = (uint8_t) ((x * 2685821657736338717ull) >> 56);
        }
    }
}

// ---- PCM pipe (FIFO on POSIX, Named Pipe on Windows) ----
#if defined(_WIN32)

struct RcPipe {
    HANDLE hPipe;
    OVERLAPPED ov;
    bool connected;
    bool connecting;
    bool reading;
    uint8_t rbuf[16384];
};

static void pipeArmConnect(RcPipe *p) {
    if (p->connected || p->connecting) return;
    ResetEvent(p->ov.hEvent);
    if (ConnectNamedPipe(p->hPipe, &p->ov)) {
        p->connected = true;
    } else {
        const DWORD e = GetLastError();
        if (e == ERROR_PIPE_CONNECTED) p->connected = true;
        else if (e == ERROR_IO_PENDING) p->connecting = true;
    }
}

static void pipeReset(RcPipe *p) {
    CancelIo(p->hPipe);
    if (p->connected) DisconnectNamedPipe(p->hPipe);
    p->connected = false;
    p->connecting = false;
    p->reading = false;
    pipeArmConnect(p);
}

RcPipe *rcPipeCreate(char *pathOut, size_t pathCap) {
    RcPipe *p = calloc(1, sizeof(RcPipe));
    if (!p) return NULL;
    char name[128];
    snprintf(name, sizeof name, "\\\\.\\pipe\\radioclock-%lu.pcm", (unsigned long) GetCurrentProcessId());
    p->hPipe = CreateNamedPipeA(name,
                                PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED,
                                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                                1, 65536, 65536, 0, NULL);
    if (p->hPipe == INVALID_HANDLE_VALUE) { free(p); return NULL; }
    p->ov.hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (!p->ov.hEvent) { CloseHandle(p->hPipe); free(p); return NULL; }
    snprintf(pathOut, pathCap, "%s", name);
    pipeArmConnect(p);
    return p;
}

int rcPipeRead(RcPipe *p, void *buf, size_t cap, int timeoutMs) {
    if (!p || !cap) return -1;
    if (!p->connected) {
        if (!p->connecting) pipeArmConnect(p);
        if (!p->connected) {
            if (!p->connecting) { rcSleepMs(timeoutMs > 10 ? 10 : timeoutMs); return 0; }
            const DWORD w = WaitForSingleObject(p->ov.hEvent, (DWORD) timeoutMs);
            if (w == WAIT_TIMEOUT) return 0;
            if (w != WAIT_OBJECT_0) { pipeReset(p); return 0; }
            DWORD dummy = 0;
            if (!GetOverlappedResult(p->hPipe, &p->ov, &dummy, FALSE)) { pipeReset(p); return 0; }
            p->connecting = false;
            p->connected = true;
        }
    }
    if (!p->reading) {
        ResetEvent(p->ov.hEvent);
        DWORD got = 0;
        const DWORD want = (DWORD) (cap < sizeof p->rbuf ? cap : sizeof p->rbuf);
        if (ReadFile(p->hPipe, p->rbuf, want, &got, &p->ov)) {
            if (got == 0) { pipeReset(p); return 0; }
            memcpy(buf, p->rbuf, got);
            return (int) got;
        }
        const DWORD e = GetLastError();
        if (e == ERROR_IO_PENDING) {
            p->reading = true;
        } else {
            pipeReset(p);
            return 0;
        }
    }
    const DWORD w = WaitForSingleObject(p->ov.hEvent, (DWORD) timeoutMs);
    if (w == WAIT_TIMEOUT) return 0;
    if (w != WAIT_OBJECT_0) { pipeReset(p); return 0; }
    DWORD got = 0;
    p->reading = false;
    if (!GetOverlappedResult(p->hPipe, &p->ov, &got, FALSE) || got == 0) {
        pipeReset(p);
        return 0;
    }
    const size_t take = got < cap ? (size_t) got : cap;
    memcpy(buf, p->rbuf, take);
    return (int) take;
}

void rcPipeDrain(RcPipe *p) {
    if (!p || !p->connected) return;
    if (p->reading) {
        if (WaitForSingleObject(p->ov.hEvent, 0) == WAIT_OBJECT_0) {
            DWORD got = 0;
            p->reading = false;
            if (!GetOverlappedResult(p->hPipe, &p->ov, &got, FALSE) || got == 0) { pipeReset(p); return; }
        } else {
            return;
        }
    }
    for (;;) {
        DWORD avail = 0;
        if (!PeekNamedPipe(p->hPipe, NULL, 0, NULL, &avail, NULL)) { pipeReset(p); return; }
        if (avail == 0) return;
        const DWORD want = avail < sizeof p->rbuf ? avail : (DWORD) sizeof p->rbuf;
        DWORD got = 0;
        ResetEvent(p->ov.hEvent);
        if (!ReadFile(p->hPipe, p->rbuf, want, &got, &p->ov)) {
            if (GetLastError() == ERROR_IO_PENDING) {
                WaitForSingleObject(p->ov.hEvent, 50);
                if (!GetOverlappedResult(p->hPipe, &p->ov, &got, FALSE)) { pipeReset(p); return; }
            } else {
                pipeReset(p);
                return;
            }
        }
        if (got == 0) return;
    }
}

void rcPipeDestroy(RcPipe *p) {
    if (!p) return;
    CancelIoEx(p->hPipe, NULL);
    if (p->connecting || p->reading) WaitForSingleObject(p->ov.hEvent, 100);
    if (p->connected) DisconnectNamedPipe(p->hPipe);
    CloseHandle(p->hPipe);
    CloseHandle(p->ov.hEvent);
    free(p);
}

#else

struct RcPipe {
    int fd;
    char path[256];
};

RcPipe *rcPipeCreate(char *pathOut, size_t pathCap) {
    RcPipe *p = calloc(1, sizeof(RcPipe));
    if (!p) return NULL;
    const char *dir = getenv("XDG_RUNTIME_DIR");
    if (!dir || !dir[0]) dir = getenv("TMPDIR");
    if (!dir || !dir[0]) dir = "/tmp";
    // Trim any trailing slash so we don't produce //radioclock-...
    char base[200];
    snprintf(base, sizeof base, "%s", dir);
    size_t bl = strlen(base);
    while (bl > 1 && base[bl - 1] == '/') base[--bl] = 0;
    snprintf(p->path, sizeof p->path, "%s/radioclock-%d.pcm", base, (int) getpid());
    unlink(p->path);
    if (mkfifo(p->path, 0600) != 0) { perror("[audio] mkfifo"); free(p); return NULL; }
    // O_RDWR keeps a writer reference so mpv closing / reopening the FIFO between streams never gives us EOF
    p->fd = open(p->path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (p->fd < 0) { perror("[audio] open fifo"); unlink(p->path); free(p); return NULL; }
#ifdef F_SETPIPE_SZ
    fcntl(p->fd, F_SETPIPE_SZ, 65536);
#endif
    snprintf(pathOut, pathCap, "%s", p->path);
    return p;
}

int rcPipeRead(RcPipe *p, void *buf, size_t cap, int timeoutMs) {
    if (!p || p->fd < 0) return -1;
    struct pollfd pfd = {p->fd, POLLIN, 0};
    const int pr = poll(&pfd, 1, timeoutMs);
    if (pr <= 0) return 0;
    const ssize_t got = read(p->fd, buf, cap);
    if (got < 0) return (errno == EAGAIN || errno == EINTR) ? 0 : -1;
    return (int) got;
}

void rcPipeDrain(RcPipe *p) {
    if (!p || p->fd < 0) return;
    uint8_t tmp[16384];
    while (read(p->fd, tmp, sizeof tmp) > 0) {}
}

void rcPipeDestroy(RcPipe *p) {
    if (!p) return;
    if (p->fd >= 0) close(p->fd);
    if (p->path[0]) unlink(p->path);
    free(p);
}

#endif

// ---- System font discovery ----
#if defined(_WIN32)

static char sWinFontsDir[320];

bool rcFontInit(void) {
    char winDir[260] = "C:\\Windows";
    const UINT L = GetWindowsDirectoryA(winDir, sizeof winDir);
    if (!L || L >= sizeof winDir) snprintf(winDir, sizeof winDir, "C:\\Windows");
    snprintf(sWinFontsDir, sizeof sWinFontsDir, "%s/Fonts", winDir);
    for (char *p = sWinFontsDir; *p; p++) if (*p == '\\') *p = '/';
    return true;
}

void rcFontShutdown(void) {}

const char *rcFontBackendName(void) { return "Windows Fonts"; }

static bool tryWinFont(const char *name, char *pathOut, size_t cap, long *idxOut) {
    char full[420];
    snprintf(full, sizeof full, "%s/%s", sWinFontsDir, name);
    if (!fileExists(full)) return false;
    snprintf(pathOut, cap, "%s", full);
    if (idxOut) *idxOut = -1;   // search TTC subfaces if needed
    return true;
}

bool rcFontFindPrimary(int bold, char *pathOut, size_t cap, long *idxOut) {
    if (idxOut) *idxOut = 0;
    const char *env = getenv(bold ? "RADIOCLOCK_FONT_BOLD" : "RADIOCLOCK_FONT");
    if (env && fileExists(env)) { snprintf(pathOut, cap, "%s", env); return true; }
    static const char *const kReg[]  = {"segoeui.ttf", "arial.ttf", "tahoma.ttf", "calibri.ttf", NULL};
    static const char *const kBold[] = {"segoeuib.ttf", "arialbd.ttf", "tahomabd.ttf", "calibrib.ttf", NULL};
    const char *const *list = bold ? kBold : kReg;
    for (int i = 0; list[i]; i++) if (tryWinFont(list[i], pathOut, cap, idxOut)) return true;
    return false;
}

bool rcFontFindFallback(int bold, uint32_t cp, int pass, char *pathOut, size_t cap, long *idxOut) {
    (void) cp;
    static const char *const kReg[] = {
        "segoeui.ttf", "arial.ttf", "tahoma.ttf",
        "msyh.ttc", "msjh.ttc", "YuGothR.ttc", "meiryo.ttc", "msgothic.ttc",
        "malgun.ttf", "leelawui.ttf", "Nirmala.ttf", "ebrima.ttf",
        "sylfaen.ttf", "himalaya.ttf", "seguisym.ttf", "simsun.ttc", "arialuni.ttf", NULL
    };
    static const char *const kBold[] = {
        "segoeuib.ttf", "arialbd.ttf", "tahomabd.ttf",
        "msyhbd.ttc", "msjhbd.ttc", "YuGothB.ttc", "meiryob.ttc", "msgothic.ttc",
        "malgunbd.ttf", "leelauib.ttf", "NirmalaB.ttf", "ebrimabd.ttf",
        "sylfaen.ttf", "himalaya.ttf", "seguisym.ttf", "simsun.ttc", "arialuni.ttf", NULL
    };
    const char *const *list = bold ? kBold : kReg;
    int seen = 0;
    for (int i = 0; list[i]; i++) {
        char full[420];
        snprintf(full, sizeof full, "%s/%s", sWinFontsDir, list[i]);
        if (!fileExists(full)) continue;
        if (seen == pass) {
            snprintf(pathOut, cap, "%s", full);
            if (idxOut) *idxOut = -1;
            return true;
        }
        seen++;
    }
    return false;
}

#elif defined(__APPLE__)

static CTFontRef sCtBase[2];

static bool ctFontPath(CTFontRef font, char *pathOut, size_t cap) {
    if (!font) return false;
    CFURLRef url = (CFURLRef) CTFontCopyAttribute(font, kCTFontURLAttribute);
    if (!url) return false;
    bool ok = CFURLGetFileSystemRepresentation(url, true, (UInt8 *) pathOut, (CFIndex) cap) != 0;
    CFRelease(url);
    return ok && fileExists(pathOut);
}

bool rcFontInit(void) {
    sCtBase[0] = CTFontCreateWithName(CFSTR("HelveticaNeue"), 24.0, NULL);
    if (!sCtBase[0]) sCtBase[0] = CTFontCreateUIFontForLanguage(kCTFontUIFontSystem, 24.0, NULL);
    sCtBase[1] = CTFontCreateWithName(CFSTR("HelveticaNeue-Bold"), 24.0, NULL);
    if (!sCtBase[1]) sCtBase[1] = CTFontCreateUIFontForLanguage(kCTFontUIFontEmphasizedSystem, 24.0, NULL);
    return sCtBase[0] != NULL;
}

void rcFontShutdown(void) {
    for (int i = 0; i < 2; i++) {
        if (sCtBase[i]) { CFRelease(sCtBase[i]); sCtBase[i] = NULL; }
    }
}

const char *rcFontBackendName(void) { return "CoreText"; }

bool rcFontFindPrimary(int bold, char *pathOut, size_t cap, long *idxOut) {
    if (idxOut) *idxOut = -1;
    const char *env = getenv(bold ? "RADIOCLOCK_FONT_BOLD" : "RADIOCLOCK_FONT");
    if (env && fileExists(env)) { snprintf(pathOut, cap, "%s", env); if (idxOut) *idxOut = 0; return true; }
    static const char *const kReg[] = {
        "/System/Library/Fonts/Supplemental/Arial.ttf",
        "/System/Library/Fonts/HelveticaNeue.ttc",
        "/System/Library/Fonts/Helvetica.ttc",
        "/Library/Fonts/Arial.ttf", NULL
    };
    static const char *const kBold[] = {
        "/System/Library/Fonts/Supplemental/Arial Bold.ttf",
        "/System/Library/Fonts/HelveticaNeue.ttc",
        "/System/Library/Fonts/Helvetica.ttc",
        "/Library/Fonts/Arial Bold.ttf", NULL
    };
    const char *const *list = bold ? kBold : kReg;
    for (int i = 0; list[i]; i++) {
        if (fileExists(list[i])) { snprintf(pathOut, cap, "%s", list[i]); return true; }
    }
    return ctFontPath(sCtBase[bold ? 1 : 0], pathOut, cap);
}

bool rcFontFindFallback(int bold, uint32_t cp, int pass, char *pathOut, size_t cap, long *idxOut) {
    if (pass > 1) return false;
    CTFontRef base = sCtBase[pass == 0 ? (bold ? 1 : 0) : (bold ? 0 : 1)];
    if (!base) return false;
    UniChar u16[2];
    CFIndex len = 0;
    if (cp <= 0xFFFF) {
        u16[0] = (UniChar) cp;
        len = 1;
    } else if (cp <= 0x10FFFF) {
        uint32_t v = cp - 0x10000;
        u16[0] = (UniChar) (0xD800 + (v >> 10));
        u16[1] = (UniChar) (0xDC00 + (v & 0x3FF));
        len = 2;
    } else {
        return false;
    }
    CFStringRef str = CFStringCreateWithCharacters(kCFAllocatorDefault, u16, len);
    if (!str) return false;
    CTFontRef fb = CTFontCreateForString(base, str, CFRangeMake(0, len));
    CFRelease(str);
    if (!fb) return false;
    const bool ok = ctFontPath(fb, pathOut, cap);
    CFRelease(fb);
    if (ok && idxOut) *idxOut = -1;   // let FreeType pick the best matching subface in .ttc collections
    return ok;
}

#else

static FcConfig *sFc;

bool rcFontInit(void) {
    sFc = FcInitLoadConfigAndFonts();
    return sFc != NULL;
}

void rcFontShutdown(void) {
    if (sFc) { FcConfigDestroy(sFc); sFc = NULL; }
}

const char *rcFontBackendName(void) { return "fontconfig"; }

static bool fcMatchFamily(const char *family, int bold, char *out, size_t n, long *idxOut) {
    if (!sFc) return false;
    FcPattern *pat = FcPatternCreate();
    if (!pat) return false;
    FcPatternAddString(pat, FC_FAMILY, (const FcChar8 *) family);
    FcPatternAddInteger(pat, FC_WEIGHT, bold ? FC_WEIGHT_BOLD : FC_WEIGHT_REGULAR);
    FcPatternAddBool(pat, FC_SCALABLE, FcTrue);
    FcConfigSubstitute(sFc, pat, FcMatchPattern);
    FcDefaultSubstitute(pat);
    FcResult res;
    FcPattern *m = FcFontMatch(sFc, pat, &res);
    bool ok = false;
    if (m) {
        FcChar8 *file = NULL;
        int idx = 0;
        if (FcPatternGetString(m, FC_FILE, 0, &file) == FcResultMatch && file && fileExists((const char *) file)) {
            snprintf(out, n, "%s", (const char *) file);
            if (FcPatternGetInteger(m, FC_INDEX, 0, &idx) != FcResultMatch) idx = 0;
            if (idxOut) *idxOut = idx;
            ok = true;
        }
        FcPatternDestroy(m);
    }
    FcPatternDestroy(pat);
    return ok;
}

bool rcFontFindPrimary(int bold, char *pathOut, size_t cap, long *idxOut) {
    if (idxOut) *idxOut = 0;
    const char *env = getenv(bold ? "RADIOCLOCK_FONT_BOLD" : "RADIOCLOCK_FONT");
    if (env && fileExists(env)) { snprintf(pathOut, cap, "%s", env); return true; }
    static const char *const kReg[] = {
        "/usr/share/fonts/truetype/freefont/FreeSans.ttf",
        "/usr/share/fonts/gnu-free/FreeSans.otf",
        "/usr/share/fonts/gnu-free/FreeSans.ttf",
        "/usr/share/fonts/TTF/FreeSans.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/liberation-sans/LiberationSans-Regular.ttf", NULL
    };
    static const char *const kBold[] = {
        "/usr/share/fonts/truetype/freefont/FreeSansBold.ttf",
        "/usr/share/fonts/gnu-free/FreeSansBold.otf",
        "/usr/share/fonts/gnu-free/FreeSansBold.ttf",
        "/usr/share/fonts/TTF/FreeSansBold.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
        "/usr/share/fonts/liberation-sans/LiberationSans-Bold.ttf", NULL
    };
    const char *const *list = bold ? kBold : kReg;
    for (int i = 0; list[i]; i++) {
        if (fileExists(list[i])) { snprintf(pathOut, cap, "%s", list[i]); return true; }
    }
    if (fcMatchFamily("FreeSans", bold, pathOut, cap, idxOut)) return true;
    if (fcMatchFamily("sans-serif", bold, pathOut, cap, idxOut)) return true;
    pathOut[0] = 0;
    return false;
}

bool rcFontFindFallback(int bold, uint32_t cp, int pass, char *pathOut, size_t cap, long *idxOut) {
    if (!sFc || pass < 0 || pass >= 3) return false;
    static const char *const kFams[2] = {"FreeSans", "sans-serif"};
    FcPattern *pat = FcPatternCreate();
    if (!pat) return false;
    FcPatternAddString(pat, FC_FAMILY, (const FcChar8 *) kFams[pass == 0 ? 0 : 1]);
    FcPatternAddInteger(pat, FC_WEIGHT, bold ? FC_WEIGHT_BOLD : FC_WEIGHT_REGULAR);
    if (pass < 2) FcPatternAddBool(pat, FC_SCALABLE, FcTrue);
    FcCharSet *cs = FcCharSetCreate();
    FcCharSetAddChar(cs, cp);
    FcPatternAddCharSet(pat, FC_CHARSET, cs);
    FcCharSetDestroy(cs);
    FcConfigSubstitute(sFc, pat, FcMatchPattern);
    FcDefaultSubstitute(pat);
    FcResult res;
    FcPattern *m = FcFontMatch(sFc, pat, &res);
    bool ok = false;
    if (m) {
        FcChar8 *file = NULL;
        int idx = 0;
        if (FcPatternGetString(m, FC_FILE, 0, &file) == FcResultMatch && file && fileExists((const char *) file)) {
            snprintf(pathOut, cap, "%s", (const char *) file);
            if (FcPatternGetInteger(m, FC_INDEX, 0, &idx) != FcResultMatch) idx = 0;
            if (idxOut) *idxOut = idx;
            ok = true;
        }
        FcPatternDestroy(m);
    }
    FcPatternDestroy(pat);
    return ok;
}

#endif
