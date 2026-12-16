/* games.c - see games.h */
#include "games.h"
#include "nvdrs.h"
#include "gamelist.h"
#include <tlhelp32.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static gl_list g_drs;     /* sorted DRS exe names */
static gl_list g_add;     /* sorted user additions */
static gl_list g_deny;    /* sorted built-in + user ignores */

static void drs_cb(const nvdrs_app *a, void *ctx)
{
    char k[512];
    if (!a->is_metro && gl_exe_key(a->exe, k, sizeof k)) gl_push((gl_list *)ctx, k);
}

static unsigned long long drs_stamp(void)
{
    wchar_t path[MAX_PATH];
    if (!GetEnvironmentVariableW(L"ProgramData", path, MAX_PATH)) wcscpy(path, L"C:\\ProgramData");
    wcscat(path, L"\\NVIDIA Corporation\\Drs\\nvdrsdb0.bin");
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &fa)) return 0;
    return ((unsigned long long)fa.ftLastWriteTime.dwHighDateTime << 32) | fa.ftLastWriteTime.dwLowDateTime;
}

/* cache: "# razer-tray nvidia games drs=<hex> count=<n>" then one name per line */
static int cache_read(const wchar_t *path, gl_list *out, unsigned long long *stamp)
{
    FILE *f = _wfopen(path, L"rb");
    if (!f) return 0;
    char line[600];
    *stamp = 0;
    if (fgets(line, sizeof line, f)) {
        const char *p = strstr(line, "drs=");
        if (p) *stamp = strtoull(p + 4, NULL, 16);
    }
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0] && line[0] != '#') gl_push(out, line);
    }
    fclose(f);
    gl_sort_unique(out);
    return 1;
}

static void cache_write(const wchar_t *path, const gl_list *v, unsigned long long stamp)
{
    wchar_t tmp[MAX_PATH + 8];
    swprintf(tmp, MAX_PATH + 8, L"%ls.tmp", path);
    FILE *f = _wfopen(tmp, L"wb");
    if (!f) return;
    fprintf(f, "# razer-tray nvidia games drs=%llx count=%d\n", stamp, v->n);
    for (int i = 0; i < v->n; i++) fprintf(f, "%s\n", v->v[i]);
    fclose(f);
    MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING);
}

int games_sync(const wchar_t *cache, const wchar_t *add_csv, const wchar_t *ignore_csv,
               const wchar_t *paths_csv, games_log_fn log)
{
    gl_libs_init(paths_csv);
    gl_list old = {0}, cur = {0}, add = {0}, deny = {0};
    unsigned long long stamp = drs_stamp(), cached_stamp = 0;
    int have_cache = cache_read(cache, &old, &cached_stamp);

    if (have_cache && stamp && stamp == cached_stamp) {
        cur = old;
        old = (gl_list){0};
        log("games: NVIDIA list unchanged since last start, %d exe names (cache)", cur.n);
    } else {
        int rc = nvdrs_enum(drs_cb, &cur);
        if (rc < 0) {
            log("games: NVIDIA DRS not readable (%d), using cache (%d names)", rc, old.n);
            gl_free(&cur);
            cur = old;
            old = (gl_list){0};
        } else {
            gl_sort_unique(&cur);
            /* delta against the previous list: merge walk over two sorted vectors */
            int added = 0, removed = 0, shown = 0, i = 0, j = 0;
            char sample[400] = "";
            while (i < old.n || j < cur.n) {
                int c = i >= old.n ? 1 : j >= cur.n ? -1 : strcmp(old.v[i], cur.v[j]);
                if (c == 0) { i++; j++; continue; }
                if (c < 0) { removed++; i++; continue; }
                added++;
                if (have_cache && shown < 8 && strlen(sample) + strlen(cur.v[j]) + 2 < sizeof sample) {
                    strcat(sample, " ");
                    strcat(sample, cur.v[j]);
                    shown++;
                }
                j++;
            }
            if (have_cache) log("games: NVIDIA list changed: +%d -%d, now %d exe names%s%s", added, removed, cur.n,
                                shown ? "; new:" : "", sample);
            else log("games: NVIDIA list imported: %d exe names", cur.n);
            cache_write(cache, &cur, stamp);
        }
    }
    gl_free(&old);

    gl_add_deny(&deny);
    gl_add_csv(&deny, ignore_csv);
    gl_add_csv(&add, add_csv);
    gl_sort_unique(&deny);
    gl_sort_unique(&add);

    gl_free(&g_drs);
    gl_free(&g_add);
    gl_free(&g_deny);
    g_drs = cur;
    g_add = add;
    g_deny = deny;
    return (g_drs.n || g_add.n) ? g_drs.n : -1;
}

int games_count(void) { return g_drs.n; }

/* per-process facts from the image path, cached by pid + exe key (catches pid reuse) */
enum { P_OK = 1, P_LIB = 2 };
static struct { DWORD pid; char key[64]; int flags; } g_seen[256];

/* P_OK: runs outside %WINDIR% and the user may open it (SYSTEM, protected and other users'
 * processes are never games). P_LIB: lives in a game library folder. */
