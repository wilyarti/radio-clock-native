// search.bin + urls.bin reader: a plain-C port of the firmware's src/radiodb_bin.cpp (same file format,
// docs/STATION_DB.md). search.bin is read into RAM once and checked (magic, version, size, CRC-32); urls.bin
// is CRC-checked in chunks and only its token dictionary stays resident, URLs are expanded on demand.
#include "rc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <sys/stat.h>

#define SDB_SEARCH_MAGIC "RDSRCH1"
#define SDB_URL_MAGIC    "RDURLS1"
#define SDB_VERSION      1
#define SDB_HEADER_SIZE  256
#define SDB_FLAG_TRIGRAM 0x0001
#define SDB_FLAG_HLS     0x01
#define SDB_TOKEN_BASE   0x80
#define SDB_TOKEN_ESCAPE 0xFF
#define SDB_LANG_NONE    0xFFFFu
#define SDB_TRI_N        36
#define SDB_TRI_BUCKETS  (36 * 36 * 36)

#pragma pack(push, 1)
typedef struct {
    char magic[8];
    uint16_t version, flags;
    uint32_t nStations, nCountries, nLanguages, nTags, nCodecs, updated, crc32, fileSize;
    uint32_t offNames, lenNames, offLabels, lenLabels, offRecs, offUuids, offCountries, offCountryStr, lenCountryStr;
    uint32_t offLanguages, offLangStr, lenLangStr, offTags, offTagStr, lenTagStr, offCodecs, lenCodecs;
    uint32_t offTriDir, offTriPost, lenTriPost;
    uint8_t reserved[132];
} SdbSearchHdr;
typedef struct {
    uint32_t nameOff, labelOff, urlOff;
    uint16_t urlLen, bitrate;
    uint32_t clicks;
    char cc[2];
    uint8_t codec, flags;
    uint16_t lang[3], tags[3];
    uint32_t pad;
} SdbRec;
typedef struct { char cc[2]; uint16_t pad; uint32_t count, nameOff; } SdbCountry;
typedef struct { uint16_t id, pad; uint32_t count, nameOff; } SdbLang;
typedef struct { uint32_t off, count; } SdbTri;
typedef struct {
    char magic[8];
    uint16_t version, nDict;
    uint32_t nStations, crc32, fileSize, offDict, offPayload, lenPayload;
    uint8_t reserved[28];
} SdbUrlHdr;
#pragma pack(pop)
_Static_assert(sizeof(SdbSearchHdr) == 256, "search.bin header");
_Static_assert(sizeof(SdbRec) == 40, "search.bin record");
_Static_assert(sizeof(SdbUrlHdr) == 64, "urls.bin header");

// module data: the loaded blob and pointers into it (exempt from g_machine: file contents + views)
static struct {
    uint8_t *map;
    size_t mapLen;
    const SdbSearchHdr *hdr;
    const char *names, *labels, *countryStr, *langStr, *codecs;
    uint32_t namesLen, labelsLen, countryStrLen, langStrLen, codecsLen;
    const SdbRec *recs;
    const uint8_t *uuids;
    const SdbCountry *countries;
    const SdbLang *langs;
    const SdbTri *tri;
    const uint16_t *triPost;
    uint32_t nTriPost;
    char urlPath[600];
    uint8_t *dict;
    uint16_t nDict;
    const uint8_t *tok[SDB_TOKEN_ESCAPE - SDB_TOKEN_BASE];
    uint8_t tokLen[SDB_TOKEN_ESCAPE - SDB_TOKEN_BASE];
    uint32_t urlPayloadOff, urlBytes;
    int32_t *uuidHash;
    uint32_t uuidHashCap;
} S;

static uint32_t crcUpdate(uint32_t c, const uint8_t *p, size_t n) {
    static uint32_t table[256];
    static int init = 0;
    if (!init) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t k = i;
            for (int b = 0; b < 8; b++) k = (k >> 1) ^ (0xEDB88320u & (uint32_t) -(int32_t) (k & 1));
            table[i] = k;
        }
        init = 1;
    }
    for (size_t i = 0; i < n; i++) c = table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c;
}

