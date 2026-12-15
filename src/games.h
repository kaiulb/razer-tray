/* games.h - game detection from the NVIDIA driver profile database (DRS).
 *
 * games_sync(): at start-up, compare the DRS file timestamp with the cached list. Unchanged: load the
 * cache (no NVAPI). Changed: read DRS, log only the delta (added/removed exe names), rewrite the cache.
 * games_scan(): find a running game: exe in the DRS list or in a game library folder (Steam, Epic, GOG,
 * Xbox, EA, Ubisoft, Riot + ini paths) or in games_add; not denied, not under %WINDIR%, visible window.
 * Name lists and folder rules: gamelist.c.
 */
#pragma once
#include <windows.h>

typedef void (*games_log_fn)(const char *fmt, ...);

/* cache: UTF-8 text file; add/ignore: comma separated exe names; paths: extra game folders (may be NULL).
 * Returns the number of DRS exe names in memory, <0 if neither DRS nor cache is available. */
int games_sync(const wchar_t *cache, const wchar_t *add_csv, const wchar_t *ignore_csv,
               const wchar_t *paths_csv, games_log_fn log);

/* Returns 1 and the exe name (lowercase) of the first running game, 0 if none.
 * why (optional) receives the rule that matched: "NVIDIA list", "game folder" or "your add list". */
enum {
    GS_ANY_SESSION = 1, GS_NO_WINDOW = 2,   /* diagnostics from another session (razerctl over SSH) */
    GS_FOREGROUND = 4,                      /* only a game that owns the foreground window */
};
int games_scan_ex(char *name, int cap, const char **why, int flags);
int games_scan(char *name, int cap);

/* diagnostics: every process matching by name or folder, with each check */
void games_explain(void (*out)(const char *line));

int games_count(void);
