/* razerctl - console tool for razer-tray: list/probe devices, test commands, script settings. */
#include "razer.h"
#include "games.h"
#include "version.h"
#include <setupapi.h>
#include <hidsdi.h>
#include <hidpi.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static void usage(void)
{
    puts("razerctl " RT_VERSION_STR " [-v|-vv] <command>\n"
         "  list                              detected devices (kind, USB id, control interface)\n"
         "  status                            probe every device: firmware, features, polling, battery, lighting\n"
         "  poll <dev> <hz> [live]            set polling rate (stored slot unless \"live\"; legacy devices: 125/500/1000)\n"
         "  white <dev> [percent]             static white on every lighting zone, only writes what differs\n"
         "  off <dev>                         lighting off on every zone\n"
         "  mode <dev> <normal|driver>        device mode (Synapse uses driver = 3)\n"
         "  dpi <dev> [x[,y]] [live]          show or set the current DPI (stored slot unless \"live\")\n"
         "  stages <dev> [active [v1,v2,...]] show or set DPI stages (active stage is 1-based)\n"
         "  raw <dev> <size> <class> <id> [args...]   hex bytes, prints the response\n"
         "  games                             running game (+ every candidate with -v)\n"
         "  version                           print the version\n"
         "<dev> = mouse | keyboard | 4-digit hex USB product id | #index from 'list'\n"
         "exit code: 0 ok, 1 device error, 2 usage");
}

static void plog(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
}

static void pline(const char *l) { puts(l); }

static int cmd_games(void)
{
    wchar_t cache[MAX_PATH];
    GetTempPathW(MAX_PATH, cache);
    wcscat(cache, L"razerctl-nvidia-games.txt");
    int n = games_sync(cache, NULL, NULL, NULL, plog);
    char name[128];
    const char *why = "";
    if (games_scan_ex(name, sizeof name, &why, 0)) printf("running game (this session): %s (%s)\n", name, why);
    else if (games_scan_ex(name, sizeof name, &why, GS_ANY_SESSION | GS_NO_WINDOW))
        printf("game candidate in another session (window not checked): %s (%s)\n", name, why);
    else printf("no game running\n");
    if (rz_verbose) { puts(""); games_explain(pline); }
    return n < 0;
}

static rz_dev *select_dev(rz_dev *devs, int n, const char *s)
{
    if (s[0] == '#') { int i = atoi(s + 1); return i >= 0 && i < n ? &devs[i] : NULL; }
    rz_kind want = !_stricmp(s, "mouse") ? RZ_MOUSE : (!_stricmp(s, "keyboard") || !_stricmp(s, "kbd")) ? RZ_KEYBOARD : (rz_kind)-1;
    if ((int)want >= 0) {
        rz_dev *best = NULL;   /* prefer an awake device of that kind */
        for (int i = 0; i < n; i++) {
            if (devs[i].kind != want) continue;
            if (!best) best = &devs[i];
            if (rz_probe(&devs[i]) == RZ_OK) return &devs[i];
        }
        return best;
    }
    unsigned pid = (unsigned)strtoul(s, NULL, 16);
    for (int i = 0; i < n; i++) if (devs[i].pid == pid) return &devs[i];
    return NULL;
}

static int cmd_list(rz_dev *devs, int n)
{
    if (!n) { puts("no Razer device with a control interface found"); return 1; }
    for (int i = 0; i < n; i++)
        printf("#%d  %-8s 1532:%04X  %s\n     %ls\n", i, rz_kind_name(devs[i].kind), devs[i].pid, devs[i].name, devs[i].path);
    return 0;
}

static void print_stages(const rz_dev *d)
{
    rz_stages st;
    int rc = rz_get_stages(d, 1, &st);
    if (rc != RZ_OK) { printf("  DPI stages    %s (%d)\n", rz_strerr(rc), rc); return; }
    printf("  DPI stages   ");
    for (int i = 0; i < st.n; i++) printf(" %s%d%s", i + 1 == st.active ? "[" : "", st.x[i], i + 1 == st.active ? "]" : "");
    printf("   (active %d of %d)\n", st.active, st.n);
}

static void show_rc(const char *what, int rc) { printf("  %-13s %s (%d)\n", what, rz_strerr(rc), rc); }

static void print_zones(const char *label, uint32_t mask)
{
    printf("  %-13s", label);
    if (!mask) printf(" none");
    for (int z = 0; z < 32; z++) if (mask & (1u << z)) printf(" %d", z);
    printf("\n");
}