static void setErr(char *err, size_t n, const char *m) { if (err && n) snprintf(err, n, "%s", m); }
static bool inRange(uint32_t off, uint32_t n, size_t file) { return (size_t) off + n <= file && off <= file; }
static const char *blobStr(const char *base, uint32_t off, uint32_t len) { return (!base || off >= len) ? "" : base + off; }

static const char *nthCstr(const char *blob, uint32_t len, unsigned idx) {
    const char *p = blob, *e = blob + len;
    for (unsigned i = 0; i < idx && p < e; i++) {
        p = memchr(p, 0, (size_t) (e - p));
        if (!p) return "";
        p++;
    }
    return p >= e ? "" : p;
}

static void scopy(char *dst, size_t n, const char *src) {
    if (!n) return;
    size_t L = src ? strlen(src) : 0;
    if (L >= n) {
        L = n - 1;
        while (L > 0 && ((uint8_t) src[L] & 0xC0) == 0x80) L--;
    }
    if (L) memcpy(dst, src, L);
    dst[L] = 0;
}

static const char *countryName(const char cc[2]) {
    if (!cc[0]) return "";
    for (uint32_t i = 0; i < S.hdr->nCountries; i++)
        if (S.countries[i].cc[0] == cc[0] && S.countries[i].cc[1] == cc[1])
            return blobStr(S.countryStr, S.countries[i].nameOff, S.countryStrLen);
    return "";
}

static const char *langName(uint16_t id) {
    if (id == SDB_LANG_NONE || id >= S.hdr->nLanguages) return "";
    return blobStr(S.langStr, S.langs[id].nameOff, S.langStrLen);
}

void sdbUnload(void) {
    free(S.map);
    free(S.dict);
    free(S.uuidHash);
    memset(&S, 0, sizeof S);
}

bool sdbLoaded(void) { return S.map && S.hdr; }
uint32_t sdbCount(void) { return sdbLoaded() ? S.hdr->nStations : 0; }

