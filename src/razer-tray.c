/* razer-tray - tiny replacement for Razer Synapse:
 *   - every Razer device with a control interface is found automatically and probed for features
 *   - tray icon: main mouse battery (colour + bar) and live polling rate (text)
 *   - keyboards: static white; mice: lighting off (both stored on the device)
 *   - polling rates per device kind: desktop rate (stored) and in-game rate (live slot where supported)
 *   - game detection from the NVIDIA driver profile list (delta-synced at start) and game folders
 * Device I/O runs on a worker thread; the UI thread draws, scans processes and handles the menu.
 * Settings: %APPDATA%\RazerTray\razer-tray.ini, log: razer-tray.log, game cache: nvidia-games.txt
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <dbt.h>
#include <stdio.h>
#include <wchar.h>
#include <stdarg.h>
#include "razer.h"
#include "games.h"
#include "icon.h"
#include "version.h"
#include <tlhelp32.h>

#define APP_TITLE   L"Razer Tray"
#define RUN_VALUE   L"RazerTray"
#define WM_TRAY     (WM_APP + 1)
#define WM_DONE     (WM_APP + 2)

enum { TIMER_POLL = 1, TIMER_APPLY = 2, TIMER_GAMES = 3, TIMER_PROMOTE = 4 };
enum {
    ID_M_DESK = 100, ID_M_GAME = 120, ID_K_DESK = 140, ID_K_GAME = 160,
    ID_WHITE = 300, ID_BOOST, ID_REFRESH, ID_AUTOSTART, ID_SETTINGS, ID_EXIT,
    ID_IT_BATT, ID_IT_MOUSE, ID_IT_KBD, ID_MOUSE_OFF,
    ID_STAGE = 400, ID_DPI = 420
};
enum { ICON_TEXT_BATTERY = 0, ICON_TEXT_MOUSE = 1, ICON_TEXT_KBD = 2 };
enum { JOB_REFRESH = 1, JOB_APPLY = 2, JOB_QUIT = 4 };

static const int RATES[] = { 125, 500, 1000, 2000, 4000, 8000 };
static const int DPI_PRESETS[] = { 400, 800, 1200, 1600, 3200, 6400 };   /* mice without DPI stages */
#define NDPI ((int)(sizeof DPI_PRESETS / sizeof *DPI_PRESETS))
#define NRATES ((int)(sizeof RATES / sizeof *RATES))

static struct {
    volatile LONG mouse_hz, kbd_hz;            /* desktop rates (stored); -1 = adopt the device's value */
    volatile LONG mouse_game_hz, kbd_game_hz;  /* in-game rates (live slot where supported) */
    volatile LONG boost, white, bright_pct, mouse_off;
    int interval_s, low_pct, scan_s;
    int icon_text;                             /* icon text: 1 mouse rate, 2 keyboard rate, 0 battery % */
    int icon_bar;                              /* battery level bar under the text */
    volatile LONG mouse_dpi;                   /* mice without stages: DPI to keep, 0 = leave */
    WCHAR mouse_stages[128];                   /* e.g. "400,800,1600,3200,6400", empty = leave */
    WCHAR games_add[1024], games_ignore[1024], games_paths[1024];
} cfg;

/* what the UI shows per device */
typedef struct {
    char name[64];
    rz_kind kind;
    int probed, asleep, has_batt, batt, charging, poll, hz, lights;   /* batt -1 = never read, hz 0 = unknown */
    int dpi, st_n, st_active, st_x[RZ_MAX_STAGES];                    /* dpi 0 = unknown, st_n 0 = no stages */
} dev_view;

typedef struct {
    int n;
    dev_view dev[RZ_MAX_DEV];
    int mouse, kbd;                  /* main mouse / keyboard index, -1 = none */
    unsigned mouse_rates, kbd_rates; /* bit i = RATES[i] offered by a device of that kind */
    WCHAR msg[256];
    int msg_warn;
} snap_t;

static CRITICAL_SECTION g_cs;
static snap_t g_snap = { .mouse = -1, .kbd = -1 };
static HANDLE g_wake, g_thread;
static volatile LONG g_jobs, g_game_active, g_synapse;   /* g_synapse: Razer Synapse is running */
static volatile LONG g_req_stage;                        /* DPI stage picked in the menu (1-based), 0 = none */
static char g_game[128];
static HWND g_hwnd;
static NOTIFYICONDATAW g_nid;
static UINT g_taskbar_created;
static WCHAR g_ini[MAX_PATH], g_log[MAX_PATH], g_cache[MAX_PATH], g_exe[MAX_PATH];
static int g_low_warned, g_games_n;

/* ---------------------------------------------------------------- log + ini */