static int path_flags(DWORD pid, const char *key)
{
    for (int i = 0; i < 256; i++)
        if (g_seen[i].pid == pid && !strncmp(g_seen[i].key, key, sizeof g_seen[i].key - 1)) return g_seen[i].flags;
    int flags = 0;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (h) {
        wchar_t path[MAX_PATH], win[MAX_PATH];
        DWORD n = MAX_PATH;
        if (QueryFullProcessImageNameW(h, 0, path, &n) && GetWindowsDirectoryW(win, MAX_PATH)) {
            size_t wl = wcslen(win);
            if (!(!_wcsnicmp(path, win, wl) && path[wl] == L'\\')) flags |= P_OK;
            if (gl_in_lib(path)) flags |= P_LIB;
        }
        CloseHandle(h);
    }
    static int next;
    g_seen[next].pid = pid;
    snprintf(g_seen[next].key, sizeof g_seen[next].key, "%.63s", key);
    g_seen[next].flags = flags;
    next = (next + 1) % 256;
    return flags;
}

/* Games own a visible top-level window (minimized counts); background helpers that NVIDIA also
 * lists (overlay hook loaders, crash handlers, updaters) have none. */
typedef struct { DWORD pid; int found; } wfind;

static BOOL CALLBACK wnd_cb(HWND h, LPARAM lp)
{
    wfind *w = (wfind *)lp;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != w->pid || !IsWindowVisible(h) || GetWindow(h, GW_OWNER)) return TRUE;
    if (GetWindowLongW(h, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return TRUE;
    RECT r;
    if (IsIconic(h) || (GetWindowRect(h, &r) && r.right - r.left >= 320 && r.bottom - r.top >= 200)) {
        w->found = 1;
        return FALSE;
    }
    return TRUE;
}

static int has_window(DWORD pid)
{
    wfind w = { pid, 0 };
    EnumWindows(wnd_cb, (LPARAM)&w);
    return w.found;
}

int games_scan_ex(char *name, int cap, const char **why, int flags)
{
    DWORD fg = 0;   /* GS_FOREGROUND: only the process that owns the foreground window */
    if (flags & GS_FOREGROUND) {
        HWND w = GetForegroundWindow();
        if (!w || !GetWindowThreadProcessId(w, &fg) || !fg) return 0;
    }
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe = { .dwSize = sizeof pe };
    DWORD mysess = 0, sess;
    ProcessIdToSessionId(GetCurrentProcessId(), &mysess);
    int found = 0;
    for (BOOL ok = Process32FirstW(snap, &pe); ok && !found; ok = Process32NextW(snap, &pe)) {
        char k[512];
        const char *reason;
        if (fg && pe.th32ProcessID != fg) continue;
        if (!gl_exe_key(pe.szExeFile, k, sizeof k)) continue;
        if (!(flags & GS_ANY_SESSION) && (!ProcessIdToSessionId(pe.th32ProcessID, &sess) || sess != mysess)) continue;
        if (gl_has(&g_add, k)) {
            reason = "your add list";                  /* counts even without a window */
        } else {
            if (gl_has(&g_deny, k)) continue;
            int drs = gl_has(&g_drs, k);
            int pf = path_flags(pe.th32ProcessID, k);
            if (!(pf & P_OK) || !(drs || (pf & P_LIB))) continue;
            if (!(flags & (GS_NO_WINDOW | GS_FOREGROUND)) && !has_window(pe.th32ProcessID)) continue;
            reason = drs ? "NVIDIA list" : "game folder";
        }
        snprintf(name, cap, "%s", k);
        if (why) *why = reason;
        found = 1;
    }
    CloseHandle(snap);
    return found;
}

int games_scan(char *name, int cap) { return games_scan_ex(name, cap, NULL, 0); }

/* Diagnostics: one line per process that matches by name or folder, with every check. */
void games_explain(void (*out)(const char *line))
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe = { .dwSize = sizeof pe };
    DWORD mysess = 0, sess = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &mysess);
    char line[400];
    snprintf(line, sizeof line, "%-32s %6s %4s %4s %5s %4s %4s %6s  (this session: %lu)",
             "exe", "pid", "sess", "deny", "nvlst", "fold", "path", "window", (unsigned long)mysess);
    out(line);
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        char k[512];
        if (!gl_exe_key(pe.szExeFile, k, sizeof k)) continue;
        int add = gl_has(&g_add, k), deny = gl_has(&g_deny, k), drs = gl_has(&g_drs, k);
        int pf = path_flags(pe.th32ProcessID, k);
        if (!add && !drs && !(pf & P_LIB)) continue;
        ProcessIdToSessionId(pe.th32ProcessID, &sess);
        int win = has_window(pe.th32ProcessID);
        snprintf(line, sizeof line, "%-32.32s %6lu %4lu %4s %5s %4s %4s %6s%s", k, (unsigned long)pe.th32ProcessID,
                 (unsigned long)sess, deny ? "yes" : "-", drs ? "yes" : "-", (pf & P_LIB) ? "yes" : "-",
                 (pf & P_OK) ? "ok" : "no", win ? "yes" : "-", add ? "  (add list)" : "");
        out(line);
    }
    CloseHandle(snap);
}
