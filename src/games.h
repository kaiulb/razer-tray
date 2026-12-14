/* games.h - game detection from the NVIDIA driver profile database (DRS).
 *
 * games_sync(): at start-up, compare the DRS file timestamp with the cached list. Unchanged: load the
 * cache (no NVAPI). Changed: read DRS, log only the delta (added/removed exe names), rewrite the cache.
 * games_scan(): find a running game (exe name in DRS list or games_add, not denied, not under %WINDIR%).
 */
#pragma once
#include <windows.h>

typedef void (*games_log_fn)(const char *fmt, ...);

/* cache: UTF-8 text file; add/ignore: comma separated exe names from the ini (may be NULL).
 * Returns the number of DRS exe names in memory, <0 if neither DRS nor cache is available. */
int games_sync(const wchar_t *cache, const wchar_t *add_csv, const wchar_t *ignore_csv, games_log_fn log);

/* Returns 1 and the exe name (lowercase) of the first running game, 0 if none. */
int games_scan(char *name, int cap);

int games_count(void);
