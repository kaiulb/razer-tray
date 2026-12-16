/* gamelist.c - see gamelist.h */
#include "gamelist.h"
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <wctype.h>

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

/* ------------------------------------------------------------------ name lists */

static int cmp_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

void gl_push(gl_list *x, const char *s)
{
    if (x->n == x->cap) {
        int cap = x->cap ? x->cap * 2 : 1024;
        char **v = realloc(x->v, sizeof *v * cap);
        if (!v) return;
        x->v = v;
        x->cap = cap;
    }
    size_t len = strlen(s) + 1;
    char *c = malloc(len);
    if (!c) return;
    memcpy(c, s, len);
    x->v[x->n++] = c;
}

void gl_sort_unique(gl_list *x)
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

void gl_free(gl_list *x)
{
    for (int i = 0; i < x->n; i++) free(x->v[i]);
    free(x->v);
    x->v = NULL;
    x->n = x->cap = 0;
}

int gl_has(const gl_list *x, const char *s)
{
    return x->n && bsearch(&s, x->v, x->n, sizeof *x->v, cmp_str) != NULL;
}

/* UTF-16 (Windows) or UTF-32 wide string to UTF-8. Returns bytes written including the terminator,
 * 0 if it does not fit. Unpaired surrogates become U+FFFD, as with WideCharToMultiByte. */
static int to_utf8(const wchar_t *w, char *out, int cap)
{
    int n = 0;
    for (; *w; w++) {
        unsigned long c = (unsigned long)*w, lo = (unsigned long)w[1];
        if (c >= 0xD800 && c <= 0xDBFF && lo >= 0xDC00 && lo <= 0xDFFF) {
            c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00);
            w++;
        } else if ((c >= 0xD800 && c <= 0xDFFF) || c > 0x10FFFF) {
            c = 0xFFFD;
        }
        int len = c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
        if (n + len >= cap) return 0;
        if (len == 1) out[n++] = (char)c;
        else {
            static const unsigned char lead[] = { 0, 0, 0xC0, 0xE0, 0xF0 };
            for (int i = len - 1; i > 0; i--) { out[n + i] = (char)(0x80 | (c & 0x3F)); c >>= 6; }
            out[n] = (char)(lead[len] | c);
            n += len;
        }
    }
    out[n] = 0;
    return n + 1;
}

int gl_exe_key(const wchar_t *w, char *out, int cap)
{
    const wchar_t *b = w;
    for (const wchar_t *p = w; *p; p++) if (*p == L'\\' || *p == L'/') b = p + 1;
    if (to_utf8(b, out, cap) <= 5) return 0;
    for (char *p = out; *p; p++) *p = (char)tolower((unsigned char)*p);
    size_t len = strlen(out);
    return len > 4 && !strcmp(out + len - 4, ".exe");
}

static wchar_t *trim(wchar_t *t)
{
    while (*t == L' ' || *t == L'\t') t++;
    size_t n = wcslen(t);
    while (n && (t[n - 1] == L' ' || t[n - 1] == L'\t')) t[--n] = 0;
    return t;
}

void gl_add_csv(gl_list *x, const wchar_t *csv)
{
    if (!csv) return;
    wchar_t buf[2048], *ctx = NULL;
    wcsncpy(buf, csv, 2047);
    buf[2047] = 0;
    for (wchar_t *t = wcstok(buf, L",;", &ctx); t; t = wcstok(NULL, L",;", &ctx)) {
        char k[512];
        if (gl_exe_key(trim(t), k, sizeof k)) gl_push(x, k);
    }
}

void gl_add_deny(gl_list *x)
{
    for (size_t k = 0; k < sizeof DENY / sizeof *DENY; k++) gl_push(x, DENY[k]);
}

/* ------------------------------------------------------------------ library folders */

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

/* lowercase, '/' to '\' */
static void fold(wchar_t *s)
{
    for (; *s; s++) { *s = (wchar_t)towlower((wint_t)*s); if (*s == L'/') *s = L'\\'; }
}

static void lib_add(const wchar_t *m)
{
    if (g_nlib >= 32 || !*m) return;
    size_t n = wcslen(m);
    if (n > 150) return;
    wcscpy(g_lib[g_nlib], m);
    fold(g_lib[g_nlib]);
    if (g_lib[g_nlib][n - 1] != L'\\') wcscat(g_lib[g_nlib], L"\\");
    g_nlib++;
}

void gl_libs_init(const wchar_t *csv)
{
    g_nlib = 0;
    for (size_t i = 0; i < sizeof LIB_DEFAULT / sizeof *LIB_DEFAULT; i++) lib_add(LIB_DEFAULT[i]);
    if (!csv) return;
    wchar_t buf[1024], *ctx = NULL;
    wcsncpy(buf, csv, 1023);
    buf[1023] = 0;
    for (wchar_t *t = wcstok(buf, L",;", &ctx); t; t = wcstok(NULL, L",;", &ctx)) lib_add(trim(t));
}

int gl_in_lib(const wchar_t *path)
{
    wchar_t p[1024];
    wcsncpy(p, path, 1023);
    p[1023] = 0;
    fold(p);
    for (size_t i = 0; i < sizeof LIB_EXCLUDE / sizeof *LIB_EXCLUDE; i++) if (wcsstr(p, LIB_EXCLUDE[i])) return 0;
    for (int i = 0; i < g_nlib; i++) if (wcsstr(p, g_lib[i])) return 1;
    return 0;
}
