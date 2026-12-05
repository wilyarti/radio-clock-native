#include "rm_history.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef RM_HIST_CAP
#define RM_HIST_CAP 4096
#endif

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
static void *halloc(size_t n) {
    void *p = heap_caps_calloc(1, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : calloc(1, n);
}
#else
static void *halloc(size_t n) { return calloc(1, n); }
#endif

static RmHistRec *sRec = NULL;
static int sN = 0, sCap = 0, sDirty = 0;

static int ensure(int n) {
    if (n <= sCap) return 1;
    int cap = sCap ? sCap : 64;
    while (cap < n && cap < RM_HIST_CAP) cap *= 2;
    if (cap > RM_HIST_CAP) cap = RM_HIST_CAP;
    if (n > cap) return 0;
    RmHistRec *p = (RmHistRec *) halloc(sizeof(RmHistRec) * (size_t) cap);
    if (!p) return 0;
    if (sRec) { memcpy(p, sRec, sizeof(RmHistRec) * (size_t) sN); free(sRec); }
    sRec = p; sCap = cap;
    return 1;
}

static int find(const uint8_t uuid[16]) {
    for (int i = 0; i < sN; i++) if (memcmp(sRec[i].uuid, uuid, 16) == 0) return i;
    return -1;
}

int rmHistoryLoad(const char *path) {
    sN = 0; sDirty = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    char magic[8];
    if (fread(magic, 1, 8, f) != 8 || memcmp(magic, "RMHIST1", 7) != 0) { fclose(f); return -1; }
    uint16_t ver; uint32_t n = 0;
    if (fread(&ver, 2, 1, f) != 1 || fread(&n, 4, 1, f) != 1) { fclose(f); return -1; }
    uint8_t pad[2]; fread(pad, 2, 1, f);
    if (n > RM_HIST_CAP) n = RM_HIST_CAP;
    if (!ensure((int) n)) { fclose(f); return -1; }
    if (n && fread(sRec, RM_HIST_REC, n, f) != n) { fclose(f); return -1; }
    sN = (int) n;
    fclose(f);
    return 0;
}

int rmHistorySave(const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    uint16_t ver = 1; uint32_t n = (uint32_t) sN; uint16_t z = 0;
    fwrite("RMHIST1", 1, 8, f);
    fwrite(&ver, 2, 1, f);
    fwrite(&n, 4, 1, f);
    fwrite(&z, 2, 1, f);
    if (sN) fwrite(sRec, RM_HIST_REC, (size_t) sN, f);
    fclose(f);
    sDirty = 0;
    return 0;
}

int rmHistoryCount(void) { return sN; }
int rmHistoryDirty(void) { return sDirty; }
const RmHistRec *rmHistoryAt(int i) { return (i >= 0 && i < sN) ? &sRec[i] : NULL; }
const RmHistRec *rmHistoryByUuid(const uint8_t uuid[16]) {
    int i = find(uuid); return i >= 0 ? &sRec[i] : NULL;
}

void rmHistoryNote(const uint8_t uuid[16], uint32_t add_s10, int is_play, int ended_short, uint32_t unix_t) {
    int i = find(uuid);
    if (i < 0) {
        if (sN >= RM_HIST_CAP) {
            // drop the least recently played (last)
            sN--;
        }
        if (!ensure(sN + 1)) return;
        i = sN++;
        memset(&sRec[i], 0, sizeof(sRec[i]));
        memcpy(sRec[i].uuid, uuid, 16);
    }
    sRec[i].s10 += add_s10;
    if (is_play) sRec[i].n++;
    if (ended_short) sRec[i].k++;
    if (unix_t) sRec[i].t = unix_t;
    // move to front (most recent)
    if (i > 0) {
        RmHistRec tmp = sRec[i];
        memmove(&sRec[1], &sRec[0], sizeof(RmHistRec) * (size_t) i);
        sRec[0] = tmp;
    }
    sDirty = 1;
}

void rmHistorySetHeart(const uint8_t uuid[16], int on) {
    int i = find(uuid);
    if (i < 0) {
        rmHistoryNote(uuid, 0, 0, 0, 0);
        i = find(uuid);
        if (i < 0) return;
    }
    if (on) sRec[i].flags |= 1; else sRec[i].flags &= (uint16_t) ~1u;
    sDirty = 1;
}
int rmHistoryHeart(const uint8_t uuid[16]) {
    const RmHistRec *r = rmHistoryByUuid(uuid);
    return r && (r->flags & 1);
}
int rmHistoryListLiked(const RmHistRec **out, int max) {
    int n = 0;
    for (int i = 0; i < sN && n < max; i++) if (sRec[i].flags & 1) out[n++] = &sRec[i];
    return n;
}
int rmHistoryListRecent(const RmHistRec **out, int max) {
    int n = 0;
    for (int i = 0; i < sN && n < max; i++) out[n++] = &sRec[i];
    return n;
}