static void tlog(const char *fmt, ...)
{
    FILE *f = _wfopen(g_log, L"a");
    if (!f) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    fprintf(f, "%04d-%02d-%02d %02d:%02d:%02d ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

static void paths_init(void)
{
    WCHAR dir[MAX_PATH];
    if (!GetEnvironmentVariableW(L"APPDATA", dir, MAX_PATH)) wcscpy(dir, L".");
    wcscat(dir, L"\\RazerTray");
    CreateDirectoryW(dir, NULL);
    swprintf(g_ini, MAX_PATH, L"%ls\\razer-tray.ini", dir);
    swprintf(g_log, MAX_PATH, L"%ls\\razer-tray.log", dir);
    swprintf(g_cache, MAX_PATH, L"%ls\\nvidia-games.txt", dir);
    GetModuleFileNameW(NULL, g_exe, MAX_PATH);
    WIN32_FILE_ATTRIBUTE_DATA fa;              /* keep the log small */
    if (GetFileAttributesExW(g_log, GetFileExInfoStandard, &fa) && fa.nFileSizeLow > 256 * 1024) DeleteFileW(g_log);
}

static int ini_int(const WCHAR *key, int def) { return (int)GetPrivateProfileIntW(L"settings", key, def, g_ini); }
static void ini_put(const WCHAR *key, int v)
{
    WCHAR b[16];
    swprintf(b, 16, L"%d", v);
    WritePrivateProfileStringW(L"settings", key, b, g_ini);
}

static void cfg_load(void)
{
    cfg.mouse_hz      = ini_int(L"mouse_hz", -1);
    cfg.kbd_hz        = ini_int(L"keyboard_hz", -1);
    cfg.mouse_game_hz = ini_int(L"mouse_game_hz", 4000);
    cfg.kbd_game_hz   = ini_int(L"keyboard_game_hz", 4000);
    cfg.boost         = ini_int(L"game_boost", 0);
    cfg.white         = ini_int(L"keyboard_static_white", 0);
    cfg.bright_pct    = ini_int(L"keyboard_brightness", 100);
    cfg.mouse_off     = ini_int(L"mouse_lighting_off", 0);
    cfg.interval_s    = ini_int(L"battery_interval_s", 60);
    cfg.low_pct       = ini_int(L"low_battery_pct", 15);
    cfg.scan_s        = ini_int(L"game_scan_s", 3);
    cfg.icon_text     = ini_int(L"icon_text", ICON_TEXT_MOUSE);
    cfg.icon_bar      = ini_int(L"icon_battery_bar", 1);
    cfg.mouse_dpi     = ini_int(L"mouse_dpi", 0);
    GetPrivateProfileStringW(L"settings", L"mouse_dpi_stages", L"", cfg.mouse_stages, 128, g_ini);
    GetPrivateProfileStringW(L"games", L"add", L"", cfg.games_add, 1024, g_ini);
    GetPrivateProfileStringW(L"games", L"ignore", L"", cfg.games_ignore, 1024, g_ini);
    GetPrivateProfileStringW(L"games", L"paths", L"", cfg.games_paths, 1024, g_ini);
    if (cfg.interval_s < 10) cfg.interval_s = 10;
    if (cfg.scan_s < 1) cfg.scan_s = 1;
    if (cfg.bright_pct < 0 || cfg.bright_pct > 100) cfg.bright_pct = 100;
}

static void cfg_save(void)
{
    ini_put(L"mouse_hz", cfg.mouse_hz);
    ini_put(L"keyboard_hz", cfg.kbd_hz);
    ini_put(L"mouse_game_hz", cfg.mouse_game_hz);
    ini_put(L"keyboard_game_hz", cfg.kbd_game_hz);
    ini_put(L"game_boost", cfg.boost);
    ini_put(L"keyboard_static_white", cfg.white);
    ini_put(L"keyboard_brightness", cfg.bright_pct);
    ini_put(L"mouse_lighting_off", cfg.mouse_off);
    ini_put(L"battery_interval_s", cfg.interval_s);
    ini_put(L"low_battery_pct", cfg.low_pct);
    ini_put(L"game_scan_s", cfg.scan_s);
    ini_put(L"icon_text", cfg.icon_text);
    ini_put(L"icon_battery_bar", cfg.icon_bar);
    ini_put(L"mouse_dpi", cfg.mouse_dpi);
    WritePrivateProfileStringW(L"settings", L"mouse_dpi_stages", cfg.mouse_stages, g_ini);
    WritePrivateProfileStringW(L"games", L"add", cfg.games_add, g_ini);
    WritePrivateProfileStringW(L"games", L"ignore", cfg.games_ignore, g_ini);
    WritePrivateProfileStringW(L"games", L"paths", cfg.games_paths, g_ini);
}

static void games_reload(void)
{
    g_games_n = games_sync(g_cache, cfg.games_add, cfg.games_ignore, cfg.games_paths, tlog);
}

/* ---------------------------------------------------------------- worker */

static void set_msg(snap_t *s, int warn, const WCHAR *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vswprintf(s->msg, 256, fmt, ap);
    va_end(ap);
    s->msg_warn = warn;
}

static LONG desktop_hz(rz_kind k) { return k == RZ_MOUSE ? cfg.mouse_hz : k == RZ_KEYBOARD ? cfg.kbd_hz : 0; }

static int desired_live(rz_kind k)
{
    LONG desk = desktop_hz(k), game = k == RZ_MOUSE ? cfg.mouse_game_hz : k == RZ_KEYBOARD ? cfg.kbd_game_hz : 0;
    return (int)(g_game_active && cfg.boost && game > 0 ? game : desk);
}

/* "400,800,1600" -> up to RZ_MAX_STAGES values (100..65535); returns the count */
static int parse_stages(const WCHAR *csv, int *out)
{
    WCHAR buf[128], *ctx = NULL;
    int n = 0;
    wcsncpy(buf, csv, 127);
    buf[127] = 0;
    for (WCHAR *tok = wcstok(buf, L",; ", &ctx); tok && n < RZ_MAX_STAGES; tok = wcstok(NULL, L",; ", &ctx)) {
        int v = _wtoi(tok);
        if (v >= 100 && v <= 65535) out[n++] = v;
    }
    return n;
}

/* One-time setup per device connection: normal mode, lighting, stored desktop rate.
 * Returns 1 when done (success or permanent error), 0 to retry later (wireless device asleep). */
static int setup_device(const rz_dev *d, snap_t *s)
{
    int rc, mode = -1, changed = 0, applied = 0, any = 0;
    if (d->caps.has_mode) {
        if ((rc = rz_get_mode(d, &mode)) == RZ_ST_TIMEOUT) return 0;
        if (rc == RZ_OK && mode != 0) {          /* Synapse leaves devices in driver mode */
            rc = rz_set_mode(d, 0);
            tlog("%s: device mode %d -> 0: %s", d->name, mode, rz_strerr(rc));
        }
    }
    if (rz_has_lighting(d)) {
        rc = RZ_OK;
        if (d->kind == RZ_KEYBOARD && cfg.white) {
            rc = rz_ensure_static(d, 255, 255, 255, cfg.bright_pct * 255 / 100, &changed);
            if (changed) { tlog("%s: static white %ld%% applied", d->name, cfg.bright_pct); any = 1; }
        } else if (d->kind == RZ_MOUSE && cfg.mouse_off) {
            rc = rz_ensure_off(d, &changed);
            if (changed) { tlog("%s: lighting switched off", d->name); any = 1; }
        }
        if (rc == RZ_ST_TIMEOUT) return 0;
        if (rc != RZ_OK) set_msg(s, 1, L"%hs: lighting failed: %hs", d->name, rz_strerr(rc));
    }
    if (d->kind == RZ_MOUSE) {
        int want[RZ_MAX_STAGES], nw = parse_stages(cfg.mouse_stages, want);
        if (nw > 0 && d->caps.stages) {
            rz_stages st;
            if ((rc = rz_get_stages(d, RZ_POLL_STORED, &st)) == RZ_ST_TIMEOUT) return 0;
            int same = rc == RZ_OK && st.n == nw;
            for (int i = 0; same && i < nw; i++) same = st.x[i] == want[i] && st.y[i] == want[i];
            if (!same) {   /* keep the stage the DPI button selected, if it still exists */
                rz_stages ns = { .active = rc == RZ_OK && st.active >= 1 && st.active <= nw ? st.active : 1, .n = nw };
                for (int i = 0; i < nw; i++) { ns.id[i] = (uint8_t)(i + 1); ns.x[i] = ns.y[i] = (uint16_t)want[i]; }
                rc = rz_set_stages(d, RZ_POLL_STORED, &ns);
                if (rc == RZ_OK && d->caps.dpi) rz_set_dpi(d, RZ_POLL_STORED, want[ns.active - 1], want[ns.active - 1]);
                if (rc == RZ_OK) { tlog("%s: DPI stages -> %ls (active %d)", d->name, cfg.mouse_stages, ns.active); any = 1; }
                else set_msg(s, 1, L"%hs: DPI stages failed: %hs", d->name, rz_strerr(rc));
            }
        } else if (cfg.mouse_dpi > 0 && d->caps.dpi && !d->caps.stages) {
            int x = 0, y = 0;
            if ((rc = rz_get_dpi(d, RZ_POLL_STORED, &x, &y)) == RZ_ST_TIMEOUT) return 0;
            if (rc != RZ_OK || x != cfg.mouse_dpi || y != cfg.mouse_dpi) {
                rc = rz_set_dpi(d, RZ_POLL_STORED, (int)cfg.mouse_dpi, (int)cfg.mouse_dpi);
                if (rc == RZ_OK) { tlog("%s: DPI -> %ld", d->name, cfg.mouse_dpi); any = 1; }
                else set_msg(s, 1, L"%hs: DPI %ld failed: %hs", d->name, cfg.mouse_dpi, rz_strerr(rc));
            }
        }
    }
    LONG desk = desktop_hz(d->kind);
    if (desk > 0 && d->caps.poll) {
        rc = rz_ensure_poll(d, RZ_POLL_STORED, (int)desk, &changed, &applied);
        if (rc == RZ_ST_TIMEOUT) return 0;
        if (rc != RZ_OK) set_msg(s, 1, L"%hs: %ld Hz failed: %hs", d->name, desk, rz_strerr(rc));
        if (changed) { tlog("%s: desktop polling -> %d Hz%s", d->name, applied, applied != desk ? " (device limit)" : ""); any = 1; }
    }
    if (!any) tlog("%s: settings already in place", d->name);
    return 1;
}

/* Every cycle: live rate = in-game rate while a game runs, else desktop rate. Returns live Hz or 0. */
static int sync_live(const rz_dev *d, snap_t *s)
{
    int want = desired_live(d->kind), changed = 0, applied = 0, hz = 0;
    if (want > 0) {
        int rc = rz_ensure_poll(d, RZ_POLL_LIVE, want, &changed, &applied);
        if (rc == RZ_OK && changed)
            tlog("%s: live polling -> %d Hz (%s)", d->name, applied, g_game_active && cfg.boost ? g_game : "desktop");
        else if (rc != RZ_OK && rc != RZ_ST_TIMEOUT)
            set_msg(s, 1, L"%hs: %d Hz failed: %hs", d->name, want, rz_strerr(rc));
    }
    return rz_get_poll(d, RZ_POLL_LIVE, &hz) == RZ_OK ? hz : 0;
}

static unsigned rate_bits(const rz_dev *d)
{
    int r[8], n = rz_poll_rates(d, r, 8);
    unsigned bits = 0;
    for (int i = 0; i < n; i++) for (int k = 0; k < NRATES; k++) if (RATES[k] == r[i]) bits |= 1u << k;
    return bits;
}

static DWORD WINAPI worker(LPVOID unused)
{
    (void)unused;
    /* per-device state carried across cycles, matched by control-interface path */
    static rz_dev prev[RZ_MAX_DEV];
    static dev_view prev_view[RZ_MAX_DEV];
    static int prev_setup[RZ_MAX_DEV], prev_n;
    for (;;) {
        WaitForSingleObject(g_wake, INFINITE);
        LONG jobs = InterlockedExchange(&g_jobs, 0);
        if (jobs & JOB_QUIT) break;

        snap_t s = { .mouse = -1, .kbd = -1 };
        LONG req_stage = InterlockedExchange(&g_req_stage, 0);
        rz_dev cur[RZ_MAX_DEV];
        int setup[RZ_MAX_DEV] = {0}, n = rz_find(cur, RZ_MAX_DEV);
        s.n = n;

        for (int i = 0; i < n; i++) {
            rz_dev *d = &cur[i];
            dev_view *v = &s.dev[i];
            memset(v, 0, sizeof *v);
            v->batt = -1;
            for (int k = 0; k < prev_n; k++)
                if (!wcscmp(prev[k].path, d->path)) { d->caps = prev[k].caps; setup[i] = prev_setup[k]; *v = prev_view[k]; }
            if (jobs & JOB_APPLY) setup[i] = 0;
            snprintf(v->name, sizeof v->name, "%s", d->name);
            v->kind = d->kind;
            v->asleep = 0;

            if (!d->caps.probed && rz_probe(d) == RZ_ST_TIMEOUT) { v->asleep = 1; continue; }
            v->probed = 1;
            v->has_batt = d->caps.battery;
            v->poll = d->caps.poll;
            v->lights = rz_has_lighting(d);
            if (d->kind == RZ_MOUSE) s.mouse_rates |= rate_bits(d);
            if (d->kind == RZ_KEYBOARD) s.kbd_rates |= rate_bits(d);

            if (d->caps.battery) {
                int pct = -1, ch = 0, rc = rz_battery(d, &pct);
                if (rc == RZ_ST_TIMEOUT) { v->asleep = 1; continue; }   /* dongle cannot reach the device */
                if (rc == RZ_OK) { v->batt = pct; if (rz_charging(d, &ch) == RZ_OK) v->charging = ch; }
            }
            /* first run: adopt the rates the devices already use */
            int hz = 0;
            if (!g_synapse && d->caps.poll && desktop_hz(d->kind) < 0 && rz_get_poll(d, RZ_POLL_STORED, &hz) == RZ_OK && hz > 0) {
                if (d->kind == RZ_MOUSE) cfg.mouse_hz = hz;
                else if (d->kind == RZ_KEYBOARD) cfg.kbd_hz = hz;
            }
            if (g_synapse) {                         /* Synapse owns the devices: read only */
                setup[i] = 0;
                if (d->caps.poll && rz_get_poll(d, RZ_POLL_LIVE, &hz) == RZ_OK) v->hz = hz;
                continue;
            }
            if (!setup[i]) setup[i] = setup_device(d, &s);
            if (d->caps.poll) v->hz = sync_live(d, &s);

            if (d->kind == RZ_MOUSE && d->caps.stages) {
                rz_stages st;
                if (rz_get_stages(d, RZ_POLL_STORED, &st) == RZ_OK) {
                    if (req_stage > 0 && req_stage <= st.n && st.active != req_stage) {   /* one-shot, like the DPI button */
                        st.active = (int)req_stage;
                        int rc = rz_set_stages(d, RZ_POLL_STORED, &st);
                        if (rc == RZ_OK && d->caps.dpi) rz_set_dpi(d, RZ_POLL_STORED, st.x[st.active - 1], st.y[st.active - 1]);
                        tlog("%s: DPI stage %d (%d DPI): %s", d->name, st.active, st.x[st.active - 1], rz_strerr(rc));
                    }
                    v->st_n = st.n;
                    v->st_active = st.active;
                    for (int k = 0; k < st.n; k++) v->st_x[k] = st.x[k];
                }
            }
            if (d->caps.dpi) { int x = 0, y = 0; if (rz_get_dpi(d, RZ_POLL_STORED, &x, &y) == RZ_OK) v->dpi = x; }
        }

        /* main mouse: first one with a battery (awake preferred), else first mouse; main keyboard: first */
        for (int i = 0; i < n; i++) {
            if (s.dev[i].kind == RZ_KEYBOARD && s.kbd < 0) s.kbd = i;
            if (s.dev[i].kind != RZ_MOUSE) continue;
            if (s.mouse < 0) s.mouse = i;
            const dev_view *m = &s.dev[s.mouse], *c = &s.dev[i];
            int score_m = m->has_batt * 2 + !m->asleep, score_c = c->has_batt * 2 + !c->asleep;
            if (score_c > score_m) s.mouse = i;
        }

        memcpy(prev, cur, sizeof cur);
        memcpy(prev_view, s.dev, sizeof s.dev);
        memcpy(prev_setup, setup, sizeof setup);
        prev_n = n;

        EnterCriticalSection(&g_cs);
        g_snap = s;
        LeaveCriticalSection(&g_cs);
        PostMessageW(g_hwnd, WM_DONE, 0, 0);
    }
    return 0;
}

static void queue(LONG job)
{
    InterlockedOr(&g_jobs, job);
    SetEvent(g_wake);
}

/* ---------------------------------------------------------------- game watcher (UI thread) */

static void balloon(const WCHAR *title, const WCHAR *text, DWORD flags);

/* Synapse 4 (RazerAppEngine), Synapse 3 and Synapse 2 put devices into driver mode and rewrite
 * lighting and polling; with both running they fight. */
static int synapse_running(void)
{
    static const WCHAR *const names[] = { L"razerappengine.exe", L"razer synapse 3.exe", L"razer synapse service.exe",
                                          L"razer synapse.exe", L"rzsynapse.exe" };
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe = { .dwSize = sizeof pe };
    int found = 0;
    for (BOOL ok = Process32FirstW(snap, &pe); ok && !found; ok = Process32NextW(snap, &pe))
        for (size_t i = 0; i < sizeof names / sizeof *names; i++) if (!_wcsicmp(pe.szExeFile, names[i])) found = 1;
    CloseHandle(snap);
    return found;
}

static void synapse_tick(void)
{
    int now = synapse_running();
    if (now == (int)g_synapse) return;
    InterlockedExchange(&g_synapse, now);
    if (now) {
        tlog("Razer Synapse is running: device settings paused");
        balloon(APP_TITLE, L"Razer Synapse is running. razer-tray only shows status and leaves your devices alone until Synapse is closed.", NIIF_INFO);
        queue(JOB_REFRESH);
    } else {
        tlog("Razer Synapse closed: applying settings");
        queue(JOB_APPLY);
    }
}

static void game_tick(void)
{
    static int hits, misses;
    char name[128] = "";
    const char *why = "";
    int found = games_scan_ex(name, sizeof name, &why, 0);
    if (found) { hits++; misses = 0; } else { misses++; hits = 0; }
    if (!g_game_active && hits >= 2) {           /* two scans in a row: ignore short-lived processes */
        snprintf(g_game, sizeof g_game, "%s", name);
        InterlockedExchange(&g_game_active, 1);
        tlog("game started: %s (%s)", g_game, why);
        queue(JOB_REFRESH);
    } else if (g_game_active && misses >= 2) {
        tlog("game stopped: %s", g_game);
        InterlockedExchange(&g_game_active, 0);
        queue(JOB_REFRESH);
    }
}

/* ---------------------------------------------------------------- icon */

static const dev_view *main_mouse(const snap_t *s) { return s->mouse >= 0 ? &s->dev[s->mouse] : NULL; }
static const dev_view *main_kbd(const snap_t *s) { return s->kbd >= 0 ? &s->dev[s->kbd] : NULL; }

/* rate shown in the icon: the configured device, or the other one if it is missing */
static int icon_rate_hz(const snap_t *s)
{
    const dev_view *m = main_mouse(s), *k = main_kbd(s);
    int mh = m ? m->hz : 0, kh = k ? k->hz : 0;
    int hz = cfg.icon_text == ICON_TEXT_KBD ? kh : mh;
    return hz > 0 ? hz : (cfg.icon_text == ICON_TEXT_KBD ? mh : kh);
}

/* one icon: colour + bar = main mouse battery, text = live polling rate ("1k", "4k", "8k", "500")
 * or the battery percent when icon_text = 0 */
static HICON make_icon(const snap_t *s)
{
    const dev_view *m = main_mouse(s);
    int batt = m && m->has_batt ? m->batt : -1;
    COLORREF bg = RGB(97, 97, 97), fg = RGB(255, 255, 255);         /* grey: no mouse, unknown, asleep */
    if (batt >= 0 && !m->asleep) {
        if (m->charging)          bg = RGB(21, 101, 192);
        else if (batt < 20)       bg = RGB(198, 40, 40);
        else if (batt < 50)     { bg = RGB(249, 168, 37); fg = RGB(24, 24, 24); }
        else                      bg = RGB(46, 125, 50);
    }
    WCHAR txt[8];
    if (cfg.icon_text == ICON_TEXT_BATTERY) {
        if (!m)                   wcscpy(txt, L"?");
        else if (batt < 0)        wcscpy(txt, L"\x2013");
        else                      swprintf(txt, 8, L"%d", batt);
    } else {
        int hz = icon_rate_hz(s);
        if (hz <= 0)              wcscpy(txt, L"\x2013");
        else if (hz >= 1000)      swprintf(txt, 8, L"%dk", hz / 1000);
        else                      swprintf(txt, 8, L"%d", hz);
    }
    /* level bar = last known battery (also while asleep); hidden without a battery mouse */
    icon_spec spec = { txt, bg, fg, (cfg.icon_bar && batt >= 0) ? batt : -1 };
    return icon_render(&spec, GetSystemMetrics(SM_CXSMICON));
}

static const WCHAR *charge_text(int c)
{
    switch (c) {
    case 0:  return L"";
    case 1:  return L", charging";
    case 4:  return L", fast charging";
    case 5:  return L", charging (full)";
    case 6:  return L", charge limit";
    default: return L", charger issue";
    }
}

/* "Viper V3 Pro (wireless) · 87 %, charging · 1000 Hz" */
static void device_line(const dev_view *v, WCHAR *out, int cap)
{
    WCHAR name[64], batt[48] = L"", hz[24] = L"", dpi[24] = L"";
    MultiByteToWideChar(CP_UTF8, 0, v->name, -1, name, 64);
    if (v->asleep)
        swprintf(batt, 48, v->batt >= 0 ? L" \x00B7 asleep (last %d %%)" : L" \x00B7 asleep / off", v->batt);
    else if (v->has_batt && v->batt >= 0)
        swprintf(batt, 48, L" \x00B7 %d %%%ls", v->batt, charge_text(v->charging));
    if (!v->asleep && v->hz > 0) swprintf(hz, 24, L" \x00B7 %d Hz", v->hz);
    if (!v->asleep && v->dpi > 0) swprintf(dpi, 24, L" \x00B7 %d DPI", v->dpi);
    swprintf(out, cap, L"%ls%ls%ls%ls", name, batt, hz, dpi);
}

static void update_tray(int add)
{
    snap_t s;
    EnterCriticalSection(&g_cs);
    s = g_snap;
    LeaveCriticalSection(&g_cs);

    HICON old = g_nid.hIcon;
    g_nid.hIcon = make_icon(&s);
    const dev_view *m = main_mouse(&s), *k = main_kbd(&s);
    WCHAR line1[64], line2[64], line3[64] = L"";
    if (!m)                         wcscpy(line1, L"No Razer mouse found");
    else if (!m->has_batt)          swprintf(line1, 64, L"Mouse (wired)");
    else if (m->batt < 0)           wcscpy(line1, m->asleep ? L"Mouse asleep / off" : L"Mouse battery: reading\x2026");
    else if (m->asleep)             swprintf(line1, 64, L"Mouse asleep (last %d %%)", m->batt);
    else                            swprintf(line1, 64, L"Mouse %d %%%ls", m->batt, charge_text(m->charging));
    if (m && m->dpi > 0) swprintf(line2, 64, L"Mouse %d Hz, %d DPI \x00B7 Keyboard %d Hz", m->hz, m->dpi, k ? k->hz : 0);
    else swprintf(line2, 64, L"Mouse %d Hz \x00B7 Keyboard %d Hz", m ? m->hz : 0, k ? k->hz : 0);
    if (g_game_active) swprintf(line3, 64, L"\nGame: %hs%ls", g_game, cfg.boost ? L"" : L" (boost off)");
    swprintf(g_nid.szTip, 128, L"%ls\n%ls%ls", line1, line2, line3);
    g_nid.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE | NIF_SHOWTIP;
    if (add) {
        Shell_NotifyIconW(NIM_ADD, &g_nid);
        g_nid.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &g_nid);
    } else {
        Shell_NotifyIconW(NIM_MODIFY, &g_nid);
    }
    if (old) DestroyIcon(old);
}

/* Windows 11 puts new tray icons into the overflow. Pin ours once: set IsPromoted=1 only where
 * Explorer has no value yet, so an icon the user hid later stays hidden. */
static void promote_icons(void)
{
    const WCHAR *base = wcsrchr(g_exe, L'\\');
    base = base ? base : g_exe;
    HKEY root;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Control Panel\\NotifyIconSettings", 0, KEY_READ | KEY_SET_VALUE, &root)) return;
    WCHAR sub[64];
    for (DWORD i = 0, n = 64; RegEnumKeyExW(root, i, sub, &n, NULL, NULL, NULL, NULL) == ERROR_SUCCESS; i++, n = 64) {
        HKEY k;
        if (RegOpenKeyExW(root, sub, 0, KEY_READ | KEY_SET_VALUE, &k)) continue;
        WCHAR path[MAX_PATH * 2];
        DWORD len = sizeof path, type, cur, clen = sizeof cur;
        if (RegQueryValueExW(k, L"ExecutablePath", NULL, &type, (BYTE *)path, &len) == ERROR_SUCCESS && type == REG_SZ) {
            size_t pl = wcslen(path), bl = wcslen(base);
            if (pl >= bl && !_wcsicmp(path + pl - bl, base) &&
                RegQueryValueExW(k, L"IsPromoted", NULL, NULL, (BYTE *)&cur, &clen) == ERROR_FILE_NOT_FOUND) {
                DWORD one = 1;
                RegSetValueExW(k, L"IsPromoted", 0, REG_DWORD, (const BYTE *)&one, sizeof one);
                tlog("tray: pinned icon %ls to the taskbar", sub);
            }
        }
        RegCloseKey(k);
    }
    RegCloseKey(root);
}

static void balloon(const WCHAR *title, const WCHAR *text, DWORD flags)
{
    NOTIFYICONDATAW n = g_nid;
    n.uFlags = NIF_INFO;
    wcsncpy(n.szInfoTitle, title, 63);
    wcsncpy(n.szInfo, text, 255);
    n.dwInfoFlags = flags | NIIF_RESPECT_QUIET_TIME;
    Shell_NotifyIconW(NIM_MODIFY, &n);
}

/* ---------------------------------------------------------------- autostart */

static int autostart_get(void)
{
    WCHAR v[MAX_PATH + 8];
    DWORD len = sizeof v;
    return RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", RUN_VALUE,
                        RRF_RT_REG_SZ, NULL, v, &len) == ERROR_SUCCESS;
}

