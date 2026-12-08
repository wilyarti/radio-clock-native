// Minimal OS abstraction (Linux, macOS, Windows).
// Keeps <windows.h>, CoreText, and Fontconfig isolated from raylib / UI translation units.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

// Case-insensitive substring search (portable replacement for GNU strcasestr).
const char *rcStrcasestr(const char *hay, const char *needle);

// Time & sleep
uint64_t rcNowMonotonicNs(void);
double   rcUnixTimeSec(void);
void     rcSleepMs(int ms);
void     rcSleepUntilNs(uint64_t targetNs);
void     rcLocalTime(time_t t, struct tm *out);
void     rcUtcTime(time_t t, struct tm *out);
long     rcUtcOffsetSec(void);

// Process & filesystem
double   rcCpuSeconds(void);
void     rcExeDir(char *out, size_t n);
void     rcRealPath(const char *in, char *out, size_t n);
void     rcHostName(char *out, size_t n);
void     rcDefaultConfigDir(char *out, size_t n);
void     rcMkdirs(const char *path);
bool     rcReplaceFile(const char *tmpPath, const char *dstPath);
void     rcRandomBytes(uint8_t *dst, size_t n);

// PCM pipe between mpv (ao=pcm) and our reader thread (FIFO on POSIX, Named Pipe on Windows)
typedef struct RcPipe RcPipe;
RcPipe  *rcPipeCreate(char *pathOut, size_t pathCap);
int      rcPipeRead(RcPipe *p, void *buf, size_t cap, int timeoutMs);   // >0 bytes, 0 timeout, -1 error
void     rcPipeDrain(RcPipe *p);
void     rcPipeDestroy(RcPipe *p);

// System font discovery (Fontconfig on Linux, CoreText on macOS, Windows Fonts on Windows)
bool        rcFontInit(void);
void        rcFontShutdown(void);
const char *rcFontBackendName(void);
bool        rcFontFindPrimary(int bold, char *pathOut, size_t cap, long *idxOut);
bool        rcFontFindFallback(int bold, uint32_t cp, int pass, char *pathOut, size_t cap, long *idxOut);