static int cmd_status(rz_dev *devs, int n)
{
    if (!n) { puts("no Razer device with a control interface found"); return 1; }
    for (int i = 0; i < n; i++) {
        rz_dev *d = &devs[i];
        int a, b, rc;
        printf("#%d %s  [1532:%04X, %s]\n", i, d->name, d->pid, rz_kind_name(d->kind));
        if (rz_probe(d) != RZ_OK) { puts("  (wireless device not reachable: asleep or off)"); continue; }
        printf("  firmware      v%d.%d\n", d->caps.fw_major, d->caps.fw_minor);
        printf("  features      mode:%s battery:%s polling:%s lighting:%s\n", d->caps.has_mode ? "yes" : "no",
               d->caps.battery ? "yes" : "no",
               d->caps.poll == RZ_POLL_HS ? "high-speed (125-8000)" : d->caps.poll == RZ_POLL_LEGACY ? "legacy (125/500/1000)" : "no",
               d->caps.regions ? "chroma zones" : d->caps.leds ? "LED zones" : "none");
        if (d->caps.has_mode && rz_get_mode(d, &a) == RZ_OK) printf("  mode          %d (%s)\n", a, a == 0 ? "normal" : a == 3 ? "driver/Synapse" : "?");
        if (d->caps.poll) {
            if ((rc = rz_get_poll(d, RZ_POLL_LIVE, &a)) == RZ_OK) {
                printf("  polling       %d Hz", a);
                if (d->caps.poll == RZ_POLL_HS && rz_get_poll(d, RZ_POLL_STORED, &b) == RZ_OK) printf(" live, %d Hz stored", b);
                printf("\n");
            } else show_rc("polling", rc);
        }
        if (d->caps.battery) {
            if ((rc = rz_battery(d, &a)) == RZ_OK) printf("  battery       %d %%\n", a); else show_rc("battery", rc);
            if ((rc = rz_charging(d, &a)) == RZ_OK) printf("  charging      %d (%s)\n", a, a == 0 ? "no / full" : a == 1 ? "charging" : a == 4 ? "fast charging" : a == 5 ? "full charging" : "other");
        }
        if (d->caps.regions) {
            print_zones("chroma zones", d->caps.regions);
            for (int z = 0; z < 32; z++) {
                if (!(d->caps.regions & (1u << z))) continue;
                uint8_t fx, rgb[3];
                if (rz_get_effect(d, z, &fx, rgb) == RZ_OK && rz_get_brightness(d, z, &a) == RZ_OK)
                    printf("  zone %-8d effect %u rgb %02X%02X%02X brightness %d/255\n", z, fx, rgb[0], rgb[1], rgb[2], a);
            }
        }
        if (d->caps.leds) print_zones("LED zones", d->caps.leds);
        if (d->caps.dpi) {
            int x, y, lx, ly;
            if (rz_get_dpi(d, 1, &x, &y) == RZ_OK) {
                printf("  DPI           %d x %d stored", x, y);
                if (rz_get_dpi(d, 0, &lx, &ly) == RZ_OK) printf(", %d x %d live", lx, ly);
                printf("\n");
            }
        }
        if (d->caps.stages) print_stages(d);
    }
    return 0;
}

