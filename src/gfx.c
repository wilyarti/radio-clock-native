// Drawing helpers on the logical 800x480 canvas: fonts, text, rounded shapes, the panel icons and the
// seven-segment digits. Everything is drawn inside a Camera2D whose zoom is the window scale, so the
// coordinates below are exactly the firmware's (src/ui_p4.cpp, src/ui_p4_home.inl).
#include "rc.h"
#include "rlgl.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

// ---- fonts (library handles: exempt from g_machine) ----
typedef struct {
    Font font;
    float size;       // logical pixel size passed to DrawTextEx
    float ascent;     // logical px from the top of the line box to the baseline
    bool loaded;
} UiFont;
static UiFont sFont[F_COUNT];
static char sFontInfo[600];
static float sGfxScale = 1.f;   // device px per logical px (integer in practice, see main.c layout)

// Target cap heights (height of 'H') of the Adafruit GFX fonts the firmware uses, in pixels.
static const struct { int bold; float cap; } kFontSpec[F_COUNT] = {
    {0, 13.f},   // F_S9    FreeSans9pt7b
    {0, 17.f},   // F_S12   FreeSans12pt7b
    {1, 13.f},   // F_B9    FreeSansBold9pt7b
    {1, 17.f},   // F_B12   FreeSansBold12pt7b
    {1, 25.f},   // F_B18   FreeSansBold18pt7b
    {1, 34.f},   // F_B24   FreeSansBold24pt7b
    {1, 68.f},   // F_B48   FreeSansBold24pt7b at text size 2
    {0, 7.f},    // F_TINY  the 6x8 GLCD font (country badge, style label)
};

static bool fileExists(const char *p) {
    FILE *f = fopen(p, "rb");
    if (!f) return false;
    fclose(f);
    return true;
}

static bool fcMatch(const char *pattern, char *out, size_t n) {
    char cmd[160];
    snprintf(cmd, sizeof cmd, "fc-match -f '%%{file}' '%s' 2>/dev/null", pattern);
    FILE *p = popen(cmd, "r");
    if (!p) return false;
    size_t got = fread(out, 1, n - 1, p);
    pclose(p);
    out[got] = 0;
    return got > 0 && fileExists(out);
}

static void findFont(int bold, char *out, size_t n) {
    const char *env = getenv(bold ? "RADIOCLOCK_FONT_BOLD" : "RADIOCLOCK_FONT");
    if (env && fileExists(env)) { snprintf(out, n, "%s", env); return; }
    static const char *const kReg[] = {
        "/usr/share/fonts/truetype/freefont/FreeSans.ttf",      // Debian / Ubuntu fonts-freefont-ttf
        "/usr/share/fonts/gnu-free/FreeSans.otf",               // Fedora gnu-free-sans-fonts
        "/usr/share/fonts/gnu-free/FreeSans.ttf",
        "/usr/share/fonts/TTF/FreeSans.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/liberation-sans/LiberationSans-Regular.ttf", NULL};
    static const char *const kBold[] = {
        "/usr/share/fonts/truetype/freefont/FreeSansBold.ttf",
        "/usr/share/fonts/gnu-free/FreeSansBold.otf",
        "/usr/share/fonts/gnu-free/FreeSansBold.ttf",
        "/usr/share/fonts/TTF/FreeSansBold.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
        "/usr/share/fonts/liberation-sans/LiberationSans-Bold.ttf", NULL};
    const char *const *list = bold ? kBold : kReg;
    for (int i = 0; list[i]; i++) if (fileExists(list[i])) { snprintf(out, n, "%s", list[i]); return; }
    if (fcMatch(bold ? "FreeSans:bold" : "FreeSans", out, n)) return;
    out[0] = 0;
}

static int *codepointList(int *count) {
    static int cps[95 + 224 + 96 + 112 + 8];
    int n = 0;
    for (int c = 32; c <= 126; c++) cps[n++] = c;      // printable ASCII first (no controls, no DEL)
    for (int c = 160; c <= 383; c++) cps[n++] = c;     // Latin-1 + Latin Extended-A
    for (int c = 1024; c <= 1119; c++) cps[n++] = c;   // Cyrillic
    for (int c = 0x2000; c <= 0x206F; c++) cps[n++] = c;   // General Punctuation (dashes, quotes, bullet, ellipsis)
    static const int extra[] = {0x20AC, 0x2122, 0x2190, 0x2192, 0x25B6, 0x2665, 0x266A, 0x266B};   // euro, tm, arrows, play, heart, notes
    for (size_t k = 0; k < sizeof extra / sizeof extra[0]; k++) cps[n++] = extra[k];
    *count = n;
    return cps;
}

