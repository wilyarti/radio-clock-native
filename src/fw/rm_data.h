// Star / world / geo tables loaded from /sdcard/radiomap/. Pointers live here (PSRAM);
// loaded flags and camera state live in g_machine.rm.
#pragma once
#include "rm_fmt.h"
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#ifndef RM_SD_DIR
#define RM_SD_DIR "/sdcard/radiomap"
#endif

int rmDataLoad(const char *dir, char *err, size_t errn);  // 0 ok (partial is still 0 if anything loaded)
void rmDataUnload(void);
int rmStarCount(void);
int rmGeoCount(void);
int rmWorldLoaded(void);
const RmStarRec *rmStarAt(uint32_t i);
const RmStarRec *rmStarByUuid(const uint8_t uuid[16]);
int32_t rmStarIndexByUuid(const uint8_t uuid[16]);        // -1 if missing
// geo: index is into the geo table, not star table
const RmGeoRec *rmGeoAt(uint32_t i);
int32_t rmGeoIndexByUuid(const uint8_t uuid[16]);
int32_t rmGeoStarIndex(uint32_t geoIndex);                // matching star row, or -1

// World basemap (RWLD). rings are u16 x,y pairs; y is already 0..0.5 (2:1 aspect).
typedef struct { const uint16_t *xy; uint16_t n; } RmWorldRing;
int rmWorldCountryCount(void);
int rmWorldAdminCount(void);          // state/province lines
int rmWorldCountryRings(int country, RmWorldRing *out, int maxn);
int rmWorldAdminRings(int line, RmWorldRing *out, int maxn);
// bounding box of a country in 0..1 x, 0..0.5 y; 0 if unknown
int rmWorldCountryBBox(int country, float *minx, float *miny, float *maxx, float *maxy);

uint32_t rmStarSetHash(void);                     // 0 if the file has no stamp
uint32_t rmNeighSetHash(void);
int rmNeighLoaded(void);
int rmNeighK(void);
// Neighbours of a star row (precomputed tag+vector mix). Returns count, 0 if none.
int rmNeighAt(uint32_t starIndex, int32_t *out, int maxn);
int rmSoundSeedCount(void);                       // profiles in sound.bin (optional)

#ifdef __cplusplus
}
#endif