int main(int argc, char **argv)
{
    int ai = 1;
    while (ai < argc && argv[ai][0] == '-' && strcmp(argv[ai], "--version")) {
        if (!strcmp(argv[ai], "-v")) rz_verbose = 1;
        else if (!strcmp(argv[ai], "-vv")) rz_verbose = 2;
        else { usage(); return 2; }
        ai++;
    }
    if (ai >= argc) { usage(); return 2; }
    const char *cmd = argv[ai++];
    if (!strcmp(cmd, "version") || !strcmp(cmd, "--version")) { puts("razerctl " RT_VERSION_STR); return 0; }
    if (!strcmp(cmd, "games")) return cmd_games();

    rz_dev devs[RZ_MAX_DEV];
    int n = rz_find(devs, RZ_MAX_DEV);
    if (!strcmp(cmd, "list")) return cmd_list(devs, n);
    if (!strcmp(cmd, "status")) return cmd_status(devs, n);

    if (ai >= argc) { usage(); return 2; }
    rz_dev *d = select_dev(devs, n, argv[ai++]);
    if (!d) { fprintf(stderr, "device not found\n"); return 1; }
    if (!d->caps.probed && rz_probe(d) != RZ_OK && strcmp(cmd, "raw")) {
        fprintf(stderr, "%s: not reachable (asleep or off)\n", d->name);
        return 1;
    }
    int rc = RZ_E_ARG, changed = 0, applied = 0;

    if (!strcmp(cmd, "poll") && ai < argc) {
        int slot = (ai + 1 < argc && !_stricmp(argv[ai + 1], "live")) ? RZ_POLL_LIVE : RZ_POLL_STORED;
        rc = rz_ensure_poll(d, slot, atoi(argv[ai]), &changed, &applied);
        if (rc == RZ_OK) printf("%s: %d Hz %s (%s)\n", d->name, applied, changed ? "set" : "already set",
                                d->caps.poll == RZ_POLL_LEGACY ? "legacy" : slot ? "stored" : "live");
    } else if (!strcmp(cmd, "white")) {
        int pct = ai < argc ? atoi(argv[ai]) : 100;
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        rc = rz_ensure_static(d, 255, 255, 255, pct * 255 / 100, &changed);
        if (rc == RZ_OK) printf("%s: static white %d %% %s\n", d->name, pct, changed ? "set" : "already set");
    } else if (!strcmp(cmd, "off")) {
        rc = rz_ensure_off(d, &changed);
        if (rc == RZ_OK) printf("%s: lighting %s\n", d->name, !rz_has_lighting(d) ? "none to switch off" : changed ? "switched off" : "already off");
    } else if (!strcmp(cmd, "dpi")) {
        int x = 0, y = 0;
        if (ai >= argc) {
            rc = rz_get_dpi(d, 1, &x, &y);
            if (rc == RZ_OK) printf("%s: %d x %d DPI (stored)\n", d->name, x, y);
        } else {
            x = atoi(argv[ai]);
            const char *comma = strchr(argv[ai], ',');
            y = comma ? atoi(comma + 1) : x;
            int slot = (ai + 1 < argc && !_stricmp(argv[ai + 1], "live")) ? 0 : 1;
            rc = rz_set_dpi(d, slot, x, y);
            if (rc == RZ_OK) printf("%s: %d x %d DPI set (%s)\n", d->name, x, y, slot ? "stored" : "live");
        }
    } else if (!strcmp(cmd, "stages")) {
        rz_stages st;
        if ((rc = rz_get_stages(d, 1, &st)) == RZ_OK && ai < argc) {
            st.active = atoi(argv[ai]);
            if (ai + 1 < argc) {                     /* new values */
                char buf[128];
                snprintf(buf, sizeof buf, "%s", argv[ai + 1]);
                st.n = 0;
                for (char *tok = strtok(buf, ","); tok && st.n < RZ_MAX_STAGES; tok = strtok(NULL, ",")) {
                    st.id[st.n] = (uint8_t)(st.n + 1);
                    st.x[st.n] = st.y[st.n] = (uint16_t)atoi(tok);
                    st.n++;
                }
            }
            rc = rz_set_stages(d, 1, &st);
            if (rc == RZ_OK && d->caps.dpi && st.active >= 1 && st.active <= st.n)
                rz_set_dpi(d, 1, st.x[st.active - 1], st.y[st.active - 1]);
        }
        if (rc == RZ_OK) print_stages(d);
    } else if (!strcmp(cmd, "mode") && ai < argc) {
        rc = rz_set_mode(d, !_stricmp(argv[ai], "driver") ? 3 : !_stricmp(argv[ai], "normal") ? 0 : atoi(argv[ai]));
        if (rc == RZ_OK) printf("%s: mode %s\n", d->name, argv[ai]);
    } else if (!strcmp(cmd, "raw") && ai + 2 < argc) {
        uint8_t size = (uint8_t)strtoul(argv[ai], NULL, 16), cls = (uint8_t)strtoul(argv[ai + 1], NULL, 16),
                id = (uint8_t)strtoul(argv[ai + 2], NULL, 16), args[80] = {0}, r[80] = {0};
        int na = 0, rs = 0;
        for (int k = ai + 3; k < argc && na < 80; k++) args[na++] = (uint8_t)strtoul(argv[k], NULL, 16);
        rc = rz_cmd_ex(d, size, cls, id, args, na, r, &rs);
        printf("status: %s (%d), size %d\ndata:", rz_strerr(rc), rc, rs);
        for (int k = 0; k < (rs > 0 && rs <= 80 ? rs : 16); k++) printf(" %02X", r[k]);
        printf("\n");
        return rc == RZ_OK ? 0 : 1;
    } else {
        usage();
        return 2;
    }
    if (rc != RZ_OK) { fprintf(stderr, "%s: %s (%d)\n", d->name, rz_strerr(rc), rc); return 1; }
    return 0;
}