void gfxUnloadFonts(void) {
    for (int i = 0; i < F_COUNT; i++) {
        if (sFont[i].loaded) UnloadFont(sFont[i].font);
        sFont[i].loaded = false;
    }
}

void gfxLoadFonts(float scale) {
    gfxUnloadFonts();
    sGfxScale = scale;
    char reg[400], bold[400];
    findFont(0, reg, sizeof reg);
    findFont(1, bold, sizeof bold);
    snprintf(sFontInfo, sizeof sFontInfo, "%s | %s", reg[0] ? reg : "raylib default", bold[0] ? bold : "raylib default");
    int ncp = 0;
    int *cps = codepointList(&ncp);
    for (int i = 0; i < F_COUNT; i++) {
        const char *path = kFontSpec[i].bold ? bold : reg;
        UiFont *u = &sFont[i];
        if (!path[0]) {
            u->font = GetFontDefault();
            u->size = kFontSpec[i].cap * 10.f / 7.f;
            u->ascent = u->size * 0.8f;
            u->loaded = false;
            continue;
        }
        // Measure the cap height at a probe size, then load at the size that gives the firmware's cap height.
        int H_cp = 'H';
        // (glyph bitmap only: a one-glyph LoadFontEx atlas overflows in raylib 5.5's GenImageFontAtlas)
        float capPer100 = 72.f;
        int fsz = 0;
        unsigned char *fd = LoadFileData(path, &fsz);
        if (fd) {
            GlyphInfo *gi1 = LoadFontData(fd, fsz, 100, &H_cp, 1, FONT_DEFAULT);
            if (gi1) {
                if (gi1[0].image.height > 20) capPer100 = (float) gi1[0].image.height;
                UnloadFontData(gi1, 1);
            }
            UnloadFileData(fd);
        }
        const float logical = kFontSpec[i].cap * 100.f / capPer100;
        int px = (int) lroundf(logical * scale);
        if (px < 6) px = 6;
        // (F_B48 only ever shows digits, but gets the ASCII range: raylib's atlas size estimate is too small for
        //  a dozen huge glyphs and "Failed to package character" drops some of them)
        u->font = LoadFontEx(path, px, cps, i == F_B48 ? 95 : ncp);
        if (u->font.glyphCount <= 0) { u->font = GetFontDefault(); u->loaded = false; }
        else {
            u->loaded = true;
            // glyph texels map 1:1 to device pixels (size = px/scale, zoom = scale, origins snapped), so POINT
            // sampling copies the rasterised glyph exactly (RADIOCLOCK_FONT_FILTER=bilinear for comparison)
            const char *ff = getenv("RADIOCLOCK_FONT_FILTER");
            SetTextureFilter(u->font.texture, ff && !strcmp(ff, "bilinear") ? TEXTURE_FILTER_BILINEAR : TEXTURE_FILTER_POINT);
        }
        u->size = (float) px / scale;
        // baseline: 'H' sits on it; offsetY + glyph height is the baseline in font pixels
        int gi = GetGlyphIndex(u->font, 'H');
        float base = (float) (u->font.glyphs[gi].offsetY + u->font.recs[gi].height);
        if (i == F_B48) {
            gi = GetGlyphIndex(u->font, '0');
            base = (float) (u->font.glyphs[gi].offsetY + u->font.recs[gi].height);
        }
        u->ascent = base * (u->size / (float) u->font.baseSize);
    }
}

const char *gfxFontInfo(void) { return sFontInfo; }

int textWidth(int f, const char *s) {
    if (!s || !s[0]) return 0;
    UiFont *u = &sFont[f];
    return (int) ceilf(MeasureTextEx(u->font, s, u->size, 0).x);
}