static void autostart_set(int on)
{
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_SET_VALUE, &k)) return;
    if (on) {
        WCHAR v[MAX_PATH + 8];
        swprintf(v, MAX_PATH + 8, L"\"%ls\"", g_exe);
        RegSetValueExW(k, RUN_VALUE, 0, REG_SZ, (const BYTE *)v, (DWORD)((wcslen(v) + 1) * sizeof(WCHAR)));
    } else {
        RegDeleteValueW(k, RUN_VALUE);
    }
    RegCloseKey(k);
}

/* ---------------------------------------------------------------- menu */

/* rates offered by at least one device of that kind; all of them if no device is known yet */
static HMENU rate_menu(int base, LONG current, unsigned offered)
{
    HMENU m = CreatePopupMenu();
    WCHAR b[32];
    if (!offered) offered = ~0u;
    for (int i = 0; i < NRATES; i++) {
        if (!(offered & (1u << i))) continue;
        swprintf(b, 32, L"%d Hz", RATES[i]);
        AppendMenuW(m, MF_STRING | (current == RATES[i] ? MF_CHECKED : 0), base + i, b);
    }
    return m;
}

static void show_menu(void)
{
    snap_t s;
    EnterCriticalSection(&g_cs);
    s = g_snap;
    LeaveCriticalSection(&g_cs);

    HMENU m = CreatePopupMenu();
    WCHAR b[160];
    if (!s.n) AppendMenuW(m, MF_STRING | MF_GRAYED, 0, L"No Razer device found");
    for (int i = 0; i < s.n; i++) {
        device_line(&s.dev[i], b, 160);
        AppendMenuW(m, MF_STRING | MF_GRAYED, 0, b);
    }
    if (g_synapse) AppendMenuW(m, MF_STRING | MF_GRAYED, 0, L"Razer Synapse is running \x2192 settings paused");
    if (g_game_active) swprintf(b, 160, L"Game: %hs \x2192 %ls", g_game, cfg.boost ? L"in-game rates" : L"boost off");
    else               swprintf(b, 160, L"No game running \x2192 desktop rates");
    AppendMenuW(m, MF_STRING | MF_GRAYED, 0, b);
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);

    int has_mouse = 0, has_kbd = 0;
    for (int i = 0; i < s.n; i++) { has_mouse |= s.dev[i].kind == RZ_MOUSE && s.dev[i].poll; has_kbd |= s.dev[i].kind == RZ_KEYBOARD && s.dev[i].poll; }
    UINT mf = has_mouse ? 0 : MF_GRAYED, kf = has_kbd ? 0 : MF_GRAYED;
    swprintf(b, 160, L"Mouse desktop rate (%ld Hz)", cfg.mouse_hz);
    AppendMenuW(m, MF_POPUP | mf, (UINT_PTR)rate_menu(ID_M_DESK, cfg.mouse_hz, s.mouse_rates), b);
    swprintf(b, 160, L"Mouse in-game rate (%ld Hz)", cfg.mouse_game_hz);
    AppendMenuW(m, MF_POPUP | mf, (UINT_PTR)rate_menu(ID_M_GAME, cfg.mouse_game_hz, s.mouse_rates), b);
    swprintf(b, 160, L"Keyboard desktop rate (%ld Hz)", cfg.kbd_hz);
    AppendMenuW(m, MF_POPUP | kf, (UINT_PTR)rate_menu(ID_K_DESK, cfg.kbd_hz, s.kbd_rates), b);
    swprintf(b, 160, L"Keyboard in-game rate (%ld Hz)", cfg.kbd_game_hz);
    AppendMenuW(m, MF_POPUP | kf, (UINT_PTR)rate_menu(ID_K_GAME, cfg.kbd_game_hz, s.kbd_rates), b);
    const dev_view *mm = main_mouse(&s);
    HMENU dm = CreatePopupMenu();
    if (mm && mm->st_n > 0) {
        for (int i = 0; i < mm->st_n; i++) {
            swprintf(b, 160, L"Stage %d: %d DPI", i + 1, mm->st_x[i]);
            AppendMenuW(dm, MF_STRING | (mm->st_active == i + 1 ? MF_CHECKED : 0), ID_STAGE + i, b);
        }
    } else {
        for (int i = 0; i < NDPI; i++) {
            swprintf(b, 160, L"%d DPI", DPI_PRESETS[i]);
            AppendMenuW(dm, MF_STRING | (cfg.mouse_dpi == DPI_PRESETS[i] ? MF_CHECKED : 0), ID_DPI + i, b);
        }
    }
    if (mm && mm->dpi > 0) swprintf(b, 160, L"Mouse DPI (%d)", mm->dpi); else wcscpy(b, L"Mouse DPI");
    AppendMenuW(m, MF_POPUP | (mm && (mm->st_n > 0 || mm->dpi > 0) ? 0 : MF_GRAYED), (UINT_PTR)dm, b);
    AppendMenuW(m, MF_STRING | (cfg.boost ? MF_CHECKED : 0), ID_BOOST, L"Switch to in-game rates when a game runs");
    AppendMenuW(m, MF_STRING | (cfg.white ? MF_CHECKED : 0), ID_WHITE, L"Keyboard static white");
    AppendMenuW(m, MF_STRING | (cfg.mouse_off ? MF_CHECKED : 0), ID_MOUSE_OFF, L"Mouse lighting off");
    HMENU ri = CreatePopupMenu();
    AppendMenuW(ri, MF_STRING | (cfg.icon_text == ICON_TEXT_MOUSE ? MF_CHECKED : 0), ID_IT_MOUSE, L"Mouse polling rate");
    AppendMenuW(ri, MF_STRING | (cfg.icon_text == ICON_TEXT_KBD ? MF_CHECKED : 0), ID_IT_KBD, L"Keyboard polling rate");
    AppendMenuW(ri, MF_STRING | (cfg.icon_text == ICON_TEXT_BATTERY ? MF_CHECKED : 0), ID_IT_BATT, L"Battery percent");
    AppendMenuW(m, MF_POPUP, (UINT_PTR)ri, L"Icon text (colour = battery)");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    if (g_games_n >= 0) swprintf(b, 160, L"Game list: %d exe names from NVIDIA driver + game folders", g_games_n);
    else                swprintf(b, 160, L"Game list: game folders only (no NVIDIA driver list)");
    AppendMenuW(m, MF_STRING | MF_GRAYED, 0, b);
    AppendMenuW(m, MF_STRING, ID_REFRESH, L"Refresh / re-apply");
    AppendMenuW(m, MF_STRING | (autostart_get() ? MF_CHECKED : 0), ID_AUTOSTART, L"Start with Windows");
    AppendMenuW(m, MF_STRING, ID_SETTINGS, L"Open settings file");
    AppendMenuW(m, MF_STRING | MF_GRAYED, 0, L"razer-tray " RT_VERSION_STR);
    AppendMenuW(m, MF_STRING, ID_EXIT, L"Exit");

    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(g_hwnd);
    TrackPopupMenu(m, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, g_hwnd, NULL);
    PostMessageW(g_hwnd, WM_NULL, 0, 0);
    DestroyMenu(m);   /* destroys the submenus too */
}

