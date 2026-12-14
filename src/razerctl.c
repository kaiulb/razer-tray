/* razerctl - console tool for the Razer devices handled by razer-tray (probe, test, scripting). */
#include "razer.h"
#include "games.h"
#include <stdarg.h>
#include <setupapi.h>
#include <hidsdi.h>
#include <hidpi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static void usage(void)
{
    puts("razerctl [-v|-vv] <command>\n"
         "  list                              all VID 1532 HID collections, marks the control interface\n"
         "  status                            firmware, mode, battery, polling, lighting per device\n"
         "  poll <dev> <hz> [live]            125 250 500 1000 2000 4000 8000; stored slot unless \"live\"\n"
         "  games                             NVIDIA DRS game list size + game currently running\n"
         "  white <dev> [percent]             static white (default 100 %), only writes what differs\n"
         "  off <dev>                         lighting off\n"
         "  mode <dev> <normal|driver>        device mode (Synapse uses driver = 3)\n"
         "  raw <dev> <size> <class> <id> [args...]   hex bytes, prints the response\n"
         "<dev> = mouse | keyboard | 4-digit hex PID (00c0, 00c1, 026b)\n"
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

static const rz_dev *select_dev(const rz_dev *devs, int n, const char *s)
{
    if (!_stricmp(s, "mouse")) return rz_pick(devs, n, RZ_MOUSE);
    if (!_stricmp(s, "keyboard") || !_stricmp(s, "kbd")) return rz_pick(devs, n, RZ_KEYBOARD);
    unsigned pid = (unsigned)strtoul(s, NULL, 16);
    for (int i = 0; i < n; i++) if (devs[i].model->pid == pid) return &devs[i];
    return NULL;
}

static int cmd_list(void)
{
    GUID guid;
    HidD_GetHidGuid(&guid);
    HDEVINFO set = SetupDiGetClassDevsW(&guid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    rz_dev devs[8];
    int n = rz_find(devs, 8);
    SP_DEVICE_INTERFACE_DATA ifd = { .cbSize = sizeof ifd };
    printf("%-4s %-9s %-5s %-4s %-4s %-4s  %s\n", "ctl", "usage", "in", "out", "feat", "", "path");
    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(set, NULL, &guid, i, &ifd); i++) {
        union { SP_DEVICE_INTERFACE_DETAIL_DATA_W d; BYTE raw[sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W) + 1024]; } det;
        det.d.cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (!SetupDiGetDeviceInterfaceDetailW(set, &ifd, &det.d, sizeof det, NULL, NULL)) continue;
        if (!wcsstr(det.d.DevicePath, L"1532")) continue;
        HANDLE h = CreateFileW(det.d.DevicePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        HIDP_CAPS caps = {0};
        if (h != INVALID_HANDLE_VALUE) {
            PHIDP_PREPARSED_DATA pp;
            if (HidD_GetPreparsedData(h, &pp)) { HidP_GetCaps(pp, &caps); HidD_FreePreparsedData(pp); }
            CloseHandle(h);
        }
        int ctl = 0;
        for (int k = 0; k < n; k++) if (!_wcsicmp(devs[k].path, det.d.DevicePath)) ctl = 1;
        printf("%-4s %04X:%04X %-5u %-4u %-4u       %ls\n", ctl ? "*" : "", caps.UsagePage, caps.Usage,
               caps.InputReportByteLength, caps.OutputReportByteLength, caps.FeatureReportByteLength, det.d.DevicePath);
    }
    SetupDiDestroyDeviceInfoList(set);
    return 0;
}

static void show_rc(const char *what, int rc) { printf("  %-12s %s (%d)\n", what, rz_strerr(rc), rc); }

static int cmd_status(const rz_dev *devs, int n)
{
    if (!n) { puts("no supported Razer device found"); return 1; }
    for (int i = 0; i < n; i++) {
        const rz_dev *d = &devs[i];
        int a, b, rc;
        printf("%s  [1532:%04X]\n", d->model->name, d->model->pid);
        if ((rc = rz_firmware(d, &a, &b)) == RZ_OK) printf("  firmware     v%d.%d\n", a, b); else show_rc("firmware", rc);
        if (rc == RZ_ST_TIMEOUT) { puts("  (wireless device not reachable, skipping)"); continue; }
        if ((rc = rz_get_mode(d, &a)) == RZ_OK) printf("  mode         %d (%s)\n", a, a == 0 ? "normal" : a == 3 ? "driver/Synapse" : "?");
        else show_rc("mode", rc);
        if ((rc = rz_get_poll(d, RZ_POLL_LIVE, &a)) == RZ_OK) printf("  polling      %d Hz live", a); else show_rc("polling", rc);
        if (rc == RZ_OK && rz_get_poll(d, RZ_POLL_STORED, &b) == RZ_OK) printf(", %d Hz stored\n", b); else if (rc == RZ_OK) printf("\n");
        if (d->model->kind == RZ_MOUSE) {
            if ((rc = rz_battery(d, &a)) == RZ_OK) printf("  battery      %d %%\n", a); else show_rc("battery", rc);
            if ((rc = rz_charging(d, &a)) == RZ_OK) printf("  charging     %d (%s)\n", a, a == 0 ? "no / full" : a == 1 ? "charging" : a == 4 ? "fast charging" : a == 5 ? "full charging" : "other");
            else show_rc("charging", rc);
        }
        uint8_t rl[80];
        if ((rc = rz_cmd(d, 0x50, 0x0F, 0x80, NULL, 0, rl)) == RZ_OK) {   /* Get Chroma Region ID List */
            printf("  regions raw ");
            for (int k = 0; k < 12; k++) printf(" %02X", rl[k]);
            printf("\n");
        } else show_rc("regions", rc);
        for (int region = 0; region <= 5; region += 5) {
            uint8_t fx, rgb[3];
            char label[32];
            snprintf(label, sizeof label, "effect r%d", region);
            if ((rc = rz_get_effect(d, region, &fx, rgb)) == RZ_OK) printf("  %-12s fx=%u rgb=%02X%02X%02X\n", label, fx, rgb[0], rgb[1], rgb[2]);
            else show_rc(label, rc);
            snprintf(label, sizeof label, "bright r%d", region);
            if ((rc = rz_get_brightness(d, region, &a)) == RZ_OK) printf("  %-12s %d/255\n", label, a); else show_rc(label, rc);
        }
    }
    return 0;
}

int main(int argc, char **argv)
{
    int ai = 1;
    while (ai < argc && argv[ai][0] == '-') {
        if (!strcmp(argv[ai], "-v")) rz_verbose = 1;
        else if (!strcmp(argv[ai], "-vv")) rz_verbose = 2;
        else { usage(); return 2; }
        ai++;
    }
    if (ai >= argc) { usage(); return 2; }
    const char *cmd = argv[ai++];
    if (!strcmp(cmd, "list")) return cmd_list();
    if (!strcmp(cmd, "games")) return cmd_games();

    rz_dev devs[8];
    int n = rz_find(devs, 8);
    if (!strcmp(cmd, "status")) return cmd_status(devs, n);

    if (ai >= argc) { usage(); return 2; }
    const rz_dev *d = select_dev(devs, n, argv[ai++]);
    if (!d) { fprintf(stderr, "device not found\n"); return 1; }
    int rc = RZ_E_ARG, changed = 0;

    if (!strcmp(cmd, "poll") && ai < argc) {
        int slot = (ai + 1 < argc && !_stricmp(argv[ai + 1], "live")) ? RZ_POLL_LIVE : RZ_POLL_STORED;
        rc = rz_ensure_poll(d, slot, atoi(argv[ai]), &changed);
        if (rc == RZ_OK) printf("%s: %s Hz %s (%s)\n", d->model->name, argv[ai], changed ? "set" : "already set", slot ? "stored" : "live");
    } else if (!strcmp(cmd, "white")) {
        int pct = ai < argc ? atoi(argv[ai]) : 100;
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        rc = rz_ensure_static(d, 255, 255, 255, pct * 255 / 100, &changed);
        if (rc == RZ_OK) printf("%s: static white %d %% %s\n", d->model->name, pct, changed ? "set" : "already set");
    } else if (!strcmp(cmd, "off")) {
        rc = rz_set_off(d, RZ_REGION_BACKLIGHT);
        if (rc == RZ_ST_UNSUPPORTED || rc == RZ_ST_FAIL) rc = rz_set_off(d, RZ_REGION_ALL);
        if (rc == RZ_OK) printf("%s: lighting off\n", d->model->name);
    } else if (!strcmp(cmd, "mode") && ai < argc) {
        rc = rz_set_mode(d, !_stricmp(argv[ai], "driver") ? 3 : !_stricmp(argv[ai], "normal") ? 0 : atoi(argv[ai]));
        if (rc == RZ_OK) printf("%s: mode %s\n", d->model->name, argv[ai]);
    } else if (!strcmp(cmd, "raw") && ai + 2 < argc) {
        uint8_t size = (uint8_t)strtoul(argv[ai], NULL, 16), cls = (uint8_t)strtoul(argv[ai + 1], NULL, 16),
                id = (uint8_t)strtoul(argv[ai + 2], NULL, 16), args[80] = {0}, r[80];
        int na = 0;
        for (int k = ai + 3; k < argc && na < 80; k++) args[na++] = (uint8_t)strtoul(argv[k], NULL, 16);
        rc = rz_cmd(d, size, cls, id, args, na, r);
        printf("status: %s (%d)\ndata:", rz_strerr(rc), rc);
        for (int k = 0; k < (size > 0 && size <= 80 ? size : 16); k++) printf(" %02X", r[k]);
        printf("\n");
        return rc == RZ_OK ? 0 : 1;
    } else {
        usage();
        return 2;
    }
    if (rc != RZ_OK) { fprintf(stderr, "%s: %s (%d)\n", d->model->name, rz_strerr(rc), rc); return 1; }
    return 0;
}