void txt(int f, const char *s, int x, int baseline, Color c, int align) {
    if (!s || !s[0]) return;
    UiFont *u = &sFont[f];
    int w = textWidth(f, s);
    if (align == A_CENTER) x -= w / 2;
    else if (align == A_RIGHT) x -= w;
    // snap the glyph origin to a whole device pixel, so every glyph quad lands on the pixel grid
    const float ox = roundf((float) x * sGfxScale) / sGfxScale;
    const float oy = roundf(((float) baseline - u->ascent) * sGfxScale) / sGfxScale;
    DrawTextEx(u->font, s, (Vector2){ox, oy}, u->size, 0, c);
}

// UTF-8 aware truncation with "..." so it fits maxW.
void fitText(int f, const char *s, int maxW, char *out, size_t n) {
    snprintf(out, n, "%s", s ? s : "");
    if (textWidth(f, out) <= maxW) return;
    size_t L = strlen(out);
    char tmp[512];
    while (L > 1) {
        L--;
        while (L > 0 && ((unsigned char) out[L] & 0xC0) == 0x80) L--;   // back to a code point start
        snprintf(tmp, sizeof tmp, "%.*s...", (int) L, out);
        if (textWidth(f, tmp) <= maxW) break;
    }
    snprintf(out, n, "%.*s...", (int) L, s);
}

void txtFit(int f, const char *s, int x, int baseline, Color c, int maxW) {
    char b[512];
    fitText(f, s, maxW, b, sizeof b);
    txt(f, b, x, baseline, c, A_LEFT);
}

void wrap2(int f, const char *s, int maxW, char *l1, char *l2, size_t n) {
    snprintf(l1, n, "%s", s);
    l2[0] = 0;
    if (textWidth(f, s) <= maxW) return;
    int len = (int) strlen(s), cut = len;
    char tmp[512];
    while (cut > 1) {
        snprintf(tmp, sizeof tmp, "%.*s", cut, s);
        if (textWidth(f, tmp) <= maxW) break;
        cut--;
    }
    int sp = cut;
    while (sp > 0 && s[sp] != ' ') sp--;
    if (sp > cut / 2) cut = sp;
    snprintf(l1, n, "%.*s", cut, s);
    const char *rest = s + cut;
    while (*rest == ' ') rest++;
    fitText(f, rest, maxW, l2, n);
}

// Segments separated by '|' are drawn with a centred dot (the web's " · "), clipped to maxW.
void txtDots(int f, const char *s, int x, int baseline, Color col, int maxW) {
    char seg[160];
    int used = 0;
    bool first = true;
    while (s && *s) {
        const char *bar = strchr(s, '|');
        size_t n = bar ? (size_t) (bar - s) : strlen(s);
        if (n >= sizeof seg) n = sizeof seg - 1;
        memcpy(seg, s, n);
        seg[n] = 0;
        s = bar ? bar + 1 : NULL;
        if (!seg[0]) continue;
        if (!first) {
            if (used + 14 > maxW) break;
            fillCircle((float) (x + used + 6), (float) (baseline - 5), 1.2f, col);
            used += 13;
        }
        const int w = textWidth(f, seg);
        if (used + w > maxW) {
            txtFit(f, seg, x + used, baseline, col, maxW - used);
            break;
        }
        txt(f, seg, x + used, baseline, col, A_LEFT);
        used += w;
        first = false;
    }
}

// ---- shapes ----
void fillRect(int x, int y, int w, int h, Color c) { DrawRectangle(x, y, w, h, c); }
void hline(int x, int y, int w, Color c) { DrawRectangle(x, y, w, 1, c); }
void vline(int x, int y, int h, Color c) { DrawRectangle(x, y, 1, h, c); }
void line(float x0, float y0, float x1, float y1, Color c) {
    DrawLineEx((Vector2){x0 + 0.5f, y0 + 0.5f}, (Vector2){x1 + 0.5f, y1 + 0.5f}, 1.0f, c);
}
void thickLine(float x0, float y0, float x1, float y1, float w, Color c) {
    DrawLineEx((Vector2){x0 + 0.5f, y0 + 0.5f}, (Vector2){x1 + 0.5f, y1 + 0.5f}, w, c);
}

static float roundness(int w, int h, int r) {
    int m = w < h ? w : h;
    if (m <= 0) return 0;
    float k = 2.f * (float) r / (float) m;
    return k > 1.f ? 1.f : k;
}

