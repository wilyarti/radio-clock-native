#include "rm_data.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
static void *rmAlloc(size_t n) {
    void *p = heap_caps_aligned_alloc(64, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) p = heap_caps_calloc(1, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p) memset(p, 0, n);
    return p;
}
static void rmFree(void *p) { if (p) heap_caps_free(p); }
#else
static void *rmAlloc(size_t n) { return calloc(1, n); }
static void rmFree(void *p) { free(p); }
#endif

static uint8_t *sStar = NULL, *sGeo = NULL, *sWorld = NULL, *sNeigh = NULL, *sSound = NULL;
static uint32_t sStarN = 0, sGeoN = 0, sStarBytes = 0, sGeoBytes = 0, sWorldBytes = 0;
static uint32_t sStarSetHash = 0, sNeighSetHash = 0, sNeighN = 0, sNeighK = 0, sNeighRec = 0, sNeighBytes = 0;
static uint32_t sSoundN = 0, sSoundBytes = 0;
static int32_t *sStarHash = NULL, *sGeoHash = NULL;
static uint32_t sStarHashCap = 0, sGeoHashCap = 0;
static int32_t *sGeoStar = NULL;     // geo i -> star index
// world parsed views (point into sWorld)
typedef struct { const uint16_t *xy; uint16_t n; } WRing;
typedef struct { uint16_t ring0, nr; float minx, miny, maxx, maxy; } WPoly;
static WRing *sRings = NULL;
static WPoly *sCountries = NULL, *sAdmin = NULL;
static uint16_t sNCountries = 0, sNAdmin = 0, sNRings = 0;

static uint32_t nextPow2(uint32_t n) {
    uint32_t c = 1;
    while (c < n) c <<= 1;
    return c < 16 ? 16 : c;
}

static int32_t *makeHash(const uint8_t *recs, uint32_t n, uint32_t recsz, uint32_t *capOut) {
    uint32_t cap = nextPow2(n * 2 + 16);
    int32_t *h = (int32_t *) rmAlloc(cap * sizeof(int32_t));
    if (!h) return NULL;
    for (uint32_t i = 0; i < cap; i++) h[i] = -1;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *u = recs + i * recsz;
        int empty = 1;
        for (int k = 0; k < 16; k++) if (u[k]) { empty = 0; break; }
        if (empty) continue;
        uint32_t slot = rmUuidHash(u) & (cap - 1);
        for (uint32_t k = 0; k < cap; k++) {
            uint32_t j = (slot + k) & (cap - 1);
            if (h[j] < 0) { h[j] = (int32_t) i; break; }
        }
    }
    *capOut = cap;
    return h;
}

static int32_t hashFind(const int32_t *h, uint32_t cap, const uint8_t *recs, uint32_t recsz, const uint8_t uuid[16]) {
    if (!h || !cap || !recs) return -1;
    uint32_t slot = rmUuidHash(uuid) & (cap - 1);
    for (uint32_t k = 0; k < cap; k++) {
        uint32_t j = (slot + k) & (cap - 1);
        int32_t i = h[j];
        if (i < 0) return -1;
        if (memcmp(recs + (uint32_t) i * recsz, uuid, 16) == 0) return i;
    }
    return -1;
}

static int readAll(FILE *f, uint8_t *dst, size_t n) {
    size_t got = 0;
    while (got < n) {
        size_t c = fread(dst + got, 1, n - got, f);
        if (!c) return 0;
        got += c;
    }
    return 1;
}

static int loadFile(const char *path, uint8_t **out, uint32_t *len, uint32_t maxBytes) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return 0; }
    long sz = ftell(f);
    if (sz <= 0 || (uint32_t) sz > maxBytes) { fclose(f); return 0; }
    if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); return 0; }
    uint8_t *p = (uint8_t *) rmAlloc((size_t) sz);
    if (!p) { fclose(f); return 0; }
    if (!readAll(f, p, (size_t) sz)) { rmFree(p); fclose(f); return 0; }
    fclose(f);
    *out = p;
    *len = (uint32_t) sz;
    return 1;
}

