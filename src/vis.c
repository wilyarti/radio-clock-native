// Visualiser mode: FFT spectrum analyser (the firmware's SPECTRUM style: 64 log-spaced bands 30 Hz..16 kHz,
// 2048-point FFT, a 68 dB window under a slowly adapting peak, falling peak caps) and an oscilloscope.
// The PCM is what the sound device is playing (audio.c), so the bars line up with what you hear.
#include "rc.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define kFft 2048
static const float kFmin = 30.f, kFmax = 16000.f;

// FFT scratch (exempt)
static float sRe[kFft], sIm[kFft], sWin[kFft], sPcm[kFft];
static bool sInit;

static void fft(float *re, float *im, int n) {
    for (int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) { float t = re[i]; re[i] = re[j]; re[j] = t; t = im[i]; im[i] = im[j]; im[j] = t; }
    }
    for (int len = 2; len <= n; len <<= 1) {
        const float ang = -2.f * (float) M_PI / (float) len;
        const float wr = cosf(ang), wi = sinf(ang);
        for (int i = 0; i < n; i += len) {
            float cr = 1.f, ci = 0.f;
            for (int k = 0; k < len / 2; k++) {
                const int a = i + k, b = i + k + len / 2;
                const float xr = re[b] * cr - im[b] * ci, xi = re[b] * ci + im[b] * cr;
                re[b] = re[a] - xr; im[b] = im[a] - xi;
                re[a] += xr; im[a] += xi;
                const float t = cr * wr - ci * wi;
                ci = cr * wi + ci * wr;
                cr = t;
            }
        }
    }
}

static float bandEdgeHz(int b, float fmax) { return kFmin * powf(fmax / kFmin, (float) b / kVisBands); }

static float sampleRate(void) { return 44100.f; }   // audio.c always resamples to 44.1 kHz

static void analyse(float *bandDb) {
    if (!sInit) {
        for (int i = 0; i < kFft; i++) sWin[i] = 0.5f - 0.5f * cosf(2.f * (float) M_PI * i / (kFft - 1));
        sInit = true;
    }
    audioPcmMono(sPcm, kFft);
    for (int i = 0; i < kFft; i++) { sRe[i] = sPcm[i] * sWin[i]; sIm[i] = 0; }
    fft(sRe, sIm, kFft);
    const float sr = sampleRate(), fmax = fminf(kFmax, sr * 0.45f), binHz = sr / kFft;
    for (int b = 0; b < kVisBands; b++) {
        int lo = (int) (bandEdgeHz(b, fmax) / binHz), hi = (int) (bandEdgeHz(b + 1, fmax) / binHz);
        if (lo < 1) lo = 1;
        if (hi <= lo) hi = lo + 1;
        if (hi > kFft / 2) hi = kFft / 2;
        float p = 0;
        for (int k = lo; k < hi; k++) p = fmaxf(p, sRe[k] * sRe[k] + sIm[k] * sIm[k]);
        bandDb[b] = 10.f * log10f(p / ((float) kFft * kFft * 0.0625f) + 1e-12f);
    }
}

void visUpdate(void) {
    Machine *m = &g_machine;
    const uint32_t now = millis();
    float dt = m->vis.lastMs ? (now - m->vis.lastMs) / 1000.f : 0.033f;
    if (dt > 0.2f) dt = 0.2f;
    m->vis.lastMs = now;
    if (m->vis.style != VIS_SPECTRUM) return;
    float bandDb[kVisBands];
    analyse(bandDb);
    float mx = -120, mn = 20;
    for (int b = 0; b < kVisBands; b++) { mx = fmaxf(mx, bandDb[b]); mn = fminf(mn, bandDb[b]); }
    if (mx > m->vis.specPeak) m->vis.specPeak += (mx - m->vis.specPeak) * fminf(1.f, dt * 8.f);
    else m->vis.specPeak -= 8.f * dt;
    const float kRange = 68.f;
    if (mn < m->vis.specFloor) m->vis.specFloor += (mn - m->vis.specFloor) * fminf(1.f, dt * 3.f);
    else m->vis.specFloor += (mn - m->vis.specFloor) * fminf(1.f, dt * 0.6f);
    if (m->vis.specFloor > m->vis.specPeak - kRange) m->vis.specFloor = m->vis.specPeak - kRange;
    if (m->vis.specPeak < -72.f) m->vis.specPeak = -72.f;
    const float lo = m->vis.specFloor, hi = m->vis.specPeak + 2.f, span = fmaxf(kRange, hi - lo);
    for (int b = 0; b < kVisBands; b++) {
        float v = (bandDb[b] - lo) / span;
        v = v < 0 ? 0 : (v > 1 ? 1 : v);
        if (v > m->vis.level[b]) m->vis.level[b] = v;
        else m->vis.level[b] = fmaxf(v, m->vis.level[b] - 1.25f * dt);
        if (m->vis.level[b] >= m->vis.peak[b]) {
            m->vis.peak[b] = m->vis.level[b];
            m->vis.peakVel[b] = 0;
            m->vis.peakHoldUntil[b] = now + 350;
        } else if ((int32_t) (now - m->vis.peakHoldUntil[b]) > 0) {
            m->vis.peakVel[b] += 1.4f * dt;
            m->vis.peak[b] = fmaxf(m->vis.level[b], m->vis.peak[b] - m->vis.peakVel[b] * dt);
        }
        const float a = 1.f - expf(-dt / 0.045f);
        m->vis.smooth[b] += (m->vis.level[b] - m->vis.smooth[b]) * a;
        m->vis.peakSmooth[b] += (m->vis.peak[b] - m->vis.peakSmooth[b]) * a;
    }
}

