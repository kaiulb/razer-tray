/* razer-tray - tiny replacement for Razer Synapse on one PC:
 *   - tray icon with the mouse battery level (colour = state, number = percent)
 *   - keyboard: static white, full brightness (firmware effect, stored on the device)
 *   - polling rates per device: desktop rate (stored slot) and in-game rate (live slot, volatile)
 *   - game detection from the NVIDIA driver profile list (DRS), synced at start-up, delta only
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

#define APP_TITLE   L"Razer Tray"
#define RUN_VALUE   L"RazerTray"
#define WM_TRAY     (WM_APP + 1)
#define WM_DONE     (WM_APP + 2)

enum { TIMER_POLL = 1, TIMER_APPLY = 2, TIMER_GAMES = 3, TIMER_PROMOTE = 4 };
enum {
    ID_M_DESK = 100, ID_M_GAME = 120, ID_K_DESK = 140, ID_K_GAME = 160,
    ID_WHITE = 300, ID_BOOST, ID_REFRESH, ID_AUTOSTART, ID_SETTINGS, ID_EXIT,
    ID_RI_OFF, ID_RI_MOUSE, ID_RI_KBD
};
enum { RATE_ICON_OFF = 0, RATE_ICON_MOUSE = 1, RATE_ICON_KBD = 2 };
enum { JOB_REFRESH = 1, JOB_APPLY = 2, JOB_QUIT = 4 };

static const int RATES[] = { 125, 500, 1000, 2000, 4000, 8000 };
#define NRATES ((int)(sizeof RATES / sizeof *RATES))

static struct {
    volatile LONG mouse_hz, kbd_hz;            /* desktop rates, stored slot; -1 = adopt device value */
    volatile LONG mouse_game_hz, kbd_game_hz;  /* in-game rates, live slot */
    volatile LONG boost, white, bright_pct;
    int interval_s, low_pct, scan_s;
    int rate_icon;                             /* second tray icon: 0 off, 1 mouse rate, 2 keyboard rate */
    WCHAR games_add[1024], games_ignore[1024];
} cfg;

typedef struct {
    int have_mouse, have_kbd;
    int batt, charging, asleep;      /* batt -1 = never read */
    int mouse_hz, kbd_hz;            /* live rates, 0 = unknown */
    WCHAR msg[256];
    int msg_warn;
} snap_t;

static CRITICAL_SECTION g_cs;
static snap_t g_snap = { .batt = -1 };
static HANDLE g_wake, g_thread;
static volatile LONG g_jobs, g_game_active;
static char g_game[128];
static HWND g_hwnd;
static NOTIFYICONDATAW g_nid, g_nid2;          /* 1 = battery, 2 = polling rate */
static int g_nid2_shown;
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
    cfg.boost         = ini_int(L"game_boost", 1);
    cfg.white         = ini_int(L"keyboard_static_white", 1);
    cfg.bright_pct    = ini_int(L"keyboard_brightness", 100);
    cfg.interval_s    = ini_int(L"battery_interval_s", 60);
    cfg.low_pct       = ini_int(L"low_battery_pct", 15);
    cfg.scan_s        = ini_int(L"game_scan_s", 3);
    cfg.rate_icon     = ini_int(L"rate_icon", RATE_ICON_MOUSE);
    GetPrivateProfileStringW(L"games", L"add", L"", cfg.games_add, 1024, g_ini);
    GetPrivateProfileStringW(L"games", L"ignore", L"", cfg.games_ignore, 1024, g_ini);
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
    ini_put(L"battery_interval_s", cfg.interval_s);
    ini_put(L"low_battery_pct", cfg.low_pct);
    ini_put(L"game_scan_s", cfg.scan_s);
    ini_put(L"rate_icon", cfg.rate_icon);
    WritePrivateProfileStringW(L"games", L"add", cfg.games_add, g_ini);
    WritePrivateProfileStringW(L"games", L"ignore", cfg.games_ignore, g_ini);
}