static void on_command(int id)
{
    struct { int base; volatile LONG *field; const char *what; } rates[] = {
        { ID_M_DESK, &cfg.mouse_hz, "mouse desktop" }, { ID_M_GAME, &cfg.mouse_game_hz, "mouse in-game" },
        { ID_K_DESK, &cfg.kbd_hz, "keyboard desktop" }, { ID_K_GAME, &cfg.kbd_game_hz, "keyboard in-game" },
    };
    if (id >= ID_STAGE && id < ID_STAGE + RZ_MAX_STAGES) {   /* switch the active stage once, like the DPI button */
        InterlockedExchange(&g_req_stage, id - ID_STAGE + 1);
        tlog("menu: DPI stage %d", id - ID_STAGE + 1);
        queue(JOB_REFRESH);
        return;
    }
    if (id >= ID_DPI && id < ID_DPI + NDPI) {
        cfg.mouse_dpi = DPI_PRESETS[id - ID_DPI];
        cfg_save();
        tlog("menu: mouse DPI %ld", cfg.mouse_dpi);
        queue(JOB_APPLY);
        return;
    }
    for (int r = 0; r < 4; r++) {
        if (id >= rates[r].base && id < rates[r].base + NRATES) {
            *rates[r].field = RATES[id - rates[r].base];
            cfg_save();
            tlog("menu: %s rate %ld Hz", rates[r].what, *rates[r].field);
            queue(JOB_APPLY);
            return;
        }
    }
    switch (id) {
    case ID_BOOST:     cfg.boost = !cfg.boost; cfg_save(); tlog("menu: in-game switching %s", cfg.boost ? "on" : "off"); queue(JOB_REFRESH); break;
    case ID_WHITE:     cfg.white = !cfg.white; cfg_save(); queue(JOB_APPLY); break;
    case ID_MOUSE_OFF: cfg.mouse_off = !cfg.mouse_off; cfg_save(); queue(JOB_APPLY); break;
    case ID_REFRESH:   cfg_load(); games_reload(); queue(JOB_APPLY); break;
    case ID_AUTOSTART: autostart_set(!autostart_get()); break;
    case ID_SETTINGS:  cfg_save(); ShellExecuteW(NULL, L"open", L"notepad.exe", g_ini, NULL, SW_SHOWNORMAL); break;
    case ID_EXIT:      DestroyWindow(g_hwnd); break;
    case ID_IT_BATT:
    case ID_IT_MOUSE:
    case ID_IT_KBD:
        cfg.icon_text = id == ID_IT_MOUSE ? ICON_TEXT_MOUSE : id == ID_IT_KBD ? ICON_TEXT_KBD : ICON_TEXT_BATTERY;
        cfg_save();
        update_tray(0);
        break;
    }
}

