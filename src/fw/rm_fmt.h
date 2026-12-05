// Radio Map on-device formats and UUID helpers (plain C, host-testable).
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#define RM_STAR_MAGIC   "RMSTAR1"
#define RM_GEO_MAGIC    "RMGEO1"
#define RM_HIST_MAGIC   "RMHIST1"
#define RM_STAR_REC     88
#define RM_GEO_REC      24
#define RM_HIST_REC     32
#define RM_DIM          64
#define RM_TREND_MAX    50
#define RM_PLAY_MAX     128
#define RM_FLAGGED_MAX  2048

#ifdef __cplusplus
extern "C" {
#endif

#pragma pack(push, 1)
typedef struct {
    uint8_t uuid[16];
    uint16_t x, y;          // star-map 0..65535; (65535,65535) = unmapped
    float inv_norm;
    int8_t vec[RM_DIM];
} RmStarRec;

typedef struct {
    uint8_t uuid[16];
    int32_t lat_mdeg, lon_mdeg;
} RmGeoRec;

typedef struct {
    uint8_t uuid[16];
    uint32_t s10;           // listen seconds * 10
    uint16_t n, k;          // plays, skips
    uint32_t t;             // last played, unix seconds
    uint16_t flags;         // bit 0 = heart
    uint16_t pad;
} RmHistRec;
#pragma pack(pop)

typedef struct {
    char uuid[40];
    char name[48];
    char language[16];
    char country[4];
    uint32_t listen_s;
    uint16_t sessions;
} RmTrendItem;

static inline int rmParseUuid(const char *s, uint8_t out[16]) {
    if (!s) return 0;
    uint8_t b[16];
    int n = 0;
    for (const char *p = s; *p && n < 32; p++) {
        char c = *p;
        if (c == '-') continue;
        int v = (c >= '0' && c <= '9') ? c - '0'
              : (c >= 'a' && c <= 'f') ? c - 'a' + 10
              : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
        if (v < 0) return 0;
        if (n % 2 == 0) b[n / 2] = (uint8_t) (v << 4);
        else b[n / 2] |= (uint8_t) v;
        n++;
    }
    if (n != 32) return 0;
    memcpy(out, b, 16);
    return 1;
}

static inline void rmFmtUuid(char *out, size_t n, const uint8_t u[16]) {
    static const char *H = "0123456789abcdef";
    if (n < 37) { if (n) out[0] = 0; return; }
    int o = 0;
    for (int i = 0; i < 16; i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10) out[o++] = '-';
        out[o++] = H[u[i] >> 4];
        out[o++] = H[u[i] & 15];
    }
    out[o] = 0;
}

static inline uint32_t rmUuidHash(const uint8_t u[16]) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < 16; i++) { h ^= u[i]; h *= 16777619u; }
    return h;
}

#ifdef __cplusplus
}
#endif
