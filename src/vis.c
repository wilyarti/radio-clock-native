// Visualiser mode, ported from src/visualiser.cpp: SPECTRUM (64 log-spaced bands 30 Hz..16 kHz from a 2048-point
// FFT, a 68 dB window under a slowly adapting peak, falling peak caps) and RING (96 radial spokes of round discs
// around a bass-pulsed circle, the shared 54 dB auto-gain level path with a +3 dB/octave treble tilt, four
// clock-face palettes cross-fading every 24 s).
// The PCM is what the sound device is playing (audio.c), so the bars line up with what you hear.
#include "rc.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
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

// firmware analyse(): Hann window, FFT, band = max bin magnitude (bands narrower than a bin interpolate at the
// centre frequency), 20*log10 with full-scale sine = 0 dB; RING adds +3 dB/octave above 1 kHz (trebleTilt).
static void analyse(float *bandDb, bool trebleTilt) {
    if (!sInit) {
        for (int i = 0; i < kFft; i++) sWin[i] = 0.5f - 0.5f * cosf(2.f * (float) M_PI * i / (kFft - 1));
        sInit = true;
    }
    audioPcmMono(sPcm, kFft);
    for (int i = 0; i < kFft; i++) { sRe[i] = sPcm[i] * sWin[i]; sIm[i] = 0; }
    fft(sRe, sIm, kFft);
    const float sr = sampleRate(), fmax = fminf(kFmax, sr * 0.45f), binHz = sr / kFft, norm = 4.f / kFft;
    for (int b = 0; b < kVisBands; b++) {
        const float f0 = bandEdgeHz(b, fmax), f1 = bandEdgeHz(b + 1, fmax), fc = sqrtf(f0 * f1);
        int k0 = (int) ceilf(f0 / binHz), k1 = (int) floorf(f1 / binHz);
        if (k1 >= kFft / 2) k1 = kFft / 2 - 1;
        float m = 0;
        if (k1 < k0) {
            const float kf = fc / binHz;
            int k = (int) kf;
            const float fr = kf - k;
            if (k > kFft / 2 - 2) k = kFft / 2 - 2;
            const float m0 = sqrtf(sRe[k] * sRe[k] + sIm[k] * sIm[k]), m1 = sqrtf(sRe[k + 1] * sRe[k + 1] + sIm[k + 1] * sIm[k + 1]);
            m = (m0 * (1 - fr) + m1 * fr) * norm;
        } else
            for (int k = k0; k <= k1; k++) m = fmaxf(m, sqrtf(sRe[k] * sRe[k] + sIm[k] * sIm[k]) * norm);
        bandDb[b] = 20.f * log10f(m + 1e-7f) + (trebleTilt ? 3.f * log2f(fc / 1000.f) : 0.f);
    }
}

// level -> peak cap behaviour shared by both styles (firmware updateLevels / updateSpectrumLevels tail)
static void levelsFromNorm(const float *norm01, uint32_t now, float dt) {
    Machine *m = &g_machine;
    const float a = 1.f - expf(-dt / 0.045f);
    for (int b = 0; b < kVisBands; b++) {
        const float v = norm01[b] < 0 ? 0 : (norm01[b] > 1 ? 1 : norm01[b]);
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
        m->vis.smooth[b] += (m->vis.level[b] - m->vis.smooth[b]) * a;
        m->vis.peakSmooth[b] += (m->vis.peak[b] - m->vis.peakSmooth[b]) * a;
    }
}

// ---- RING palettes (firmware ringRamp / ringColour / ringPalTick) ----
#define kRingPalCount 4
static const char *const kRingPalNames[kRingPalCount] = {"green-red", "red-green", "blue-red", "rainbow"};

static Color ringRamp(float t, int pal) {
    t = t < 0 ? 0 : (t > 1 ? 1 : t);
    switch (pal) {
        case 0: return rainbowColor((int) lroundf(63.f * (1.f - t)));
        case 1: return rainbowColor((int) lroundf(63.f * t));
        case 2: return rainbowColor((int) lroundf(127.f * (1.f - t)));
        default: return rainbowColor((int) lroundf(191.f * t));
    }
}

static Color ringColour(float t) {
    const Machine *m = &g_machine;
    const Color a = ringRamp(t, m->vis.ringPal);
    if (m->vis.ringPalFade <= 0.001f) return a;
    return mixc(a, ringRamp(t, m->vis.ringPalTo), (int) (m->vis.ringPalFade * 256.f));
}