static Color ampColour(float t) {
    t = t < 0 ? 0 : (t > 1 ? 1 : t);
    return rainbowColor((int) lroundf(63.f * (1.f - t)));
}

static void outlined(int f, const char *s, int x, int base, Color c) {
    const Color k = RGB(0, 0, 0);
    txt(f, s, x - 1, base, k, A_LEFT);
    txt(f, s, x + 1, base, k, A_LEFT);
    txt(f, s, x, base - 1, k, A_LEFT);
    txt(f, s, x, base + 1, k, A_LEFT);
    txt(f, s, x, base, c, A_LEFT);
}

static void timeCorner(void) {
    const time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    char hh[4], mm[4], date[32];
    snprintf(hh, sizeof hh, "%02d", tm.tm_hour);
    snprintf(mm, sizeof mm, "%02d", tm.tm_min);
    strftime(date, sizeof date, "%a %d %b", &tm);
    int x = 14;
    outlined(F_B9, hh, x, 26, rainbowColor((tm.tm_hour % 12) * 159 / 12));
    x += textWidth(F_B9, hh);
    outlined(F_B9, ":", x, 26, RGB(255, 255, 255));
    x += textWidth(F_B9, ":");
    outlined(F_B9, mm, x, 26, rainbowColor(tm.tm_min * 159 / 60));
    x += textWidth(F_B9, mm) + 10;
    outlined(F_S9, date, x, 26, C_DIM);
}

static void drawSpectrum(void) {
    const Machine *m = &g_machine;
    // geometry of the firmware: bars rendered at 200x120 and scaled 4x
    const int x0 = 4, pitch = 3, bw = 2, top = 13, bottom = 100, maxH = bottom - top - 2;
    fillRect(x0 * 4, bottom * 4, (kVisBands * pitch - (pitch - bw)) * 4, 4, C_DIM);
    for (int b = 0; b < kVisBands; b++) {
        const int x = (x0 + b * pitch) * 4;
        const int hNew = (int) (m->vis.smooth[b] * maxH);
        for (int h = 1; h <= hNew; h++) fillRect(x, (bottom - h) * 4, bw * 4, 4, ampColour((float) h / maxH));
        if (m->vis.peakSmooth[b] > 0.01f) {
            int cy = bottom - (int) (m->vis.peakSmooth[b] * maxH) - 2;
            if (cy < 0) cy = 0;
            if (cy >= bottom) cy = bottom - 1;
            fillRect(x, cy * 4, bw * 4, 4, ampColour(m->vis.peakSmooth[b]));
        }
    }
    static const struct { float hz; const char *lab; } marks[] = {
        {30, "30"}, {60, "60"}, {125, "125"}, {250, "250"}, {500, "500"},
        {1000, "1k"}, {2000, "2k"}, {4000, "4k"}, {8000, "8k"}, {16000, "16k"}};
    const float fmax = fminf(kFmax, sampleRate() * 0.45f);
    int lastB = -99;
    for (size_t i = 0; i < sizeof marks / sizeof marks[0]; i++) {
        if (marks[i].hz < kFmin * 0.8f || marks[i].hz > fmax * 1.05f) continue;
        int best = 0;
        float bestD = 1e9f;
        for (int b = 0; b < kVisBands; b++) {
            const float fc = sqrtf(bandEdgeHz(b, fmax) * bandEdgeHz(b + 1, fmax));
            const float d = fabsf(logf(fc / marks[i].hz));
            if (d < bestD) { bestD = d; best = b; }
        }
        if (best - lastB < 3) continue;
        lastB = best;
        const int x = (x0 + best * pitch + bw / 2) * 4;
        vline(x, bottom * 4 + 1, 5, C_DIM);
        outlined(F_S9, marks[i].lab, x - textWidth(F_S9, marks[i].lab) / 2, bottom * 4 + 22, C_DIM);
    }
    outlined(F_S9, "2048-pt FFT  float", 16, 42, C_DIM);
}

static void drawScope(void) {
    static float pcm[2048];   // scratch
    audioPcmMono(pcm, 2048);
    int start = 0;
    for (int i = 1; i < 2048 - 800; i++) if (pcm[i - 1] < 0 && pcm[i] >= 0) { start = i; break; }
    const int top = 44, bottom = 464, mid = (top + bottom) / 2, amp = (bottom - top) / 2;
    hline(0, mid, W, C_SEG_OFF);
    float px = 0, py = mid - pcm[start] * amp;
    for (int i = 1; i < 800; i++) {
        float v = pcm[start + i];
        v = v < -1 ? -1 : (v > 1 ? 1 : v);
        const float qy = mid - v * amp;
        thickLine(px, py, (float) i, qy, 2.f, ampColour(fabsf(v) * 1.5f));
        px = (float) i;
        py = qy;
    }
    outlined(F_S9, "SCOPE", 16, 42, C_DIM);
}

void visRender(int top) {
    (void) top;
    fillRect(0, 0, W, H, C_BG);
    if (g_machine.vis.style == VIS_SCOPE) drawScope();
    else drawSpectrum();
    timeCorner();
    if (!g_machine.audio.sound) {
        const char *why = g_machine.audio.playing ? "waiting for sound..." : "nothing playing: pick a station";
        txt(F_S12, why, W / 2, 200, C_DIM, A_CENTER);
    }
}
