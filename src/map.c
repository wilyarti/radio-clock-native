// World map (home-screen mode): world.bin outlines, geo.bin station dots (decluttered on a 160x80 occupancy
// grid), tap a dot to play it, drag to pan, - / FIT / + (and the mouse wheel) to zoom. Port of src/ui_p4_map.inl.
#include "rc.h"
#include "rm_data.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define kMapX 0
#define kMapY 0
#define kMapW 800
#define kMapH (uiPanelTop())
static const int kMapHitR = 16;
static const int kMapDrag2 = 18 * 18;
static const float kMapZoomStep = 1.25f;
static const float kMapZoomMax = 24.f;

static float fitScale(void) {
    const float sx = (float) kMapW / 1.f, sy = (float) kMapH / 0.5f;
    return (sx < sy ? sx : sy) / (float) kMapW;
}

void mapClampCam(void) {
    Machine *m = &g_machine;
    if (m->rm.camS < fitScale()) m->rm.camS = fitScale();
    if (m->rm.camS > kMapZoomMax) m->rm.camS = kMapZoomMax;
    const float visW = 1.f / m->rm.camS, visH = (float) kMapH / (m->rm.camS * (float) kMapW);
    if (visW >= 1.f) m->rm.camX = (1.f - visW) * 0.5f;
    else {
        if (m->rm.camX < 0) m->rm.camX = 0;
        if (m->rm.camX > 1.f - visW) m->rm.camX = 1.f - visW;
    }
    if (visH >= 0.5f) m->rm.camY = (0.5f - visH) * 0.5f;
    else {
        if (m->rm.camY < 0) m->rm.camY = 0;
        if (m->rm.camY > 0.5f - visH) m->rm.camY = 0.5f - visH;
    }
}

void mapZoomAt(int sx, int sy, float factor) {
    Machine *m = &g_machine;
    const float mx = m->rm.camX + (sx - kMapX) / (m->rm.camS * (float) kMapW);
    const float my = m->rm.camY + (sy - kMapY) / (m->rm.camS * (float) kMapW);
    m->rm.camS *= factor;
    mapClampCam();
    m->rm.camX = mx - (sx - kMapX) / (m->rm.camS * (float) kMapW);
    m->rm.camY = my - (sy - kMapY) / (m->rm.camS * (float) kMapW);
    mapClampCam();
    requestRedraw();
}

void mapResetCam(void) {
    Machine *m = &g_machine;
    m->rm.mapMode = 1;
    m->rm.camS = fitScale();
    m->rm.camX = m->rm.camY = 0;
    m->rm.selStar = m->rm.selGeo = -1;
    memset(m->rm.selUuid, 0, 16);
    m->rm.dragging = false;
    mapClampCam();
}

static void toScreen(float x, float y, float *sx, float *sy) {
    *sx = (x - g_machine.rm.camX) * g_machine.rm.camS * kMapW + kMapX;
    *sy = (y - g_machine.rm.camY) * g_machine.rm.camS * kMapW + kMapY;
}

static Color dotCol(const uint8_t *uuid, int sel) {
    if (sel) return C_ACCENT;
    static const Color pal[6] = {{80, 160, 220, 255}, {220, 140, 80, 255}, {120, 200, 120, 255},
                                 {200, 100, 180, 255}, {200, 200, 90, 255}, {100, 200, 200, 255}};
    return pal[(unsigned) (uuid[0] + uuid[4] * 13 + uuid[8] * 29) % 6];
}

static void polyline(const uint16_t *xy, int n, Color col) {
    if (n < 2) return;
    const int vh = kMapH;
    float px, py;
    toScreen(xy[0] / 65535.f, xy[1] / 65535.f * 0.5f, &px, &py);
    for (int i = 1; i < n; i++) {
        float qx, qy;
        toScreen(xy[i * 2] / 65535.f, xy[i * 2 + 1] / 65535.f * 0.5f, &qx, &qy);
        const bool vis = (px >= -8 && px < kMapW + 8 && py >= kMapY - 8 && py <= kMapY + vh + 8) ||
                         (qx >= -8 && qx < kMapW + 8 && qy >= kMapY - 8 && qy <= kMapY + vh + 8);
        if (vis) DrawLineEx((Vector2){px, py}, (Vector2){qx, qy}, 1.0f, col);
        px = qx;
        py = qy;
    }
}