void fillRound(int x, int y, int w, int h, int r, Color c) {
    DrawRectangleRounded((Rectangle){(float) x, (float) y, (float) w, (float) h}, roundness(w, h, r), 10, c);
}

void strokeRound(int x, int y, int w, int h, int r, Color c) {
    Rectangle rc = {(float) x + 0.5f, (float) y + 0.5f, (float) w - 1.f, (float) h - 1.f};
#if (RAYLIB_VERSION_MAJOR > 5) || (RAYLIB_VERSION_MAJOR == 5 && RAYLIB_VERSION_MINOR >= 5)
    DrawRectangleRoundedLinesEx(rc, roundness(w, h, r), 10, 1.0f, c);
#else
    DrawRectangleRoundedLines(rc, roundness(w, h, r), 10, 1.0f, c);
#endif
}

void fillCircle(float cx, float cy, float r, Color c) { DrawCircleV((Vector2){cx + 0.5f, cy + 0.5f}, r + 0.5f, c); }
void strokeCircle(float cx, float cy, float r, Color c) { DrawRing((Vector2){cx + 0.5f, cy + 0.5f}, r - 0.5f, r + 0.5f, 0, 360, 48, c); }
void ring(float cx, float cy, float r, float w, Color c) { DrawRing((Vector2){cx + 0.5f, cy + 0.5f}, r - w + 0.5f, r + 0.5f, 0, 360, 48, c); }
void fillTri(float x0, float y0, float x1, float y1, float x2, float y2, Color c) {
    // rlgl back-face culling is off (main.c), so vertex order does not matter
    DrawTriangle((Vector2){x0, y0}, (Vector2){x1, y1}, (Vector2){x2, y2}, c);
}

Color mixc(Color a, Color b, int t) {
    return (Color){(unsigned char) (a.r + ((b.r - a.r) * t >> 8)), (unsigned char) (a.g + ((b.g - a.g) * t >> 8)),
                   (unsigned char) (a.b + ((b.b - a.b) * t >> 8)), 255};
}

// graphing_functions.cpp rainbowColor: 0 red -> 63 green -> 127 blue (5/6-bit ramps, same sectors)
Color rainbowColor(int spectrum) {
    spectrum = ((spectrum % 192) + 192) % 192;
    int r = 0, g = 0, b = 0;
    const int sector = spectrum >> 5, amp = spectrum & 0x1F;
    switch (sector) {
        case 0: r = 31; g = amp; b = 0; break;
        case 1: r = 31 - amp; g = 31; b = 0; break;
        case 2: r = 0; g = 31; b = amp; break;
        case 3: r = 0; g = 31 - amp; b = 31; break;
        case 4: r = amp; g = 0; b = 31; break;
        default: r = 31; g = 0; b = 31 - amp; break;
    }
    return RGB(r * 255 / 31, g * 255 / 31, b * 255 / 31);
}

// ---- seven-segment digits (2835e72): hexagons on the digit's centre lines, 45-degree mitres, gap g at every
// joint; OFF is painted first so an off tip can never bite into an on neighbour ----
static const uint8_t SEG7[10] = {0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F};   // bits a..g
#define C_SEG7_OFF RGB(24, 30, 46)

// Horizontal hexagon with tips at (xL, cy) and (xR, cy), thickness t, 45-degree ends.
void hseg(float xL, float xR, float cy, float t, Color c) {
    if (t <= 0 || xR < xL) return;
    const float h = t / 2.f;
    xR += 1.f;                                   // tips are inclusive pixels
    const float yT = cy - h + (((int) t & 1) ? 0.5f : 0.f), yB = yT + t, ym = (yT + yB) / 2;
    const float a = xL + h, b = xR - h;
    if (b <= a) { fillTri(xL, ym, xR, ym, (xL + xR) / 2, yT, c); fillTri(xL, ym, xR, ym, (xL + xR) / 2, yB, c); return; }
    fillTri(xL, ym, a, yT, a, yB, c);
    DrawRectangleRec((Rectangle){a, yT, b - a, t}, c);
    fillTri(xR, ym, b, yT, b, yB, c);
}