static void games_reload(void)
{
    g_games_n = games_sync(g_cache, cfg.games_add, cfg.games_ignore, tlog);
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

static int desired_live(rz_kind k)
{
    LONG desk = k == RZ_MOUSE ? cfg.mouse_hz : cfg.kbd_hz;
    LONG game = k == RZ_MOUSE ? cfg.mouse_game_hz : cfg.kbd_game_hz;
    return (int)(g_game_active && cfg.boost && game > 0 ? game : desk);
}

/* One-time setup per device connection: normal mode, lighting, stored desktop rate.
 * Returns 1 when done (success or permanent error), 0 to retry later (wireless device asleep). */
static int setup_device(const rz_dev *d, snap_t *s)
{
    int rc, mode = -1, changed = 0, any = 0;
    const char *nm = d->model->name;

    if ((rc = rz_get_mode(d, &mode)) == RZ_ST_TIMEOUT) return 0;
    if (rc == RZ_OK && mode != 0) {             /* Synapse leaves devices in driver mode */
        rc = rz_set_mode(d, 0);
        tlog("%s: device mode %d -> 0: %s", nm, mode, rz_strerr(rc));
    }
    if (d->model->kind == RZ_KEYBOARD && cfg.white) {
        rc = rz_ensure_static(d, 255, 255, 255, cfg.bright_pct * 255 / 100, &changed);
        if (rc == RZ_ST_TIMEOUT) return 0;
        if (rc != RZ_OK) set_msg(s, 1, L"Keyboard lighting failed: %hs", rz_strerr(rc));
        if (changed) { tlog("%s: static white %ld%% applied", nm, cfg.bright_pct); any = 1; }
    }
    LONG desk = d->model->kind == RZ_MOUSE ? cfg.mouse_hz : cfg.kbd_hz;
    if (desk > 0) {
        rc = rz_ensure_poll(d, RZ_POLL_STORED, (int)desk, &changed);
        if (rc == RZ_ST_TIMEOUT) return 0;
        if (rc != RZ_OK) set_msg(s, 1, L"%hs: %ld Hz failed: %hs", nm, desk, rz_strerr(rc));
        if (changed) { tlog("%s: desktop polling (stored) -> %ld Hz", nm, desk); any = 1; }
    }
    if (!any) tlog("%s: settings already in place", nm);
    return 1;
}

/* Every cycle: live rate = in-game rate while a game runs, else desktop rate. Returns live Hz or 0. */
static int sync_live(const rz_dev *d, snap_t *s)
{
    int want = desired_live(d->model->kind), changed = 0, hz = 0;
    if (want > 0) {
        int rc = rz_ensure_poll(d, RZ_POLL_LIVE, want, &changed);
        if (rc == RZ_OK && changed)
            tlog("%s: live polling -> %d Hz (%s)", d->model->name, want, g_game_active && cfg.boost ? g_game : "desktop");
        else if (rc != RZ_OK && rc != RZ_ST_TIMEOUT)
            set_msg(s, 1, L"%hs: %d Hz failed: %hs", d->model->name, want, rz_strerr(rc));
    }
    return rz_get_poll(d, RZ_POLL_LIVE, &hz) == RZ_OK ? hz : 0;
}

static DWORD WINAPI worker(LPVOID unused)
{
    (void)unused;
    int mouse_done = 0, kbd_done = 0;
    for (;;) {
        WaitForSingleObject(g_wake, INFINITE);
        LONG jobs = InterlockedExchange(&g_jobs, 0);
        if (jobs & JOB_QUIT) break;
        if (jobs & JOB_APPLY) mouse_done = kbd_done = 0;

        snap_t s;
        EnterCriticalSection(&g_cs);
        s = g_snap;
        LeaveCriticalSection(&g_cs);
        s.msg[0] = 0;

        rz_dev devs[8];
        int n = rz_find(devs, 8);
        const rz_dev *mouse = rz_pick(devs, n, RZ_MOUSE), *kbd = rz_pick(devs, n, RZ_KEYBOARD);
        if (!mouse) mouse_done = 0;
        if (!kbd) kbd_done = 0;
        s.have_mouse = mouse != NULL;
        s.have_kbd = kbd != NULL;

        if (kbd) {
            int hz = 0;
            if (cfg.kbd_hz < 0 && rz_get_poll(kbd, RZ_POLL_STORED, &hz) == RZ_OK && hz > 0) cfg.kbd_hz = hz;
            if (!kbd_done) kbd_done = setup_device(kbd, &s);
            s.kbd_hz = sync_live(kbd, &s);
        } else s.kbd_hz = 0;

        if (mouse) {
            int pct = -1, ch = 0, hz = 0, rc = rz_battery(mouse, &pct);
            if (rc == RZ_OK) {
                s.batt = pct;
                s.asleep = 0;
                if (rz_charging(mouse, &ch) == RZ_OK) s.charging = ch;
                if (cfg.mouse_hz < 0 && rz_get_poll(mouse, RZ_POLL_STORED, &hz) == RZ_OK && hz > 0) cfg.mouse_hz = hz;
                if (!mouse_done) mouse_done = setup_device(mouse, &s);
                s.mouse_hz = sync_live(mouse, &s);
            } else {
                s.asleep = 1;                   /* status 4: dongle cannot reach the mouse */
                if (rc != RZ_ST_TIMEOUT) tlog("%s: battery read: %s", mouse->model->name, rz_strerr(rc));
            }
        } else {
            s.asleep = 0;
            s.mouse_hz = 0;
        }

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

static void game_tick(void)
{
    static int hits, misses;
    char name[128] = "";
    int found = games_scan(name, sizeof name);
    if (found) { hits++; misses = 0; } else { misses++; hits = 0; }
    if (!g_game_active && hits >= 2) {           /* two scans in a row: ignore short-lived processes */
        snprintf(g_game, sizeof g_game, "%s", name);
        InterlockedExchange(&g_game_active, 1);
        tlog("game started: %s", g_game);
        queue(JOB_REFRESH);
    } else if (g_game_active && misses >= 2) {
        tlog("game stopped: %s", g_game);
        InterlockedExchange(&g_game_active, 0);
        queue(JOB_REFRESH);
    }
}

/* ---------------------------------------------------------------- icon */

static HICON badge_icon(const WCHAR *txt, COLORREF bg, COLORREF fg);

/* battery icon: number = percent, colour = state */
static HICON make_icon(const snap_t *s)
{
    COLORREF bg, fg = RGB(255, 255, 255);
    WCHAR txt[8];
    if (!s->have_mouse)            { bg = RGB(97, 97, 97);  wcscpy(txt, L"?"); }
    else if (s->batt < 0)          { bg = RGB(97, 97, 97);  wcscpy(txt, L"\x2013"); }
    else {
        swprintf(txt, 8, L"%d", s->batt);
        if (s->asleep)             bg = RGB(97, 97, 97);
        else if (s->charging)      bg = RGB(21, 101, 192);
        else if (s->batt < 20)     bg = RGB(198, 40, 40);
        else if (s->batt < 50)   { bg = RGB(249, 168, 37); fg = RGB(24, 24, 24); }
        else                       bg = RGB(46, 125, 50);
    }
    return badge_icon(txt, bg, fg);
}

/* polling icon: "1k", "4k", "8k", "500" ...; purple while the in-game rate is active */
static int rate_icon_hz(const snap_t *s)
{
    int hz = cfg.rate_icon == RATE_ICON_KBD ? s->kbd_hz : s->mouse_hz;
    if (hz <= 0) hz = cfg.rate_icon == RATE_ICON_KBD ? s->mouse_hz : s->kbd_hz;   /* device missing: other one */
    return hz;
}

static HICON make_rate_icon(const snap_t *s, int boosted)
{
    int hz = rate_icon_hz(s);
    WCHAR txt[8];
    if (hz <= 0)              wcscpy(txt, L"\x2013");
    else if (hz >= 1000)      swprintf(txt, 8, L"%dk", hz / 1000);
    else                      swprintf(txt, 8, L"%d", hz);
    return badge_icon(txt, boosted ? RGB(106, 27, 154) : RGB(55, 71, 79), RGB(255, 255, 255));
}

/* rounded square in bg with the largest bold text that fits */
static HICON badge_icon(const WCHAR *txt, COLORREF bg, COLORREF fg)
{
    int sz = GetSystemMetrics(SM_CXSMICON);
    HDC screen = GetDC(NULL), dc = CreateCompatibleDC(screen);
    BITMAPINFO bi = { .bmiHeader = { sizeof(BITMAPINFOHEADER), sz, -sz, 1, 32, BI_RGB, 0, 0, 0, 0, 0 } };
    DWORD *px;
    HBITMAP color = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&px, NULL, 0);
    HBITMAP mask = CreateBitmap(sz, sz, 1, 1, NULL);
    HGDIOBJ oldbmp = SelectObject(dc, color);
    memset(px, 0, (size_t)sz * sz * 4);

    HBRUSH br = CreateSolidBrush(bg);
    HGDIOBJ oldbr = SelectObject(dc, br), oldpen = SelectObject(dc, GetStockObject(NULL_PEN));
    int rad = sz / 4;
    RoundRect(dc, 0, 0, sz + 1, sz + 1, rad, rad);

    HFONT font = NULL;                           /* largest bold font whose text fits */
    SIZE ext;
    for (int h = sz; h > 5; h--) {
        if (font) DeleteObject(font);
        font = CreateFontW(-h, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
        SelectObject(dc, font);
        GetTextExtentPoint32W(dc, txt, (int)wcslen(txt), &ext);
        if (ext.cx <= sz && h <= sz * 85 / 100) break;
    }
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, fg);
    RECT rc = { 0, 0, sz, sz };
    DrawTextW(dc, txt, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    GdiFlush();
    for (int i = 0; i < sz * sz; i++) if (px[i] & 0xFFFFFF) px[i] |= 0xFF000000;   /* painted = opaque */

    SelectObject(dc, oldbr);
    SelectObject(dc, oldpen);
    SelectObject(dc, oldbmp);
    DeleteObject(br);
    DeleteObject(font);
    ICONINFO ii = { TRUE, 0, 0, mask, color };
    HICON ic = CreateIconIndirect(&ii);
    DeleteObject(color);
    DeleteObject(mask);
    DeleteDC(dc);
    ReleaseDC(NULL, screen);
    return ic;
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

static void update_tray(int add)
{
    snap_t s;
    EnterCriticalSection(&g_cs);
    s = g_snap;
    LeaveCriticalSection(&g_cs);

    HICON old = g_nid.hIcon;
    g_nid.hIcon = make_icon(&s);
    WCHAR line1[64], line2[64], line3[64] = L"";
    if (!s.have_mouse)        wcscpy(line1, L"Mouse not found");
    else if (s.batt < 0)      wcscpy(line1, s.asleep ? L"Mouse asleep / off" : L"Mouse battery: reading\x2026");
    else if (s.asleep)        swprintf(line1, 64, L"Mouse asleep (last %d %%)", s.batt);
    else                      swprintf(line1, 64, L"Mouse %d %%%ls", s.batt, charge_text(s.charging));
    swprintf(line2, 64, L"Mouse %d Hz \x00B7 Keyboard %d Hz", s.mouse_hz, s.kbd_hz);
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

    if (cfg.rate_icon != RATE_ICON_OFF) {
        int boosted = g_game_active && cfg.boost;
        HICON old2 = g_nid2.hIcon;
        g_nid2.hIcon = make_rate_icon(&s, boosted);
        WCHAR game[64] = L"desktop rates";
        if (boosted) swprintf(game, 64, L"in-game rates (%hs)", g_game);
        swprintf(g_nid2.szTip, 128, L"Polling: mouse %d Hz \x00B7 keyboard %d Hz\n%ls", s.mouse_hz, s.kbd_hz, game);
        g_nid2.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE | NIF_SHOWTIP;
        if (add || !g_nid2_shown) {
            Shell_NotifyIconW(NIM_ADD, &g_nid2);
            g_nid2.uVersion = NOTIFYICON_VERSION_4;
            Shell_NotifyIconW(NIM_SETVERSION, &g_nid2);
            g_nid2_shown = 1;
        } else {
            Shell_NotifyIconW(NIM_MODIFY, &g_nid2);
        }
        if (old2) DestroyIcon(old2);
    } else if (g_nid2_shown) {
        Shell_NotifyIconW(NIM_DELETE, &g_nid2);
        g_nid2_shown = 0;
    }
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

static HMENU rate_menu(int base, LONG current)
{
    HMENU m = CreatePopupMenu();
    WCHAR b[32];
    for (int i = 0; i < NRATES; i++) {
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
    WCHAR b[128];
    if (!s.have_mouse)    swprintf(b, 128, L"Mouse not found");
    else if (s.batt < 0)  swprintf(b, 128, L"Mouse: %ls", s.asleep ? L"asleep / off" : L"\x2013");
    else                  swprintf(b, 128, L"Mouse battery: %d %%%ls", s.batt, s.asleep ? L" (asleep)" : charge_text(s.charging));
    AppendMenuW(m, MF_STRING | MF_GRAYED, 0, b);
    if (g_game_active) swprintf(b, 128, L"Game: %hs \x2192 %ls", g_game, cfg.boost ? L"in-game rates" : L"boost off");
    else               swprintf(b, 128, L"No game running \x2192 desktop rates");
    AppendMenuW(m, MF_STRING | MF_GRAYED, 0, b);
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);

    UINT mf = s.have_mouse ? 0 : MF_GRAYED, kf = s.have_kbd ? 0 : MF_GRAYED;
    swprintf(b, 128, L"Mouse desktop rate (%ld Hz)", cfg.mouse_hz);
    AppendMenuW(m, MF_POPUP | mf, (UINT_PTR)rate_menu(ID_M_DESK, cfg.mouse_hz), b);
    swprintf(b, 128, L"Mouse in-game rate (%ld Hz)", cfg.mouse_game_hz);
    AppendMenuW(m, MF_POPUP | mf, (UINT_PTR)rate_menu(ID_M_GAME, cfg.mouse_game_hz), b);
    swprintf(b, 128, L"Keyboard desktop rate (%ld Hz)", cfg.kbd_hz);
    AppendMenuW(m, MF_POPUP | kf, (UINT_PTR)rate_menu(ID_K_DESK, cfg.kbd_hz), b);
    swprintf(b, 128, L"Keyboard in-game rate (%ld Hz)", cfg.kbd_game_hz);
    AppendMenuW(m, MF_POPUP | kf, (UINT_PTR)rate_menu(ID_K_GAME, cfg.kbd_game_hz), b);
    AppendMenuW(m, MF_STRING | (cfg.boost ? MF_CHECKED : 0), ID_BOOST, L"Switch to in-game rates when a game runs");
    AppendMenuW(m, MF_STRING | (cfg.white ? MF_CHECKED : 0), ID_WHITE, L"Keyboard static white");
    HMENU ri = CreatePopupMenu();
    AppendMenuW(ri, MF_STRING | (cfg.rate_icon == RATE_ICON_MOUSE ? MF_CHECKED : 0), ID_RI_MOUSE, L"Mouse rate");
    AppendMenuW(ri, MF_STRING | (cfg.rate_icon == RATE_ICON_KBD ? MF_CHECKED : 0), ID_RI_KBD, L"Keyboard rate");
    AppendMenuW(ri, MF_STRING | (cfg.rate_icon == RATE_ICON_OFF ? MF_CHECKED : 0), ID_RI_OFF, L"Off");
    AppendMenuW(m, MF_POPUP, (UINT_PTR)ri, L"Polling rate icon");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    if (g_games_n >= 0) swprintf(b, 128, L"Game list: %d exe names from NVIDIA driver", g_games_n);
    else                swprintf(b, 128, L"Game list: NVIDIA driver list not available");
    AppendMenuW(m, MF_STRING | MF_GRAYED, 0, b);
    AppendMenuW(m, MF_STRING, ID_REFRESH, L"Refresh / re-apply");
    AppendMenuW(m, MF_STRING | (autostart_get() ? MF_CHECKED : 0), ID_AUTOSTART, L"Start with Windows");
    AppendMenuW(m, MF_STRING, ID_SETTINGS, L"Open settings file");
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
    case ID_REFRESH:   cfg_load(); games_reload(); queue(JOB_APPLY); break;
    case ID_AUTOSTART: autostart_set(!autostart_get()); break;
    case ID_SETTINGS:  cfg_save(); ShellExecuteW(NULL, L"open", L"notepad.exe", g_ini, NULL, SW_SHOWNORMAL); break;
    case ID_EXIT:      DestroyWindow(g_hwnd); break;
    case ID_RI_OFF:
    case ID_RI_MOUSE:
    case ID_RI_KBD:
        cfg.rate_icon = id == ID_RI_MOUSE ? RATE_ICON_MOUSE : id == ID_RI_KBD ? RATE_ICON_KBD : RATE_ICON_OFF;
        cfg_save();
        update_tray(0);
        if (cfg.rate_icon != RATE_ICON_OFF) SetTimer(g_hwnd, TIMER_PROMOTE, 2000, NULL);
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
    if (s.msg[0]) {
        tlog("notice: %ls", s.msg);
        balloon(APP_TITLE, s.msg, s.msg_warn ? NIIF_WARNING : NIIF_INFO);
    }
    if (s.batt >= 0 && !s.asleep) {
        if (!s.charging && s.batt <= cfg.low_pct && !g_low_warned) {
            WCHAR t[96];
            swprintf(t, 96, L"Mouse battery at %d %%. Time to charge.", s.batt);
            balloon(L"Mouse battery low", t, NIIF_WARNING);
            g_low_warned = 1;
        } else if (s.charging || s.batt > cfg.low_pct + 5) {
            g_low_warned = 0;
        }
    }
}

/* back to desktop rates on exit, so a closed tray never leaves the in-game rate behind */
static void restore_desktop_rates(void)
{
    rz_dev devs[8];
    int n = rz_find(devs, 8);
    for (int i = 0; i < n; i++) {
        LONG desk = devs[i].model->kind == RZ_MOUSE ? cfg.mouse_hz : cfg.kbd_hz;
        int changed = 0;
        if (desk > 0 && rz_ensure_poll(&devs[i], RZ_POLL_LIVE, (int)desk, &changed) == RZ_OK && changed)
            tlog("%s: live polling restored to %ld Hz", devs[i].model->name, desk);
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
        else if (wp == TIMER_GAMES) game_tick();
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
        if (g_nid2_shown) Shell_NotifyIconW(NIM_DELETE, &g_nid2);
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
    tlog("start %ls", cmdline && *cmdline ? cmdline : L"");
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
    g_nid2 = g_nid;
    g_nid2.uID = 2;
    update_tray(1);
    SetTimer(g_hwnd, TIMER_PROMOTE, 3000, NULL);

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
    if (g_nid2.hIcon) DestroyIcon(g_nid2.hIcon);
    tlog("exit");
    ReleaseMutex(mutex);
    return 0;
}