static int parseWorld(uint8_t *blob, uint32_t len) {
    if (len < 13 || memcmp(blob, "RWLD", 4) != 0 || blob[4] != 1) return 0;
    // First pass: count rings
    uint32_t o = 5;
    if (o + 4 > len) return 0;
    uint32_t nC, nA;
    memcpy(&nC, blob + o, 4); o += 4;
    uint32_t rings = 0, cur = o;
    if (nC > 4000) return 0;
    for (uint32_t c = 0; c < nC; c++) {
        if (cur + 2 > len) return 0;
        uint16_t nr; memcpy(&nr, blob + cur, 2); cur += 2;
        rings += nr;
        for (uint16_t r = 0; r < nr; r++) {
            if (cur + 2 > len) return 0;
            uint16_t np; memcpy(&np, blob + cur, 2); cur += 2 + (uint32_t) np * 4;
            if (cur > len) return 0;
        }
    }
    if (cur + 4 > len) return 0;
    memcpy(&nA, blob + cur, 4); cur += 4;
    if (nA > 20000) return 0;
    rings += nA;
    for (uint32_t a = 0; a < nA; a++) {
        if (cur + 2 > len) return 0;
        uint16_t np; memcpy(&np, blob + cur, 2); cur += 2 + (uint32_t) np * 4;
        if (cur > len) return 0;
    }
    sRings = (WRing *) rmAlloc(rings * sizeof(WRing));
    sCountries = (WPoly *) rmAlloc(nC * sizeof(WPoly));
    sAdmin = (WPoly *) rmAlloc((nA ? nA : 1) * sizeof(WPoly));
    if (!sRings || !sCountries || !sAdmin) return 0;
    // second pass
    o = 9; // 5 + 4
    uint16_t ri = 0;
    for (uint32_t c = 0; c < nC; c++) {
        uint16_t nr; memcpy(&nr, blob + o, 2); o += 2;
        float minx = 1, miny = 1, maxx = 0, maxy = 0;
        uint16_t r0 = ri;
        for (uint16_t r = 0; r < nr; r++) {
            uint16_t np; memcpy(&np, blob + o, 2); o += 2;
            sRings[ri].xy = (const uint16_t *) (blob + o);
            sRings[ri].n = np;
            for (uint16_t i = 0; i < np; i++) {
                uint16_t x = sRings[ri].xy[i * 2], y = sRings[ri].xy[i * 2 + 1];
                float fx = x / 65535.f, fy = y / 65535.f * 0.5f;
                if (fx < minx) minx = fx;
                if (fy < miny) miny = fy;
                if (fx > maxx) maxx = fx;
                if (fy > maxy) maxy = fy;
            }
            o += (uint32_t) np * 4;
            ri++;
        }
        sCountries[c].ring0=r0; sCountries[c].nr=nr; sCountries[c].minx=minx; sCountries[c].miny=miny; sCountries[c].maxx=maxx; sCountries[c].maxy=maxy;
    }
    o += 4; // nA already parsed
    for (uint32_t a = 0; a < nA; a++) {
        uint16_t np; memcpy(&np, blob + o, 2); o += 2;
        sRings[ri].xy = (const uint16_t *) (blob + o);
        sRings[ri].n = np;
        sAdmin[a].ring0=ri; sAdmin[a].nr=1; sAdmin[a].minx=0; sAdmin[a].miny=0; sAdmin[a].maxx=1; sAdmin[a].maxy=0.5f;
        o += (uint32_t) np * 4;
        ri++;
    }
    sNCountries = (uint16_t) nC;
    sNAdmin = (uint16_t) nA;
    sNRings = ri;
    return 1;
}