bool sdbLoad(const char *dir, char *err, size_t errn) {
    if (err && errn) err[0] = 0;
    char sp[600], up[600];
    snprintf(sp, sizeof sp, "%s/search.bin", dir);
    snprintf(up, sizeof up, "%s/urls.bin", dir);
    struct stat sts, stu;
    if (stat(sp, &sts) != 0 || stat(up, &stu) != 0) { setErr(err, errn, "search.bin / urls.bin not found"); return false; }
    sdbUnload();
    if (sts.st_size < SDB_HEADER_SIZE || sts.st_size > 64 * 1024 * 1024) { setErr(err, errn, "search.bin is an unexpected size"); return false; }
    FILE *fs = fopen(sp, "rb");
    if (!fs) { setErr(err, errn, "could not open search.bin"); return false; }
    uint8_t *map = malloc((size_t) sts.st_size);
    if (!map || fread(map, 1, (size_t) sts.st_size, fs) != (size_t) sts.st_size) {
        fclose(fs); free(map); setErr(err, errn, "reading search.bin failed"); return false;
    }
    fclose(fs);
    SdbSearchHdr *hdr = (SdbSearchHdr *) map;
    if (memcmp(hdr->magic, SDB_SEARCH_MAGIC, 7) != 0) { free(map); setErr(err, errn, "search.bin has the wrong magic"); return false; }
    if (hdr->version != SDB_VERSION || hdr->fileSize != (uint32_t) sts.st_size) {
        free(map); setErr(err, errn, "search.bin version / size mismatch"); return false;
    }
    const uint32_t saved = hdr->crc32;
    hdr->crc32 = 0;
    const uint32_t crc = crcUpdate(0xFFFFFFFFu, map, (size_t) sts.st_size) ^ 0xFFFFFFFFu;
    hdr->crc32 = saved;
    if (crc != saved) { free(map); setErr(err, errn, "search.bin failed its checksum"); return false; }
    const size_t n = hdr->nStations;
    if (!n || n > 400000 || !inRange(hdr->offRecs, (uint32_t) (n * sizeof(SdbRec)), (size_t) sts.st_size) ||
        !inRange(hdr->offNames, hdr->lenNames, (size_t) sts.st_size) ||
        !inRange(hdr->offLabels, hdr->lenLabels, (size_t) sts.st_size) ||
        !inRange(hdr->offUuids, (uint32_t) (n * 16), (size_t) sts.st_size)) {
        free(map); setErr(err, errn, "search.bin is truncated or inconsistent"); return false;
    }
    FILE *fu = fopen(up, "rb");
    if (!fu) { free(map); setErr(err, errn, "could not open urls.bin"); return false; }
    SdbUrlHdr uh;
    if (fread(&uh, 1, sizeof uh, fu) != sizeof uh || memcmp(uh.magic, SDB_URL_MAGIC, 7) != 0 || uh.version != SDB_VERSION) {
        fclose(fu); free(map); setErr(err, errn, "urls.bin has the wrong magic / version"); return false;
    }
    {
        uint8_t buf[64 * 1024];
        fseek(fu, 0, SEEK_SET);
        uint32_t acc = 0xFFFFFFFFu, left = uh.fileSize ? uh.fileSize : (uint32_t) stu.st_size;
        bool ok = (uint32_t) stu.st_size == left, first = true;
        while (ok && left) {
            const uint32_t chunk = left > sizeof buf ? (uint32_t) sizeof buf : left;
            if (fread(buf, 1, chunk, fu) != chunk) { ok = false; break; }
            if (first && chunk >= 20) { buf[16] = buf[17] = buf[18] = buf[19] = 0; first = false; }
            acc = crcUpdate(acc, buf, chunk);
            left -= chunk;
        }
        acc ^= 0xFFFFFFFFu;
        if (!ok || acc != uh.crc32) { fclose(fu); free(map); setErr(err, errn, "urls.bin failed its checksum"); return false; }
    }
    const uint32_t dictBytes = uh.offPayload > uh.offDict ? uh.offPayload - uh.offDict : 0;
    uint8_t *dict = NULL;
    if (uh.nDict && dictBytes) {
        dict = malloc(dictBytes);
        if (!dict || fseek(fu, (long) uh.offDict, SEEK_SET) != 0 || fread(dict, 1, dictBytes, fu) != dictBytes) {
            fclose(fu); free(map); free(dict); setErr(err, errn, "could not read the URL dictionary"); return false;
        }
    }
    fclose(fu);

    S.map = map;
    S.mapLen = (size_t) sts.st_size;
    S.hdr = hdr;
    S.names = (const char *) (map + hdr->offNames); S.namesLen = hdr->lenNames;
    S.labels = (const char *) (map + hdr->offLabels); S.labelsLen = hdr->lenLabels;
    S.recs = (const SdbRec *) (map + hdr->offRecs);
    S.uuids = map + hdr->offUuids;
    S.countries = (const SdbCountry *) (map + hdr->offCountries);
    S.countryStr = (const char *) (map + hdr->offCountryStr); S.countryStrLen = hdr->lenCountryStr;
    S.langs = (const SdbLang *) (map + hdr->offLanguages);
    S.langStr = (const char *) (map + hdr->offLangStr); S.langStrLen = hdr->lenLangStr;
    S.codecs = (const char *) (map + hdr->offCodecs); S.codecsLen = hdr->lenCodecs;
    if ((hdr->flags & SDB_FLAG_TRIGRAM) && hdr->offTriDir && inRange(hdr->offTriDir, SDB_TRI_BUCKETS * sizeof(SdbTri), S.mapLen)) {
        S.tri = (const SdbTri *) (map + hdr->offTriDir);
        S.triPost = (const uint16_t *) (map + hdr->offTriPost);
        S.nTriPost = hdr->lenTriPost / 2;
    }
    uint32_t cap = 16;
    while (cap < hdr->nStations * 2 + 16) cap <<= 1;
    S.uuidHash = malloc(cap * sizeof(int32_t));
    S.uuidHashCap = S.uuidHash ? cap : 0;
    if (S.uuidHash) {
        for (uint32_t i = 0; i < cap; i++) S.uuidHash[i] = -1;
        for (uint32_t i = 0; i < hdr->nStations; i++) {
            uint32_t slot = rmUuidHash(S.uuids + i * 16) & (cap - 1);
            for (uint32_t k = 0; k < cap; k++) {
                const uint32_t j = (slot + k) & (cap - 1);
                if (S.uuidHash[j] < 0) { S.uuidHash[j] = (int32_t) i; break; }
            }
        }
    }
    S.dict = dict;
    S.nDict = uh.nDict;
    if (dict) {
        const uint8_t *p = dict, *e = dict + dictBytes;
        for (uint16_t i = 0; i < uh.nDict && i < SDB_TOKEN_ESCAPE - SDB_TOKEN_BASE && p < e; i++) {
            const uint8_t L = *p++;
            if (p + L > e) break;
            S.tok[i] = p;
            S.tokLen[i] = L;
            p += L;
        }
    }
    S.urlPayloadOff = uh.offPayload;
    S.urlBytes = (uint32_t) stu.st_size;
    scopy(S.urlPath, sizeof S.urlPath, up);
    return true;
}