void vseg(float cx, float yT, float yB, float t, Color c) {
    if (t <= 0 || yB < yT) return;
    const float h = t / 2.f;
    yB += 1.f;
    const float xT = cx - h + (((int) t & 1) ? 0.5f : 0.f), xB = xT + t, xm = (xT + xB) / 2;
    const float a = yT + h, b = yB - h;
    if (b <= a) { fillTri(xm, yT, xm, yB, xT, (yT + yB) / 2, c); fillTri(xm, yT, xm, yB, xB, (yT + yB) / 2, c); return; }
    fillTri(xm, yT, xT, a, xB, a, c);
    DrawRectangleRec((Rectangle){xT, a, t, b - a}, c);
    fillTri(xm, yB, xT, b, xB, b, c);
}

void digit7(int x, int y, int w, int h, int t, int d, Color on) {
    const int g = t / 10 > 1 ? t / 10 : 1;
    const uint8_t m = (d >= 0 && d <= 9) ? SEG7[d] : 0;
    const int xl = x + t / 2, xr = x + w - t / 2;
    const int yt = y + t / 2, ym = y + h / 2, yb = y + h - t / 2;
    const int xL = xl + g, xR = xr - g;
    const int yU0 = yt + g, yU1 = ym - g;
    const int yL0 = ym + g, yL1 = yb - g;
    for (int pass = 0; pass < 2; pass++) {
        const Color col = pass ? on : C_SEG7_OFF;
        const uint8_t live = pass ? m : (uint8_t) ~m;
        if (live & 0x01) hseg(xL, xR, yt, t, col);   // a
        if (live & 0x02) vseg(xr, yU0, yU1, t, col); // b
        if (live & 0x04) vseg(xr, yL0, yL1, t, col); // c
        if (live & 0x08) hseg(xL, xR, yb, t, col);   // d
        if (live & 0x10) vseg(xl, yL0, yL1, t, col); // e
        if (live & 0x20) vseg(xl, yU0, yU1, t, col); // f
        if (live & 0x40) hseg(xL, xR, ym, t, col);   // g
    }
}

void colon7(int x, int y, int h, int t, Color c) {
    fillRect(x, y + h / 3 - t / 2, t, t, c);
    fillRect(x, y + (2 * h) / 3 - t / 2, t, t, c);
}

// Artwork tile: linear-gradient(135deg, col, #171b24 135%), rounded corners, initials, country badge.
// Drawn as one triangle fan with per-vertex colours (the gradient is linear, so this is exact).
void drawTile(int x, int y, int s, Color col, const char *ini, const char *cc, bool big) {
    const Color dark = RGB(23, 27, 36);
    const float r = big ? 12.f : 8.f;
    Vector2 pts[4 * 9];
    int n = 0;
    const float cxs[4] = {x + s - r, x + r, x + r, x + s - r};
    const float cys[4] = {y + r, y + r, y + s - r, y + s - r};
    for (int k = 0; k < 4; k++) {
        for (int i = 0; i <= 8; i++) {
            const float a = (float) (k * 90 + i * 90 / 8) * (float) M_PI / 180.f;
            pts[n++] = (Vector2){cxs[k] + cosf(a) * r, cys[k] - sinf(a) * r};
        }
    }
    const float cx = x + s / 2.f, cy = y + s / 2.f;
    rlBegin(RL_TRIANGLES);
    for (int i = 0; i < n; i++) {
        const Vector2 p[3] = {{cx, cy}, pts[i], pts[(i + 1) % n]};
        for (int v = 0; v < 3; v++) {
            const float t = ((p[v].x - x) + (p[v].y - y)) / (2.f * s) * 256.f * 100.f / 135.f;
            const Color c = mixc(col, dark, (int) t);
            rlColor4ub(c.r, c.g, c.b, 255);
            rlVertex2f(p[v].x, p[v].y);
        }
    }
    rlEnd();
    if (ini && ini[0]) txt(big ? F_B18 : F_B12, ini, x + s / 2, y + s / 2 + (big ? 12 : 8), RGB(255, 255, 255), A_CENTER);
    else iconNote(x + s / 2, y + s / 2, s / 2, RGB(255, 255, 255));
    if (cc && cc[0] && big) {
        fillRound(x + s - 20, y + s - 14, 18, 12, 3, P_BG);
        txt(F_TINY, cc, x + s - 11, y + s - 5, RGB(255, 255, 255), A_CENTER);
    }
}

