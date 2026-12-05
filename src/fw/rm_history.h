#pragma once
#include "rm_fmt.h"
#ifdef __cplusplus
extern "C" {
#endif
int rmHistoryLoad(const char *path);          // 0 ok (missing file is empty/ok)
int rmHistorySave(const char *path);          // 0 ok
int rmHistoryCount(void);
const RmHistRec *rmHistoryAt(int i);          // 0 = most recently played
const RmHistRec *rmHistoryByUuid(const uint8_t uuid[16]);
// Add listen seconds (s10 = tenths). play=1 increments n; ended_short sets a skip if s10 < 100.
void rmHistoryNote(const uint8_t uuid[16], uint32_t add_s10, int is_play, int ended_short, uint32_t unix_t);
void rmHistorySetHeart(const uint8_t uuid[16], int on);
int rmHistoryHeart(const uint8_t uuid[16]);
int rmHistoryDirty(void);
// Fill out[] with up to max recs: hearts first (recent), then recent listens. Returns count.
int rmHistoryListLiked(const RmHistRec **out, int max);
int rmHistoryListRecent(const RmHistRec **out, int max);
#ifdef __cplusplus
}
#endif