static void ringPalAdvance(void) {
    Machine *m = &g_machine;
    m->vis.ringPal = m->vis.ringPalTo;
    m->vis.ringPalTo = (m->vis.ringPalTo + 1) % kRingPalCount;
    m->vis.ringPalFade = 0;
    m->vis.ringPalAt = millis();
}

static void ringPalTick(float dt) {
    Machine *m = &g_machine;
    if (m->vis.ringPalLock) { m->vis.ringPalFade = 0; return; }
    const uint32_t now = millis();
    if (!m->vis.ringPalAt) m->vis.ringPalAt = now;
    if (m->vis.ringPalFade > 0) {
        m->vis.ringPalFade += dt / 2.0f;   // 2 s crossfade
        if (m->vis.ringPalFade >= 1.f) ringPalAdvance();
        return;
    }
    if (now - m->vis.ringPalAt >= 24000u) m->vis.ringPalFade = 0.0001f;   // hold 24 s
}

const char *visRingPalText(char *out, size_t n) {
    const Machine *m = &g_machine;
    int o = snprintf(out, n, "RING palette: %s", kRingPalNames[m->vis.ringPal % kRingPalCount]);
    if (m->vis.ringPalFade > 0.001f && !m->vis.ringPalLock)
        o += snprintf(out + o, n - (size_t) o, " -> %s", kRingPalNames[m->vis.ringPalTo % kRingPalCount]);
    o += snprintf(out + o, n - (size_t) o, "%s  (", m->vis.ringPalLock ? " (locked)" : " (auto, every 24 s)");
    for (int i = 0; i < kRingPalCount && o < (int) n; i++)
        o += snprintf(out + o, n - (size_t) o, "%s%d=%s", i ? " " : "", i, kRingPalNames[i]);
    if (o < (int) n) snprintf(out + o, n - (size_t) o, ")");
    return out;
}

void visRingPalCommand(const char *arg) {   // no arg: step; lock; auto; 0-3: pick and lock
    Machine *m = &g_machine;
    while (arg && *arg == ' ') arg++;
    if (arg && !strcmp(arg, "lock")) { m->vis.ringPalLock = true; m->vis.ringPalFade = 0; }
    else if (arg && !strcmp(arg, "auto")) { m->vis.ringPalLock = false; m->vis.ringPalAt = millis(); }
    else if (arg && *arg >= '0' && *arg <= '9') {
        int k = atoi(arg);
        k = k < 0 ? 0 : (k >= kRingPalCount ? kRingPalCount - 1 : k);
        m->vis.ringPal = k;
        m->vis.ringPalTo = (k + 1) % kRingPalCount;
        m->vis.ringPalFade = 0;
        m->vis.ringPalAt = millis();
        m->vis.ringPalLock = true;
    } else {
        m->vis.ringPalTo = (m->vis.ringPal + 1) % kRingPalCount;
        ringPalAdvance();
    }
    requestRedraw();
}