// ---- icons, centred on (cx, cy), size s (ui_p4.cpp / ui_p4_home.inl) ----
void iconPlay(int cx, int cy, int s, Color c) { fillTri(cx - s / 3, cy - s / 2, cx - s / 3, cy + s / 2, cx + s / 2, cy, c); }
void iconPause(int cx, int cy, int s, Color c) {
    fillRect(cx - s / 3, cy - s / 2, s / 4, s, c);
    fillRect(cx + s / 3 - s / 4, cy - s / 2, s / 4, s, c);
}
void iconPrev(int cx, int cy, int s, Color c) {
    fillRect(cx - s / 2, cy - s / 2, s / 6, s, c);
    fillTri(cx + s / 2, cy - s / 2, cx + s / 2, cy + s / 2, cx - s / 2 + s / 5, cy, c);
}
void iconNext(int cx, int cy, int s, Color c) {
    fillRect(cx + s / 2 - s / 6, cy - s / 2, s / 6, s, c);
    fillTri(cx - s / 2, cy - s / 2, cx - s / 2, cy + s / 2, cx + s / 2 - s / 5, cy, c);
}
void iconMinus(int cx, int cy, int s, Color c) { fillRect(cx - s / 2, cy - s / 10, s, s / 5 + 1, c); }
void iconPlus(int cx, int cy, int s, Color c) {
    iconMinus(cx, cy, s, c);
    fillRect(cx - s / 10, cy - s / 2, s / 5 + 1, s, c);
}
void iconUp(int cx, int cy, int s, Color c) { fillTri(cx - s / 2, cy + s / 3, cx + s / 2, cy + s / 3, cx, cy - s / 3, c); }
void iconDown(int cx, int cy, int s, Color c) { fillTri(cx - s / 2, cy - s / 3, cx + s / 2, cy - s / 3, cx, cy + s / 3, c); }
void iconBack(int cx, int cy, int s, Color c) { fillTri(cx + s / 3, cy - s / 2, cx + s / 3, cy + s / 2, cx - s / 2, cy, c); }

void iconHeart(int cx, int cy, int s, Color c, bool filled) {
    int r = s / 4;
    if (r < 3) r = 3;
    const int top = cy - s / 5, lx = cx - r, rx = cx + r, bot = cy + s / 2;
    if (filled) {
        fillCircle(lx, top, r, c);
        fillCircle(rx, top, r, c);
        fillTri(cx - 2 * r, top, cx + 2 * r, top, cx, bot, c);
        fillTri(cx - 2 * r + 1, top + r / 2, cx + 2 * r - 1, top + r / 2, cx, bot, c);
    } else {
        // outline: upper arcs of the two lobes + the two flanks to the point
        DrawRing((Vector2){lx + 0.5f, top + 0.5f}, r - 0.6f, r + 0.6f, 180, 360, 24, c);
        DrawRing((Vector2){rx + 0.5f, top + 0.5f}, r - 0.6f, r + 0.6f, 180, 360, 24, c);
        thickLine(cx - 2 * r, top, cx, bot, 1.6f, c);
        thickLine(cx + 2 * r, top, cx, bot, 1.6f, c);
    }
}

void iconGear(int cx, int cy, int s, Color c, Color bg) {
    const int r = s / 2;
    for (int i = 0; i < 8; i++) {
        const float a = i * (float) M_PI / 4;
        fillCircle(cx + cosf(a) * r * 0.82f, cy + sinf(a) * r * 0.82f, s / 8 > 2 ? s / 8 : 2, c);
    }
    fillCircle(cx, cy, r * 0.68f, c);
    fillCircle(cx, cy, s / 6 > 2 ? s / 6 : 2, bg);
}

void iconGlobe(int cx, int cy, int s, Color c) {
    const int r = s / 2;
    ring(cx, cy, r, 2, c);
    hline(cx - r, cy, 2 * r, c);
    hline(cx - r + 3, cy - r / 2, 2 * r - 6, c);
    hline(cx - r + 3, cy + r / 2, 2 * r - 6, c);
    vline(cx, cy - r, 2 * r, c);
    for (int k = 0; k < 2; k++) {
        const float rx = r / 2 - k;
        float px = cx, py = cy - r;
        for (int a = 1; a <= 32; a++) {
            const float t = a * (float) M_PI * 2.f / 32.f;
            const float qx = cx + sinf(t) * rx, qy = cy - cosf(t) * r;
            line(px, py, qx, qy, c);
            px = qx; py = qy;
        }
    }
}