uint32_t sdbSetHash(void) {
    if (!sdbLoaded() || memcmp(S.hdr->reserved, "RMSET1", 6) != 0) return 0;
    uint32_t h;
    memcpy(&h, S.hdr->reserved + 8, 4);
    return h;
}

static void fillStation(RdbStation *s, uint32_t rec) {
    const SdbRec *r = &S.recs[rec];
    memset(s, 0, sizeof *s);
    rmFmtUuid(s->uuid, sizeof s->uuid, S.uuids + rec * 16);
    scopy(s->name, sizeof s->name, blobStr(S.labels, r->labelOff, S.labelsLen));
    scopy(s->country, sizeof s->country, countryName(r->cc));
    s->cc[0] = r->cc[0]; s->cc[1] = r->cc[1]; s->cc[2] = 0;
    scopy(s->lang, sizeof s->lang, langName(r->lang[0]));
    scopy(s->codec, sizeof s->codec, nthCstr(S.codecs, S.codecsLen, r->codec));
    s->bitrate = r->bitrate;
    s->hls = (r->flags & SDB_FLAG_HLS) != 0;
    s->clicks = r->clicks;
    s->urlOff = r->urlOff;
    s->urlLen = r->urlLen;
}

bool sdbStationAt(uint32_t rec, RdbStation *out) {
    if (!sdbLoaded() || !out || rec >= S.hdr->nStations) return false;
    fillStation(out, rec);
    return true;
}

bool sdbLoadUrl(RdbStation *s) {
    s->url[0] = 0;
    if (!sdbLoaded() || !s->urlLen) return false;
    FILE *f = fopen(S.urlPath, "rb");
    if (!f) return false;
    uint8_t tmp[1024];
    const uint16_t L = s->urlLen < sizeof tmp ? s->urlLen : (uint16_t) sizeof tmp;
    const bool ok = fseek(f, (long) S.urlPayloadOff + (long) s->urlOff, SEEK_SET) == 0 && fread(tmp, 1, L, f) == L;
    fclose(f);
    if (!ok) return false;
    size_t o = 0;
    const size_t n = sizeof s->url;
    for (uint16_t i = 0; i < L && o + 1 < n; i++) {
        const uint8_t b = tmp[i];
        if (b == SDB_TOKEN_ESCAPE) {
            if (++i >= L) break;
            s->url[o++] = (char) tmp[i];
        } else if (b >= SDB_TOKEN_BASE) {
            const unsigned t = (unsigned) (b - SDB_TOKEN_BASE);
            if (t < S.nDict && S.tok[t]) {
                if (o + S.tokLen[t] >= n) break;
                memcpy(s->url + o, S.tok[t], S.tokLen[t]);
                o += S.tokLen[t];
            }
        } else s->url[o++] = (char) b;
    }
    s->url[o] = 0;
    return o > 0;
}

int sdbFindUuid(const uint8_t uuid[16]) {
    if (!sdbLoaded() || !S.uuidHash || !uuid) return -1;
    const uint32_t cap = S.uuidHashCap, slot = rmUuidHash(uuid) & (cap - 1);
    for (uint32_t k = 0; k < cap; k++) {
        const int32_t i = S.uuidHash[(slot + k) & (cap - 1)];
        if (i < 0) return -1;
        if (memcmp(S.uuids + (uint32_t) i * 16, uuid, 16) == 0) return i;
    }
    return -1;
}

int sdbFindUuidStr(const char *uuid) {
    uint8_t b[16];
    return rmParseUuid(uuid, b) ? sdbFindUuid(b) : -1;
}