static void on_done(void)
{
    snap_t s;
    EnterCriticalSection(&g_cs);
    s = g_snap;
    g_snap.msg[0] = 0;
    LeaveCriticalSection(&g_cs);

    static LONG saved_m = -2, saved_k = -2;      /* persist rates adopted on first run */
    if ((cfg.mouse_hz > 0 && cfg.mouse_hz != saved_m) || (cfg.kbd_hz > 0 && cfg.kbd_hz != saved_k)) {
        cfg_save();
        saved_m = cfg.mouse_hz;
        saved_k = cfg.kbd_hz;
    }
    update_tray(0);
    static WCHAR last_msg[256];
    if (s.msg[0] && wcscmp(s.msg, last_msg)) {
        tlog("notice: %ls", s.msg);
        balloon(APP_TITLE, s.msg, s.msg_warn ? NIIF_WARNING : NIIF_INFO);
        wcscpy(last_msg, s.msg);
    } else if (!s.msg[0]) {
        last_msg[0] = 0;
    }
    const dev_view *m = main_mouse(&s);
    if (m && m->has_batt && m->batt >= 0 && !m->asleep) {
        if (!m->charging && m->batt <= cfg.low_pct && !g_low_warned) {
            WCHAR t[96];
            swprintf(t, 96, L"Mouse battery at %d %%. Time to charge.", m->batt);
            balloon(L"Mouse battery low", t, NIIF_WARNING);
            g_low_warned = 1;
        } else if (m->charging || m->batt > cfg.low_pct + 5) {
            g_low_warned = 0;
        }
    }
}

