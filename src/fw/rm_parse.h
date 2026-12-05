#pragma once
#include "rm_fmt.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    char generated[28];
    uint16_t n[2];
    RmTrendItem item[2][RM_TREND_MAX];
} RmTrending;
int rmParseTrending(const char *json, RmTrending *out);
int rmParseFlagged(const char *json, char uuids[][40], int maxn);
#ifdef __cplusplus
}
#endif