// Same folding as the firmware's rdbToAscii(lower): Latin-1 accents to ASCII, other code points to '?'.
static void foldQuery(const char *in, char *out, size_t n) {
    static const char *kLatin1 = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";
    size_t o = 0;
    bool lastSpace = true;
    for (const uint8_t *p = (const uint8_t *) in; *p && o + 1 < n; p++) {
        char c;
        if (*p < 0x20 || *p == 0x7F) c = ' ';
        else if (*p < 0x7F) c = (char) *p;
        else if (*p == 0xC3 && p[1] >= 0x80 && p[1] <= 0xBF) { c = kLatin1[p[1] - 0x80]; p++; }
        else { c = '?'; while ((p[1] & 0xC0) == 0x80) p++; }
        if (c == '?' && o > 0 && out[o - 1] == '?') continue;
        if (c == ' ') { if (lastSpace) continue; lastSpace = true; }
        else lastSpace = false;
        if (c >= 'A' && c <= 'Z') c = (char) (c - 'A' + 'a');
        out[o++] = c;
    }
    while (o > 0 && out[o - 1] == ' ') o--;
    out[o] = 0;
}

static int triCh(char c) {
    if (c >= 'a' && c <= 'z') return c - 'a';
    if (c >= '0' && c <= '9') return 26 + (c - '0');
    return -1;
}

static uint32_t recFromNameOff(uint32_t off) {
    uint32_t lo = 0, hi = S.hdr->nStations;
    while (lo + 1 < hi) {
        const uint32_t mid = lo + (hi - lo) / 2;
        if (S.recs[mid].nameOff <= off) lo = mid;
        else hi = mid;
    }
    return lo;
}

typedef struct { uint32_t clicks, rec; } Hit;
static void consider(Hit *hits, int *nh, int maxOut, uint32_t clicks, uint32_t rec) {
    if (*nh < maxOut || clicks > hits[*nh - 1].clicks) {
        int j = *nh < maxOut ? (*nh)++ : *nh - 1;
        while (j > 0 && hits[j - 1].clicks < clicks) { hits[j] = hits[j - 1]; j--; }
        hits[j] = (Hit){clicks, rec};
    }
}

static uint32_t utf8FoldCp(const uint8_t **pp) {
    const uint8_t *p = *pp;
    uint32_t cp = *p++;
    if (cp >= 0x80) {
        if ((cp & 0xE0) == 0xC0 && (p[0] & 0xC0) == 0x80) {
            cp = ((cp & 0x1F) << 6) | (p[0] & 0x3F);
            p += 1;
        } else if ((cp & 0xF0) == 0xE0 && (p[0] & 0xC0) == 0x80 && (p[1] & 0xC0) == 0x80) {
            cp = ((cp & 0x0F) << 12) | ((uint32_t) (p[0] & 0x3F) << 6) | (p[1] & 0x3F);
            p += 2;
        } else if ((cp & 0xF8) == 0xF0 && (p[0] & 0xC0) == 0x80 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) {
            cp = ((cp & 0x07) << 18) | ((uint32_t) (p[0] & 0x3F) << 12) | ((uint32_t) (p[1] & 0x3F) << 6) | (p[2] & 0x3F);
            p += 3;
        }
    }
    *pp = p;
    if (cp >= 'A' && cp <= 'Z') cp += 32;
    else if ((cp >= 0xC0 && cp <= 0xD6) || (cp >= 0xD8 && cp <= 0xDE)) cp += 32;   // Latin-1
    else if (cp >= 0x0391 && cp <= 0x03AB && cp != 0x03A2) cp += 32;               // Greek
    else if (cp >= 0x0410 && cp <= 0x042F) cp += 32;                               // Cyrillic А..Я
    else if (cp == 0x0401) cp = 0x0451;                                            // Ё -> ё
    else if (cp >= 0x0400 && cp <= 0x040F) cp += 80;                               // Cyrillic Ext
    return cp;
}

static int utf8DecodeFolded(const char *s, uint32_t *out, int cap) {
    int n = 0;
    const uint8_t *p = (const uint8_t *) s;
    while (*p && n < cap) out[n++] = utf8FoldCp(&p);
    return n;
}