void visUpdate(void) {
    Machine *m = &g_machine;
    const uint32_t now = millis();
    float dt = m->vis.lastMs ? (now - m->vis.lastMs) / 1000.f : 0.033f;
    if (dt > 0.25f) dt = 0.25f;
    m->vis.lastMs = now;
    float bandDb[kVisBands], norm[kVisBands];
    if (m->vis.style == VIS_RING) {
        ringPalTick(dt);
        analyse(bandDb, true);
        // firmware updateLevels: follow the loudest band up quickly, sink 4 dB/s, 54 dB window below it
        float mx = -120;
        for (int b = 0; b < kVisBands; b++) mx = fmaxf(mx, bandDb[b]);
        if (mx > m->vis.ref) m->vis.ref += (mx - m->vis.ref) * 0.5f;
        else m->vis.ref -= 4.f * dt;
        if (m->vis.ref < -36.f) m->vis.ref = -36.f;
        const float lo = m->vis.ref - 54.f;
        for (int b = 0; b < kVisBands; b++) norm[b] = (bandDb[b] - lo) / (m->vis.ref + 2.f - lo);
        levelsFromNorm(norm, now, dt);
        float bass = 0;
        for (int b = 0; b < 8; b++) bass += m->vis.level[b];
        bass *= 0.125f;
        bass = bass < 0 ? 0 : (bass > 1 ? 1 : bass);
        m->vis.ringBass += (bass - m->vis.ringBass) * fminf(1.f, dt * 8.f);
        return;
    }
    analyse(bandDb, false);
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
    for (int b = 0; b < kVisBands; b++) norm[b] = (bandDb[b] - lo) / span;
    levelsFromNorm(norm, now, dt);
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

// RING (firmware ringRender): 96 spokes around (400, 240); each is an inner disc on the bass-pulsed circle, up to
// 8 lit discs outward (the largest radius that leaves a 2 px gap to the neighbours, max 5) and a peak disc 4 px past
// the tip. Discs are filled with the firmware's pixel-centre span table, so they are the same round balls.
#define kDiscRMax 8
static int8_t sDiscSpan[kDiscRMax + 1][kDiscRMax + 1];   // scratch table

static void fillDisc(int cx, int cy, int r, Color col) {
    if (r < 0) return;
    if (r > kDiscRMax) r = kDiscRMax;
    for (int dy = -r; dy <= r; dy++) {
        const int span = sDiscSpan[r][dy < 0 ? -dy : dy];
        fillRect(cx - span, cy + dy, 2 * span + 1, 1, col);
    }
}

static void drawRing(void) {
    static bool ready;
    if (!ready) {
        for (int r = 0; r <= kDiscRMax; r++) {
            const int lim = r * r + r;   // dx^2+dy^2 <= (r+0.5)^2
            for (int dy = 0; dy <= r; dy++) {
                int span = 0;
                while (span * span + dy * dy <= lim) span++;
                sDiscSpan[r][dy] = (int8_t) (span - 1);
            }
        }
        ready = true;
    }
    const Machine *m = &g_machine;
    const int cx = W / 2, cy = H / 2;
    const int nBar = 96, nUnique = nBar / 2, nDots = 8, dotRMax = 5, innerR = 2, peakR = 3, peakPad = 4, dotGap = 2;
    const float r0 = 120.f * (1.f + 0.10f * m->vis.ringBass), rSpan = 96.f;
    const float dth = 2.f * (float) M_PI / (float) nBar;
    for (int i = 0; i < nBar; i++) {
        const int u = i < nUnique ? i : nBar - 1 - i;   // mirrored: bass at the bottom, treble at the top
        const float fb = u * (kVisBands - 1) / (float) (nUnique - 1);
        int b0 = (int) fb;
        b0 = b0 < 0 ? 0 : (b0 >= kVisBands ? kVisBands - 1 : b0);
        const int b1 = b0 + 1 < kVisBands ? b0 + 1 : b0;
        const float fr = fb - b0;
        const float lv = m->vis.smooth[b0] * (1.f - fr) + m->vis.smooth[b1] * fr;
        const float pk = m->vis.peakSmooth[b0] * (1.f - fr) + m->vis.peakSmooth[b1] * fr;
        const float th = (i + 0.5f) * dth, s = sinf(th), c = cosf(th);
        fillDisc((int) lroundf(cx + r0 * s), (int) lroundf(cy + r0 * c), innerR, ringColour(fmaxf(0.12f, lv * 0.40f)));
        const int lit = (int) lroundf(lv * nDots);
        for (int d = 1; d <= lit; d++) {
            const float r = r0 + (d / (float) nDots) * rSpan;
            const float pitch = 2.f * (float) M_PI * r / (float) nBar;
            int rd = (int) floorf((pitch - (float) dotGap) * 0.5f);
            rd = rd < 2 ? 2 : (rd > dotRMax ? dotRMax : rd);
            fillDisc((int) lroundf(cx + r * s), (int) lroundf(cy + r * c), rd, ringColour((float) d / (float) nDots));
        }
        if (pk > 0.05f) {
            const float r = r0 + pk * rSpan + (float) peakPad;
            fillDisc((int) lroundf(cx + r * s), (int) lroundf(cy + r * c), peakR, ringColour(pk));
        }
    }
}

void visRender(int top) {
    (void) top;
    fillRect(0, 0, W, H, C_BG);
    if (g_machine.vis.style == VIS_RING) drawRing();
    else drawSpectrum();
    timeCorner();
    if (!g_machine.audio.sound) {
        const char *why = g_machine.audio.playing ? "waiting for sound..." : "nothing playing: pick a station";
        txt(F_S12, why, W / 2, 200, C_DIM, A_CENTER);
    }
}