void iconClock(int cx, int cy, int s, Color c) {
    const int r = s / 2;
    ring(cx, cy, r, 2, c);
    thickLine(cx, cy, cx, cy - r + 4, 2, c);
    thickLine(cx, cy, cx + r / 2, cy + 1, 2, c);
}

void iconSearch(int cx, int cy, int s, Color c) {
    const int r = s * 3 / 10;
    const int ox = cx - s / 10, oy = cy - s / 10;
    ring(ox, oy, r, 2, c);
    thickLine(ox + (r * 7) / 10, oy + (r * 7) / 10, cx + s / 2 - 1, cy + s / 2 - 1, 3, c);
}

void iconBars(int cx, int cy, int s, Color c) {
    static const uint8_t hs[5] = {45, 85, 60, 100, 35};
    const int bw = s / 7, gap = (s - 5 * bw) / 4;
    int x = cx - s / 2;
    for (int i = 0; i < 5; i++) {
        const int h = s * hs[i] / 100;
        fillRect(x, cy + s / 2 - h, bw, h, c);
        x += bw + gap;
    }
}

void iconTrend(int cx, int cy, int s, Color c) {
    const int l = cx - s / 2, r = cx + s / 2, t = cy - s / 3, b = cy + s / 3;
    thickLine(l, b, cx - s / 8, cy, 3, c);
    thickLine(cx - s / 8, cy, cx + s / 8, cy + s / 6, 3, c);
    thickLine(cx + s / 8, cy + s / 6, r - 2, t + 2, 3, c);
    fillTri(r + 1, t - 1, r - s / 3, t - 1, r + 1, t + s / 3, c);
}

static void sparkStar(int x, int y, int R, int w, Color c) {
    fillTri(x - w, y, x + w, y, x, y - R, c);
    fillTri(x - w, y, x + w, y, x, y + R, c);
    fillTri(x, y - w, x, y + w, x - R, y, c);
    fillTri(x, y - w, x, y + w, x + R, y, c);
}
void iconSparkle(int cx, int cy, int s, Color c) {
    sparkStar(cx - s / 10, cy + s / 10, s * 4 / 10, s / 9 > 2 ? s / 9 : 2, c);
    sparkStar(cx + s * 3 / 10, cy - s * 3 / 10, s / 5, s / 16 > 1 ? s / 16 : 1, c);
}

void iconNote(int cx, int cy, int s, Color c) {
    const int r = s / 5 > 2 ? s / 5 : 2;
    fillCircle(cx - r, cy + s / 2 - r, r, c);
    fillRect(cx - 1, cy - s / 2, 2, s - r, c);
    fillTri(cx, cy - s / 2, cx + s / 2, cy - s / 4, cx, cy - s / 6, c);
}

// The firmware's 20x20 alarm-clock bitmap (bitmap.c alarmBitmap), drawn s times larger.
void iconBell(int x, int y, int s, Color c) {
    static const uint8_t bm[] = {
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0c, 0x03, 0x00, 0x11, 0xf8, 0x80, 0x06, 0x06, 0x00, 0x0c,
        0x01, 0x00, 0x18, 0x01, 0x80, 0x10, 0x40, 0x80, 0x30, 0x60, 0x40, 0x20, 0x60, 0x40, 0x20, 0x60,
        0x40, 0x20, 0x20, 0x40, 0x20, 0x10, 0x40, 0x10, 0x00, 0xc0, 0x10, 0x00, 0x80, 0x08, 0x01, 0x00,
        0x0c, 0x03, 0x00, 0x03, 0x8c, 0x00, 0x00, 0xf0, 0x00, 0x00, 0x00, 0x00};
    for (int j = 0; j < 20; j++)
        for (int i = 0; i < 20; i++)
            if (bm[j * 3 + i / 8] & (0x80 >> (i & 7))) fillRect(x + i * s, y + j * s, s, s, c);
}