int rmDataLoad(const char *dir, char *err, size_t errn) {
    if (err && errn) err[0] = 0;
    char path[160];
    int any = 0;
    snprintf(path, sizeof(path), "%s/star.bin", dir);
    if (loadFile(path, &sStar, &sStarBytes, 12 * 1024 * 1024) && sStarBytes >= 32 &&
        memcmp(sStar, "RMSTAR1", 7) == 0) {
        memcpy(&sStarN, sStar + 12, 4);
        memcpy(&sStarSetHash, sStar + 20, 4);
        uint32_t recs = 32;
        if (sStarN && recs + sStarN * (uint32_t) RM_STAR_REC <= sStarBytes) {
            sStarHash = makeHash(sStar + recs, sStarN, RM_STAR_REC, &sStarHashCap);
            any = 1;
        } else { rmFree(sStar); sStar = NULL; sStarN = 0; sStarSetHash = 0; }
    }
    snprintf(path, sizeof(path), "%s/geo.bin", dir);
    if (loadFile(path, &sGeo, &sGeoBytes, 2 * 1024 * 1024) && sGeoBytes >= 16 &&
        memcmp(sGeo, "RMGEO1", 6) == 0) {
        memcpy(&sGeoN, sGeo + 8, 4);
        if (sGeoN && 16 + sGeoN * (uint32_t) RM_GEO_REC <= sGeoBytes) {
            sGeoHash = makeHash(sGeo + 16, sGeoN, RM_GEO_REC, &sGeoHashCap);
            sGeoStar = (int32_t *) rmAlloc(sGeoN * sizeof(int32_t));
            if (sGeoStar) {
                for (uint32_t i = 0; i < sGeoN; i++)
                    sGeoStar[i] = rmStarIndexByUuid(sGeo + 16 + i * RM_GEO_REC);
            }
            any = 1;
        } else { rmFree(sGeo); sGeo = NULL; sGeoN = 0; }
    }
    snprintf(path, sizeof(path), "%s/world.bin", dir);
    if (loadFile(path, &sWorld, &sWorldBytes, 2 * 1024 * 1024) && parseWorld(sWorld, sWorldBytes)) {
        any = 1;
    } else if (sWorld) {
        rmFree(sWorld); sWorld = NULL; sWorldBytes = 0;
    }
    snprintf(path, sizeof(path), "%s/neigh.bin", dir);
    if (loadFile(path, &sNeigh, &sNeighBytes, 8 * 1024 * 1024) && sNeighBytes >= 32 &&
        memcmp(sNeigh, "RMNB1", 5) == 0) {
        memcpy(&sNeighN, sNeigh + 12, 4);
        memcpy(&sNeighK, sNeigh + 16, 2);
        memcpy(&sNeighRec, sNeigh + 18, 2);
        memcpy(&sNeighSetHash, sNeigh + 20, 4);
        if (!sNeighN || !sNeighRec || 32 + sNeighN * sNeighRec > sNeighBytes) {
            rmFree(sNeigh); sNeigh = NULL; sNeighN = sNeighK = sNeighRec = sNeighSetHash = 0;
        }
    }
    snprintf(path, sizeof(path), "%s/sound.bin", dir);
    if (loadFile(path, &sSound, &sSoundBytes, 2 * 1024 * 1024) && sSoundBytes >= 12 &&
        memcmp(sSound, "RMSP", 4) == 0) {
        memcpy(&sSoundN, sSound + 8, 4);
        if (12 + sSoundN * 48u > sSoundBytes) { rmFree(sSound); sSound = NULL; sSoundN = 0; }
    }
    if (!any && err) snprintf(err, errn, "no radiomap files in %s", dir);
    return any ? 0 : -1;
}

void rmDataUnload(void) {
    rmFree(sStarHash); rmFree(sGeoHash); rmFree(sGeoStar);
    rmFree(sRings); rmFree(sCountries); rmFree(sAdmin);
    rmFree(sStar); rmFree(sGeo); rmFree(sWorld); rmFree(sNeigh); rmFree(sSound);
    sStar = sGeo = sWorld = sNeigh = sSound = NULL;
    sStarHash = sGeoHash = sGeoStar = NULL;
    sRings = NULL; sCountries = sAdmin = NULL;
    sStarN = sGeoN = sNCountries = sNAdmin = sNRings = 0;
    sStarHashCap = sGeoHashCap = 0;
    sStarSetHash = sNeighSetHash = sNeighN = sNeighK = sNeighRec = sSoundN = 0;
}