static bool hasNonAscii(const char *s) {
    for (const uint8_t *p = (const uint8_t *) s; p && *p; p++) if (*p >= 0x80) return true;
    return false;
}

// Name search, most-clicked first (trigram candidate list for >= 3 alphanumerics, else a memchr walk;
// non-ASCII UTF-8 queries scan the UTF-8 labels blob directly with Unicode case folding).
int sdbSearch(const char *name, uint32_t *recOut, int maxOut, uint32_t *total) {
    if (total) *total = 0;
    if (!sdbLoaded() || maxOut <= 0) return -1;
    Hit *hits = malloc(sizeof(Hit) * (size_t) (maxOut + 1));
    if (!hits) return -1;
    int nh = 0;
    uint32_t matches = 0;
    const uint32_t N = S.hdr->nStations;
    if (name && hasNonAscii(name)) {
        uint32_t qcp[80], lcp[160];
        const int qlen = utf8DecodeFolded(name, qcp, 80);
        if (qlen > 0) {
            for (uint32_t i = 0; i < N; i++) {
                const char *lab = blobStr(S.labels, S.recs[i].labelOff, S.labelsLen);
                const int llen = utf8DecodeFolded(lab, lcp, 160);
                if (llen < qlen) continue;
                bool ok = false;
                for (int a = 0; a <= llen - qlen; a++) {
                    if (lcp[a] != qcp[0]) continue;
                    int k = 1;
                    while (k < qlen && lcp[a + k] == qcp[k]) k++;
                    if (k == qlen) { ok = true; break; }
                }
                if (ok) { matches++; consider(hits, &nh, maxOut, S.recs[i].clicks, i); }
            }
        }
        for (int i = 0; i < nh; i++) recOut[i] = hits[i].rec;
        free(hits);
        if (total) *total = matches;
        return nh;
    }
    char q[80];
    foldQuery(name ? name : "", q, sizeof q);
    const size_t qn = strlen(q);
    if (!q[0]) {
        for (uint32_t i = 0; i < N; i++) { matches++; consider(hits, &nh, maxOut, S.recs[i].clicks, i); }
    } else {
        int best = -1;
        uint32_t bestCount = 0xFFFFFFFFu;
        if (qn >= 3 && S.tri) {
            int a = -1, b = -1;
            for (size_t i = 0; q[i]; i++) {
                const int c = triCh(q[i]);
                if (c < 0) { a = b = -1; continue; }
                if (a >= 0 && b >= 0) {
                    const int code = a * SDB_TRI_N * SDB_TRI_N + b * SDB_TRI_N + c;
                    if (S.tri[code].count < bestCount) { bestCount = S.tri[code].count; best = code; }
                }
                a = b;
                b = c;
            }
        }
        if (best >= 0) {
            const SdbTri tr = S.tri[best];
            const uint32_t cap = tr.off + tr.count <= S.nTriPost ? tr.count : 0;
            for (uint32_t i = 0; i < cap; i++) {
                const uint32_t rec = S.triPost[tr.off + i];
                if (rec >= N) continue;
                if (strstr(blobStr(S.names, S.recs[rec].nameOff, S.namesLen), q)) {
                    matches++;
                    consider(hits, &nh, maxOut, S.recs[rec].clicks, rec);
                }
            }
        } else {
            const uint8_t first = (uint8_t) q[0];
            const uint8_t *p = (const uint8_t *) S.names, *end = p + S.namesLen;
            while (p < end) {
                p = memchr(p, first, (size_t) (end - p));
                if (!p) break;
                bool ok = true;
                for (size_t k = 1; k < qn; k++)
                    if (p + k >= end || p[k] == 0 || p[k] != (uint8_t) q[k]) { ok = false; break; }
                if (ok) {
                    const uint8_t *s = p;
                    while (s > (const uint8_t *) S.names && s[-1] != 0) s--;
                    const uint32_t rec = recFromNameOff((uint32_t) (s - (const uint8_t *) S.names));
                    matches++;
                    consider(hits, &nh, maxOut, S.recs[rec].clicks, rec);
                    while (p < end && *p) p++;
                    if (p < end) p++;
                } else p++;
            }
        }
    }
    for (int i = 0; i < nh; i++) recOut[i] = hits[i].rec;
    free(hits);
    if (total) *total = matches;
    return nh;
}
