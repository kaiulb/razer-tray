/* games.c - see games.h */
#include "games.h"
#include "nvdrs.h"
#include <tlhelp32.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

/* exe names that appear in DRS but are not games (system, launchers, browsers, tools, generic names) */
static const char *const DENY[] = {
    "explorer.exe", "svchost.exe", "dwm.exe", "dllhost.exe", "rundll32.exe", "conhost.exe", "cmd.exe",
    "powershell.exe", "pwsh.exe", "windowsterminal.exe", "wt.exe", "openconsole.exe", "notepad.exe", "mspaint.exe",
    "java.exe", "javaw.exe", "python.exe", "pythonw.exe", "node.exe",
    "launcher.exe", "update.exe", "updater.exe", "setup.exe", "crashreportclient.exe",
    "unitycrashhandler64.exe", "unitycrashhandler32.exe",
    "steam.exe", "steamwebhelper.exe", "epicgameslauncher.exe", "epicwebhelper.exe", "battle.net.exe",
    "galaxyclient.exe", "eadesktop.exe", "origin.exe", "upc.exe", "ubisoftconnect.exe",
    "riotclientservices.exe", "riotclientux.exe", "riot client.exe", "riotclientuxrender.exe", "riotclientcrashhandler.exe",
    "unrealcefsubprocess.exe", "uplaywebcore.exe", "galaxyclient helper.exe", "eabackgroundservice.exe",
    "easyanticheat.exe", "easyanticheat_eos.exe", "beservice.exe", "crashpad_handler.exe",
    "firefox.exe", "chrome.exe", "msedge.exe", "msedgewebview2.exe", "brave.exe", "opera.exe", "vivaldi.exe",
    "iexplore.exe",
    "winword.exe", "excel.exe", "powerpnt.exe", "outlook.exe", "onenote.exe", "teams.exe", "ms-teams.exe",
    "zoom.exe", "discord.exe", "slack.exe", "skype.exe", "telegram.exe", "whatsapp.exe", "signal.exe",
    "vlc.exe", "mpc-hc.exe", "mpc-hc64.exe", "mpc-be64.exe", "potplayermini64.exe", "spotify.exe", "wmplayer.exe",
    "blender.exe", "photoshop.exe", "afterfx.exe", "illustrator.exe", "resolve.exe", "code.exe", "devenv.exe",
    "obs64.exe", "obs32.exe",
    "msiafterburner.exe", "rtss.exe", "rtsshooksloader.exe", "rtsshooksloader64.exe", "encoderserver.exe",
    "encoderserver64.exe", "nvcontainer.exe", "nvdisplay.container.exe",
    "lockapp.exe", "searchhost.exe", "shellhost.exe", "startmenuexperiencehost.exe", "textinputhost.exe",
    "taskhostw.exe", "winlogon.exe", "wininit.exe",
};

static char **g_drs;   static int g_ndrs;      /* sorted DRS exe names */
static char **g_add;   static int g_nadd;      /* sorted user additions */
static char **g_deny;  static int g_ndeny;     /* sorted built-in + user ignores */

static void libs_init(const wchar_t *csv);

static int cmp_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static int has(char **v, int n, const char *s) { return n && bsearch(&s, v, n, sizeof *v, cmp_str) != NULL; }

typedef struct { char **v; int n, cap; } vec;

static void vpush(vec *x, const char *s)
{
    if (x->n == x->cap) {
        x->cap = x->cap ? x->cap * 2 : 1024;
        x->v = realloc(x->v, sizeof *x->v * x->cap);
    }
    x->v[x->n++] = _strdup(s);
}

static void vsort_unique(vec *x)
{
    if (!x->n) return;
    qsort(x->v, x->n, sizeof *x->v, cmp_str);
    int w = 1;
    for (int r = 1; r < x->n; r++) {
        if (strcmp(x->v[r], x->v[w - 1])) x->v[w++] = x->v[r];
        else free(x->v[r]);
    }
    x->n = w;
}

static void vfree(vec *x) { for (int i = 0; i < x->n; i++) free(x->v[i]); free(x->v); x->v = NULL; x->n = x->cap = 0; }

/* basename, lowercase, UTF-8; returns 0 unless it ends in .exe */
static int exe_key(const wchar_t *w, char *out, int cap)
{
    const wchar_t *b = w;
    for (const wchar_t *p = w; *p; p++) if (*p == L'\\' || *p == L'/') b = p + 1;
    int n = WideCharToMultiByte(CP_UTF8, 0, b, -1, out, cap, NULL, NULL);
    if (n <= 5) return 0;
    for (char *p = out; *p; p++) *p = (char)tolower((unsigned char)*p);
    size_t len = strlen(out);
    return len > 4 && !strcmp(out + len - 4, ".exe");
}

static void drs_cb(const nvdrs_app *a, void *ctx)
{
    char k[512];
    if (!a->is_metro && exe_key(a->exe, k, sizeof k)) vpush((vec *)ctx, k);
}

static void csv_into(vec *x, const wchar_t *csv)
{
    if (!csv) return;
    wchar_t buf[2048];
    wcsncpy(buf, csv, 2047);
    buf[2047] = 0;
    wchar_t *ctx = NULL;
    for (wchar_t *t = wcstok(buf, L",; ", &ctx); t; t = wcstok(NULL, L",; ", &ctx)) {
        char k[512];
        if (exe_key(t, k, sizeof k)) vpush(x, k);
    }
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
static int cache_read(const wchar_t *path, vec *out, unsigned long long *stamp)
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
        if (line[0] && line[0] != '#') vpush(out, line);
    }
    fclose(f);
    vsort_unique(out);
    return 1;
}