/* back to desktop rates on exit, so a closed tray never leaves the in-game rate behind */
static void restore_desktop_rates(void)
{
    rz_dev devs[RZ_MAX_DEV];
    int n = rz_find(devs, RZ_MAX_DEV);
    for (int i = 0; i < n; i++) {
        LONG desk = desktop_hz(devs[i].kind);
        int changed = 0, applied = 0;
        if (desk <= 0 || rz_probe(&devs[i]) != RZ_OK || !devs[i].caps.poll) continue;
        if (rz_ensure_poll(&devs[i], RZ_POLL_LIVE, (int)desk, &changed, &applied) == RZ_OK && changed)
            tlog("%s: live polling restored to %d Hz", devs[i].name, applied);
    }
}

/* ---------------------------------------------------------------- window */

static LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_TRAY:
        switch (LOWORD(lp)) {
        case WM_CONTEXTMENU:
        case NIN_SELECT:
        case NIN_KEYSELECT:
            show_menu();
            break;
        }
        return 0;
    case WM_DONE:
        on_done();
        return 0;
    case WM_COMMAND:
        on_command(LOWORD(wp));
        return 0;
    case WM_TIMER:
        if (wp == TIMER_APPLY) { KillTimer(h, TIMER_APPLY); queue(JOB_APPLY); }
        else if (wp == TIMER_GAMES) { synapse_tick(); game_tick(); }
        else if (wp == TIMER_PROMOTE) { KillTimer(h, TIMER_PROMOTE); promote_icons(); }
        else queue(JOB_REFRESH);
        return 0;
    case WM_DEVICECHANGE:
        if (wp == DBT_DEVICEARRIVAL || wp == DBT_DEVICEREMOVECOMPLETE) {
            DEV_BROADCAST_DEVICEINTERFACE_W *b = (DEV_BROADCAST_DEVICEINTERFACE_W *)lp;
            if (b && b->dbcc_devicetype == DBT_DEVTYP_DEVICEINTERFACE && wcsstr(b->dbcc_name, L"1532"))
                SetTimer(h, TIMER_APPLY, 1500, NULL);   /* debounce the burst of interfaces */
        }
        return TRUE;
    case WM_POWERBROADCAST:
        if (wp == PBT_APMRESUMEAUTOMATIC || wp == PBT_APMRESUMESUSPEND) SetTimer(h, TIMER_APPLY, 4000, NULL);
        return TRUE;
    case WM_ENDSESSION:
        if (wp) tlog("session ending");
        return 0;
    case WM_DESTROY:
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        PostQuitMessage(0);
        return 0;
    }
    if (msg == g_taskbar_created && msg) { update_tray(1); return 0; }   /* Explorer restarted */
    return DefWindowProcW(h, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmdline, int show)
{
    (void)prev; (void)show;
    HANDLE mutex = CreateMutexW(NULL, TRUE, L"Local\\RazerTray.SingleInstance");
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;

    typedef BOOL (WINAPI *dpi_fn)(HANDLE);
    dpi_fn set_dpi = (dpi_fn)(void *)GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext");
    if (set_dpi) set_dpi((HANDLE)-4);  /* per-monitor v2: crisp icon at any scale */

    paths_init();
    cfg_load();
    tlog("start v%s %ls", RT_VERSION_STR, cmdline && *cmdline ? cmdline : L"");
    if (cmdline && wcsstr(cmdline, L"--autostart")) autostart_set(1);
    games_reload();

    InitializeCriticalSection(&g_cs);
    g_wake = CreateEventW(NULL, FALSE, FALSE, NULL);

    WNDCLASSW wc = { .lpfnWndProc = wndproc, .hInstance = inst, .lpszClassName = L"RazerTrayWnd" };
    RegisterClassW(&wc);
    g_hwnd = CreateWindowW(wc.lpszClassName, APP_TITLE, 0, 0, 0, 0, 0, NULL, NULL, inst, NULL);
    g_taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");

    /* GUID_DEVINTERFACE_HID {4D1E55B2-F16F-11CF-88CB-001111000030} */
    static const GUID hid = { 0x4D1E55B2, 0xF16F, 0x11CF, { 0x88, 0xCB, 0x00, 0x11, 0x11, 0x00, 0x00, 0x30 } };
    DEV_BROADCAST_DEVICEINTERFACE_W filt = { .dbcc_size = sizeof filt, .dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE, .dbcc_classguid = hid };
    HDEVNOTIFY dn = RegisterDeviceNotificationW(g_hwnd, &filt, DEVICE_NOTIFY_WINDOW_HANDLE);

    g_nid.cbSize = sizeof g_nid;
    g_nid.hWnd = g_hwnd;
    g_nid.uID = 1;
    g_nid.uCallbackMessage = WM_TRAY;
    update_tray(1);
    SetTimer(g_hwnd, TIMER_PROMOTE, 3000, NULL);

    InterlockedExchange(&g_synapse, synapse_running());
    if (g_synapse) tlog("Razer Synapse is running: device settings paused");
    g_thread = CreateThread(NULL, 0, worker, NULL, 0, NULL);
    game_tick();                                 /* a game already running at start counts after 2 scans */
    queue(JOB_APPLY);
    SetTimer(g_hwnd, TIMER_POLL, (UINT)cfg.interval_s * 1000, NULL);
    SetTimer(g_hwnd, TIMER_GAMES, (UINT)cfg.scan_s * 1000, NULL);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    queue(JOB_QUIT);
    WaitForSingleObject(g_thread, 5000);
    if (g_game_active && cfg.boost) restore_desktop_rates();
    if (dn) UnregisterDeviceNotification(dn);
    if (g_nid.hIcon) DestroyIcon(g_nid.hIcon);
    tlog("exit");
    ReleaseMutex(mutex);
    return 0;
}