static void geoXY(const RmGeoRec *g, float *x, float *y) {
    *x = (g->lon_mdeg / 1000.f + 180.f) / 360.f;
    *y = (90.f - g->lat_mdeg / 1000.f) / 360.f;
}

void mapRender(void) {
    Machine *m = &g_machine;
    if (m->rm.mapMode != 1) mapResetCam();
    mapClampCam();
    const int vh = kMapH;
    fillRect(kMapX, kMapY, kMapW, vh, RGB(10, 14, 22));
    if (!m->rm.worldLoaded) {
        txt(F_S12, "No world.bin in <data>/radiomap.", 24, 120, C_DIM, A_LEFT);
        txt(F_S9, "python3 tools/build_map_db.py --site <Radio-browser> -o tools/sdcard", 24, 148, C_DIM, A_LEFT);
        txt(F_S9, "then: ./radioclock --data tools/sdcard", 24, 172, C_DIM, A_LEFT);
        return;
    }
    RmWorldRing rings[8];
    const int nc = rmWorldCountryCount();
    for (int c = 0; c < nc; c++) {
        float minx, miny, maxx, maxy, x0, y0, x1, y1;
        if (!rmWorldCountryBBox(c, &minx, &miny, &maxx, &maxy)) continue;
        toScreen(minx, miny, &x0, &y0);
        toScreen(maxx, maxy, &x1, &y1);
        if (x1 < kMapX || x0 > kMapX + kMapW || y1 < kMapY || y0 > kMapY + vh) continue;
        const int nr = rmWorldCountryRings(c, rings, 8);
        for (int r = 0; r < nr; r++) polyline(rings[r].xy, rings[r].n, RGB(50, 80, 110));
    }
    if (m->rm.camS >= 2.2f * fitScale()) {
        const int na = rmWorldAdminCount();
        for (int a = 0; a < na; a++)
            if (rmWorldAdminRings(a, rings, 1) == 1) polyline(rings[0].xy, rings[0].n, RGB(35, 55, 75));
    }
    static uint8_t occ[160 * 80];   // declutter scratch
    memset(occ, 0, sizeof occ);
    const int gw = 160, gh = 80;
    float selSx = -1, selSy = -1;
    const int ngeo = rmGeoCount();
    for (int i = 0; i < ngeo; i++) {
        const RmGeoRec *g = rmGeoAt((uint32_t) i);
        if (!g) continue;
        float x, y, sx, sy;
        geoXY(g, &x, &y);
        toScreen(x, y, &sx, &sy);
        if (sx < kMapX || sx >= kMapX + kMapW || sy < kMapY || sy >= kMapY + vh) continue;
        if (!memcmp(g->uuid, m->rm.selUuid, 16)) { selSx = sx; selSy = sy; continue; }
        const int cx = (int) ((sx - kMapX) * gw / kMapW), cy = (int) ((sy - kMapY) * gh / vh);
        if (cx < 0 || cy < 0 || cx >= gw || cy >= gh) continue;
        if (occ[cy * gw + cx]) continue;
        occ[cy * gw + cx] = 1;
        fillCircle((int) sx, (int) sy, 2, g->uuid[0] ? dotCol(g->uuid, 0) : C_DIM);
    }
    if (selSx >= 0) {
        fillCircle((int) selSx, (int) selSy, 5, C_ACCENT);
        strokeCircle((int) selSx, (int) selSy, 8, C_TEXT);
    }
    if (m->ui.ctlHidden) return;
    bool p = button(B_RMAP_ZOOMOUT, 588, 8, 60, 44, C_BTN, true);
    iconMinus(618, 30, 22, p ? C_TEXT : C_ACCENT);
    p = button(B_RMAP_FIT, 654, 8, 76, 44, C_BTN, false);
    char zl[16];
    snprintf(zl, sizeof zl, "%.1fx", (double) (m->rm.camS / fitScale()));
    txt(F_S9, zl, 692, 36, p ? C_TEXT : C_ACCENT, A_CENTER);
    p = button(B_RMAP_ZOOMIN, 736, 8, 56, 44, C_BTN, true);
    iconPlus(764, 30, 22, p ? C_TEXT : C_ACCENT);
    if (m->rm.setStale) txt(F_S9, "Map data out of date: use radiomap/ and radiodb/ from the same build.", 12, 30, C_BAD, A_LEFT);
}