static void cache_write(const wchar_t *path, const vec *v, unsigned long long stamp)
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
    libs_init(paths_csv);
    vec old = {0}, cur = {0}, add = {0}, deny = {0};
    unsigned long long stamp = drs_stamp(), cached_stamp = 0;
    int have_cache = cache_read(cache, &old, &cached_stamp);

    if (have_cache && stamp && stamp == cached_stamp) {
        cur = old;
        old = (vec){0};
        log("games: NVIDIA list unchanged since last start, %d exe names (cache)", cur.n);
    } else {
        int rc = nvdrs_enum(drs_cb, &cur);
        if (rc < 0) {
            log("games: NVIDIA DRS not readable (%d), using cache (%d names)", rc, old.n);
            vfree(&cur);
            cur = old;
            old = (vec){0};
        } else {
            vsort_unique(&cur);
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
    vfree(&old);

    for (size_t k = 0; k < sizeof DENY / sizeof *DENY; k++) vpush(&deny, DENY[k]);
    csv_into(&deny, ignore_csv);
    csv_into(&add, add_csv);
    vsort_unique(&deny);
    vsort_unique(&add);

    for (int k = 0; k < g_ndrs; k++) free(g_drs[k]);
    for (int k = 0; k < g_nadd; k++) free(g_add[k]);
    for (int k = 0; k < g_ndeny; k++) free(g_deny[k]);
    free(g_drs); free(g_add); free(g_deny);
    g_drs = cur.v;   g_ndrs = cur.n;
    g_add = add.v;   g_nadd = add.n;
    g_deny = deny.v; g_ndeny = deny.n;
    return (g_ndrs || g_nadd) ? g_ndrs : -1;
}

int games_count(void) { return g_ndrs; }

/* Programs in these folders count as games without being in NVIDIA's list (indie games, new releases).
 * Matched case-insensitively anywhere in the image path; more via the ini ([games] paths=). */
static const wchar_t *const LIB_DEFAULT[] = {
    L"\\steamapps\\common\\", L"\\epic games\\", L"\\gog galaxy\\games\\", L"\\gog games\\",
    L"\\xboxgames\\", L"\\ea games\\", L"\\ubisoft game launcher\\games\\", L"\\riot games\\",
};
/* launchers and installers that live inside those folders are not games */
static const wchar_t *const LIB_EXCLUDE[] = {
    L"\\riot games\\riot client\\", L"\\epic games\\launcher\\", L"\\steamapps\\common\\steamworks shared\\",
    L"\\steamapps\\common\\steam controller configs\\",
};
static wchar_t g_lib[32][160];
static int g_nlib;

static void lib_add(const wchar_t *m)
{
    if (g_nlib >= 32 || !*m) return;
    size_t n = wcslen(m);
    if (n > 150) return;
    wcscpy(g_lib[g_nlib], m);
    for (wchar_t *c = g_lib[g_nlib]; *c; c++) { *c = towlower(*c); if (*c == L'/') *c = L'\\'; }
    if (g_lib[g_nlib][n - 1] != L'\\') wcscat(g_lib[g_nlib], L"\\");
    g_nlib++;
}

static void libs_init(const wchar_t *csv)
{
    g_nlib = 0;
    for (size_t i = 0; i < sizeof LIB_DEFAULT / sizeof *LIB_DEFAULT; i++) lib_add(LIB_DEFAULT[i]);
    if (!csv) return;
    wchar_t buf[1024], *ctx = NULL;
    wcsncpy(buf, csv, 1023);
    buf[1023] = 0;
    for (wchar_t *t = wcstok(buf, L",;", &ctx); t; t = wcstok(NULL, L",;", &ctx)) {
        while (*t == L' ' || *t == L'\t') t++;
        size_t n = wcslen(t);
        while (n && (t[n - 1] == L' ' || t[n - 1] == L'\t')) t[--n] = 0;
        lib_add(t);
    }
}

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
            for (wchar_t *c = path; *c; c++) *c = towlower(*c);
            for (int i = 0; i < g_nlib; i++) if (wcsstr(path, g_lib[i])) { flags |= P_LIB; break; }
            for (size_t i = 0; i < sizeof LIB_EXCLUDE / sizeof *LIB_EXCLUDE; i++)
                if (wcsstr(path, LIB_EXCLUDE[i])) flags &= ~P_LIB;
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
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe = { .dwSize = sizeof pe };
    DWORD mysess = 0, sess;
    ProcessIdToSessionId(GetCurrentProcessId(), &mysess);
    int found = 0;
    for (BOOL ok = Process32FirstW(snap, &pe); ok && !found; ok = Process32NextW(snap, &pe)) {
        char k[512];
        const char *reason;
        if (!exe_key(pe.szExeFile, k, sizeof k)) continue;
        if (!(flags & GS_ANY_SESSION) && (!ProcessIdToSessionId(pe.th32ProcessID, &sess) || sess != mysess)) continue;
        if (has(g_add, g_nadd, k)) {
            reason = "your add list";                  /* counts even without a window */
        } else {
            if (has(g_deny, g_ndeny, k)) continue;
            int drs = has(g_drs, g_ndrs, k);
            int pf = path_flags(pe.th32ProcessID, k);
            if (!(pf & P_OK) || !(drs || (pf & P_LIB))) continue;
            if (!(flags & GS_NO_WINDOW) && !has_window(pe.th32ProcessID)) continue;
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
        if (!exe_key(pe.szExeFile, k, sizeof k)) continue;
        int add = has(g_add, g_nadd, k), deny = has(g_deny, g_ndeny, k), drs = has(g_drs, g_ndrs, k);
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