int rmStarCount(void) { return (int) sStarN; }
int rmGeoCount(void) { return (int) sGeoN; }
int rmWorldLoaded(void) { return sWorld != NULL; }

const RmStarRec *rmStarAt(uint32_t i) {
    if (i >= sStarN || !sStar) return NULL;
    return (const RmStarRec *) (sStar + 32 + i * RM_STAR_REC);
}
int32_t rmStarIndexByUuid(const uint8_t uuid[16]) {
    return hashFind(sStarHash, sStarHashCap, sStar ? sStar + 32 : NULL, RM_STAR_REC, uuid);
}
const RmStarRec *rmStarByUuid(const uint8_t uuid[16]) {
    int32_t i = rmStarIndexByUuid(uuid);
    return i >= 0 ? rmStarAt((uint32_t) i) : NULL;
}
const RmGeoRec *rmGeoAt(uint32_t i) {
    if (i >= sGeoN || !sGeo) return NULL;
    return (const RmGeoRec *) (sGeo + 16 + i * RM_GEO_REC);
}
int32_t rmGeoIndexByUuid(const uint8_t uuid[16]) {
    return hashFind(sGeoHash, sGeoHashCap, sGeo ? sGeo + 16 : NULL, RM_GEO_REC, uuid);
}
int32_t rmGeoStarIndex(uint32_t geoIndex) {
    if (!sGeoStar || geoIndex >= sGeoN) return -1;
    return sGeoStar[geoIndex];
}
int rmWorldCountryCount(void) { return sNCountries; }
int rmWorldAdminCount(void) { return sNAdmin; }
int rmWorldCountryRings(int country, RmWorldRing *out, int maxn) {
    if (country < 0 || country >= sNCountries || !out || maxn <= 0) return 0;
    int n = sCountries[country].nr;
    if (n > maxn) n = maxn;
    for (int i = 0; i < n; i++) {
        const WRing *r = &sRings[sCountries[country].ring0 + i];
        out[i].xy = r->xy; out[i].n = r->n;
    }
    return n;
}
int rmWorldAdminRings(int line, RmWorldRing *out, int maxn) {
    if (line < 0 || line >= sNAdmin || !out || maxn <= 0) return 0;
    const WRing *r = &sRings[sAdmin[line].ring0];
    out[0].xy = r->xy; out[0].n = r->n;
    return 1;
}
int rmWorldCountryBBox(int country, float *minx, float *miny, float *maxx, float *maxy) {
    if (country < 0 || country >= sNCountries) return 0;
    *minx = sCountries[country].minx; *miny = sCountries[country].miny;
    *maxx = sCountries[country].maxx; *maxy = sCountries[country].maxy;
    return 1;
}

uint32_t rmStarSetHash(void) { return sStarSetHash; }
uint32_t rmNeighSetHash(void) { return sNeighSetHash; }
int rmNeighLoaded(void) { return sNeigh != NULL && sNeighN > 0; }
int rmNeighK(void) { return (int) sNeighK; }
int rmSoundSeedCount(void) { return (int) sSoundN; }

int rmNeighAt(uint32_t starIndex, int32_t *out, int maxn) {
    if (!sNeigh || !out || maxn <= 0 || starIndex >= sNeighN || !sNeighRec) return 0;
    const uint8_t *rec = sNeigh + 32 + starIndex * sNeighRec;
    int n = 0;
    uint16_t k = sNeighK;
    for (uint16_t i = 0; i < k && n < maxn; i++) {
        uint16_t id;
        memcpy(&id, rec + 16 + i * 2, 2);
        if (id == 0xFFFF) continue;
        out[n++] = (int32_t) id;
    }
    return n;
}