static int hitStation(int x, int y) {
    Machine *m = &g_machine;
    int bestD = kMapHitR * kMapHitR, bestGeo = -1;
    const int n = rmGeoCount();
    for (int i = 0; i < n; i++) {
        const RmGeoRec *g = rmGeoAt((uint32_t) i);
        if (!g) continue;
        float gx, gy, sx, sy;
        geoXY(g, &gx, &gy);
        toScreen(gx, gy, &sx, &sy);
        if (sy < kMapY || sy >= kMapY + kMapH) continue;
        const int dx = (int) sx - x, dy = (int) sy - y, d = dx * dx + dy * dy;
        if (d <= bestD) { bestD = d; bestGeo = i; }
    }
    if (bestGeo < 0) return 0;
    const RmGeoRec *g = rmGeoAt((uint32_t) bestGeo);
    memcpy(m->rm.selUuid, g->uuid, 16);
    m->rm.selGeo = bestGeo;
    m->rm.selStar = (int) rmGeoStarIndex((uint32_t) bestGeo);
    return 1;
}

bool mapDispatch(int id) {
    Machine *m = &g_machine;
    if (id == B_RMAP_WIN24) { m->rm.trendingWin = 0; configMarkDirty(); rmFillList(RM_LIST_TREND_24H, NULL, 0); return true; }
    if (id == B_RMAP_WIN7) { m->rm.trendingWin = 1; configMarkDirty(); rmFillList(RM_LIST_TREND_7D, NULL, 0); return true; }
    if (id == B_RMAP_ZOOMIN || id == B_RMAP_ZOOMOUT) {
        mapZoomAt(kMapX + kMapW / 2, kMapY + kMapH / 2, id == B_RMAP_ZOOMIN ? kMapZoomStep : 1.f / kMapZoomStep);
        return true;
    }
    if (id == B_RMAP_FIT) { mapResetCam(); return true; }
    if (id == B_RMAP_MIX) { mixCurrent(); return true; }
    if (id == B_RMAP_HEART) { heartToggle(); return true; }
    if (id >= B_RMAP_ROW0 && id < B_RMAP_ROW0 + 10) {
        rmPlayListAt(m->rm.listPage * m->ui.listRows + (id - B_RMAP_ROW0));
        return true;
    }
    return false;
}

static bool inMap(int x, int y) { return x >= kMapX && x < kMapX + kMapW && y >= kMapY && y < kMapY + kMapH; }

// phase 0 down, 1 move, 2 up (x, y = last valid point)
bool mapTouch(int x, int y, int phase) {
    if (!uiMapLive()) return false;
    Machine *m = &g_machine;
    if (phase == 2) {
        const bool armed = m->rm.tapArmed, wasDrag = m->rm.dragging;
        m->rm.dragging = m->rm.tapArmed = false;
        if (armed && !wasDrag && hitStation(m->rm.tapX, m->rm.tapY)) {
            char u[40];
            rmFmtUuid(u, sizeof u, m->rm.selUuid);
            if (!rmPlayUuid(u)) {
                char miss[96];
                rmSearchMissText(miss, sizeof miss);
                uiWarn((!sdbLoaded() || m->rm.setStale) ? miss : "No stream URL", 3000);
            }
            requestRedraw();
        }
        return true;
    }
    if (phase == 0) {
        m->rm.tapArmed = false;
        if (!inMap(x, y)) return false;
        m->rm.tapArmed = true;
        m->rm.dragging = false;
        m->rm.tapX = x;
        m->rm.tapY = y;
        m->rm.downCamX = m->rm.camX;
        m->rm.downCamY = m->rm.camY;
        return true;
    }
    if (!m->rm.tapArmed && !m->rm.dragging) return true;
    const int dx = x - m->rm.tapX, dy = y - m->rm.tapY;
    if (!m->rm.dragging && dx * dx + dy * dy > kMapDrag2) m->rm.dragging = true;
    if (m->rm.dragging) {
        m->rm.camX = m->rm.downCamX - dx / (m->rm.camS * (float) kMapW);
        m->rm.camY = m->rm.downCamY - dy / (m->rm.camS * (float) kMapW);
        mapClampCam();
        requestRedraw();
    }
    return true;
}
