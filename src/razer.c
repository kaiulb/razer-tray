/* razer.c - see razer.h. */
#include "razer.h"
#include <setupapi.h>
#include <cfgmgr32.h>
#include <hidsdi.h>
#include <hidpi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

int rz_verbose = 0;

#define REPORT_LEN 91   /* report id 0 + 90 byte Razer report */

/* Known devices: names and kind overrides only. Everything else is detected at runtime.
 * (Synapse product ids are the decimal USB PIDs, e.g. 193 = 0x00C1.) */
static const struct { uint16_t pid; rz_kind kind; const char *name; } QUIRKS[] = {
    { 0x00C0, RZ_MOUSE,    "Razer Viper V3 Pro (wired)" },
    { 0x00C1, RZ_MOUSE,    "Razer Viper V3 Pro (wireless)" },
    { 0x026B, RZ_KEYBOARD, "Razer Huntsman V2 TKL" },
};

const char *rz_kind_name(rz_kind k) { return k == RZ_MOUSE ? "mouse" : k == RZ_KEYBOARD ? "keyboard" : "other"; }

const char *rz_strerr(int rc)
{
    switch (rc) {
    case RZ_OK:             return "ok";
    case RZ_ST_BUSY:        return "device busy";
    case RZ_ST_FAIL:        return "command failed";
    case RZ_ST_TIMEOUT:     return "no answer from wireless device (asleep or off)";
    case RZ_ST_UNSUPPORTED: return "command not supported";
    case RZ_E_OPEN:         return "cannot open device";
    case RZ_E_IO:           return "HID I/O error";
    case RZ_E_NORESP:       return "no response";
    case RZ_E_ARG:          return "invalid argument";
    default:                return "unknown status";
    }
}

/* ------------------------------------------------------------------ discovery */

typedef struct {
    wchar_t path[512], parent[200];
    uint16_t pid;
    int mi;                    /* USB interface number, -1 if none */
    USHORT page, usage;
    int feat;
} hidcoll;

/* walk up from the HID collection to the physical USB device (skipping the per-interface node) */
static void physical_parent(DEVINST inst, wchar_t *out, size_t cap)
{
    DEVINST cur = inst, par;
    wchar_t id[MAX_DEVICE_ID_LEN];
    out[0] = 0;
    for (int depth = 0; depth < 4 && CM_Get_Parent(&par, cur, 0) == CR_SUCCESS; depth++, cur = par) {
        if (CM_Get_Device_IDW(par, id, MAX_DEVICE_ID_LEN, 0) != CR_SUCCESS) break;
        wcsncpy(out, id, cap - 1);
        out[cap - 1] = 0;
        if (!_wcsnicmp(id, L"USB\\", 4) && !wcsstr(id, L"&MI_") && !wcsstr(id, L"&mi_")) return;
        if (_wcsnicmp(id, L"USB\\", 4) && _wcsnicmp(id, L"HID\\", 4)) return;   /* Bluetooth etc.: stop at first non-HID */
    }
}

static int collect(hidcoll *out, int max)
{
    GUID guid;
    HidD_GetHidGuid(&guid);
    HDEVINFO set = SetupDiGetClassDevsW(&guid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return 0;
    int n = 0;
    SP_DEVICE_INTERFACE_DATA ifd = { .cbSize = sizeof ifd };
    for (DWORD i = 0; n < max && SetupDiEnumDeviceInterfaces(set, NULL, &guid, i, &ifd); i++) {
        union { SP_DEVICE_INTERFACE_DETAIL_DATA_W d; BYTE raw[sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W) + 1024]; } det;
        det.d.cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        SP_DEVINFO_DATA dev = { .cbSize = sizeof dev };
        if (!SetupDiGetDeviceInterfaceDetailW(set, &ifd, &det.d, sizeof det, NULL, &dev)) continue;
        wchar_t low[512];
        size_t k;
        for (k = 0; det.d.DevicePath[k] && k < 511; k++) low[k] = towlower(det.d.DevicePath[k]);
        low[k] = 0;
        if (wcsncmp(low, L"\\\\?\\hid#", 8) != 0) continue;     /* skips Razer's RZVIRTUAL collections */
        const wchar_t *v = wcsstr(low, L"vid_1532&pid_");
        if (!v) continue;
        hidcoll *c = &out[n];
        memset(c, 0, sizeof *c);
        c->pid = (uint16_t)wcstoul(v + 13, NULL, 16);
        const wchar_t *m = wcsstr(low, L"&mi_");
        c->mi = m ? (int)wcstoul(m + 4, NULL, 16) : -1;
        wcsncpy(c->path, det.d.DevicePath, 511);
        physical_parent(dev.DevInst, c->parent, 200);
        HANDLE h = CreateFileW(c->path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            PHIDP_PREPARSED_DATA pp;
            HIDP_CAPS caps;
            if (HidD_GetPreparsedData(h, &pp)) {
                if (HidP_GetCaps(pp, &caps) == HIDP_STATUS_SUCCESS) {
                    c->page = caps.UsagePage;
                    c->usage = caps.Usage;
                    c->feat = caps.FeatureReportByteLength;
                }
                HidD_FreePreparsedData(pp);
            }
            CloseHandle(h);
        }
        if (rz_verbose) fwprintf(stderr, L"  hid %04X mi=%d usage=%04X:%04X feat=%d parent=%ls\n",
                                 c->pid, c->mi, c->page, c->usage, c->feat, c->parent);
        n++;
    }
    SetupDiDestroyDeviceInfoList(set);
    return n;
}

/* RAZER_NO_QUIRKS=1 ignores the table, to test detection as for an unknown device */
static int use_quirks(void) { return !getenv("RAZER_NO_QUIRKS"); }

static rz_kind classify(const hidcoll *c, int n, const wchar_t *parent, uint16_t pid)
{
    if (use_quirks())
        for (size_t q = 0; q < sizeof QUIRKS / sizeof *QUIRKS; q++) if (QUIRKS[q].pid == pid) return QUIRKS[q].kind;
    /* Razer convention: the first interface carries the device's own role; extra interfaces add
     * keyboard (macros) or mouse collections to the other kind of device. */
    int minmi = 99, mouse0 = 0, kbd0 = 0, mouse = 0, kbd = 0;
    for (int i = 0; i < n; i++) if (!wcscmp(c[i].parent, parent) && c[i].mi >= 0 && c[i].mi < minmi) minmi = c[i].mi;
    for (int i = 0; i < n; i++) {
        if (wcscmp(c[i].parent, parent)) continue;
        int is_m = c[i].page == 1 && c[i].usage == 2, is_k = c[i].page == 1 && c[i].usage == 6;
        mouse |= is_m; kbd |= is_k;
        if (c[i].mi == minmi || c[i].mi < 0) { mouse0 |= is_m; kbd0 |= is_k; }
    }
    if (mouse0) return RZ_MOUSE;
    if (kbd0) return RZ_KEYBOARD;
    if (mouse && !kbd) return RZ_MOUSE;
    if (kbd && !mouse) return RZ_KEYBOARD;
    return RZ_OTHER;
}

static void device_name(rz_dev *d)
{
    for (size_t q = 0; use_quirks() && q < sizeof QUIRKS / sizeof *QUIRKS; q++)
        if (QUIRKS[q].pid == d->pid) { snprintf(d->name, sizeof d->name, "%s", QUIRKS[q].name); return; }
    wchar_t w[128] = L"";
    HANDLE h = CreateFileW(d->path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        if (!HidD_GetProductString(h, w, sizeof w)) w[0] = 0;
        CloseHandle(h);
    }
    if (w[0]) WideCharToMultiByte(CP_UTF8, 0, w, -1, d->name, sizeof d->name, NULL, NULL);
    else snprintf(d->name, sizeof d->name, "Razer %s %04X", rz_kind_name(d->kind), d->pid);
}

int rz_find(rz_dev *out, int max)
{
    enum { MAXC = 128 };
    hidcoll *c = calloc(MAXC, sizeof *c);
    int nc = collect(c, MAXC), n = 0;
    for (int i = 0; i < nc && n < max; i++) {
        if (c[i].feat != REPORT_LEN) continue;
        int seen = 0;   /* one control collection per physical device: the lowest interface number */
        for (int k = 0; k < n; k++) if (!wcscmp(out[k].parent, c[i].parent)) seen = 1;
        if (seen) continue;
        int best = i;
        for (int j = 0; j < nc; j++)
            if (c[j].feat == REPORT_LEN && !wcscmp(c[j].parent, c[i].parent) && c[j].mi < c[best].mi) best = j;
        rz_dev *d = &out[n++];
        memset(d, 0, sizeof *d);
        d->pid = c[best].pid;
        wcscpy(d->path, c[best].path);
        wcscpy(d->parent, c[best].parent);
        d->kind = classify(c, nc, d->parent, d->pid);
        device_name(d);
    }
    free(c);
    /* mice first, then keyboards, then others (stable) */
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0; j--) {
            int a = out[j - 1].kind == RZ_OTHER ? 3 : out[j - 1].kind, b = out[j].kind == RZ_OTHER ? 3 : out[j].kind;
            if (a <= b) break;
            rz_dev t = out[j]; out[j] = out[j - 1]; out[j - 1] = t;
        }
    return n;
}

/* ------------------------------------------------------------------ transport */

static volatile LONG g_tid = 0;

int rz_cmd_ex(const rz_dev *d, uint8_t size, uint8_t cls, uint8_t id,
              const uint8_t *args, int nargs, uint8_t *resp, int *resp_size)
{
    if (!d || nargs < 0 || nargs > 80) return RZ_E_ARG;
    HANDLE h = CreateFileW(d->path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return RZ_E_OPEN;
    /* adaptive waits: wired devices answer within a few ms, dongles need 20-40 ms */
    static const DWORD waits[] = { 2, 3, 5, 8, 12, 20 };
    int rc = RZ_E_NORESP;

    for (int send = 0; send < 3; send++) {
        uint8_t req[REPORT_LEN] = {0}, rsp[REPORT_LEN];
        uint8_t tid = (uint8_t)(InterlockedIncrement(&g_tid) % 31);   /* Synapse cycles 0..30 */
        req[2] = tid;
        req[6] = size;
        req[7] = cls;
        req[8] = id;
        if (nargs) memcpy(req + 9, args, nargs);
        uint8_t crc = 0;
        for (int i = 3; i < 89; i++) crc ^= req[i];      /* XOR of report bytes 2..87 */
        req[89] = crc;
        if (rz_verbose > 1) {
            fprintf(stderr, "  > tid=%u size=%u cmd=%02X:%02X args:", tid, size, cls, id);
            for (int i = 0; i < nargs && i < 12; i++) fprintf(stderr, " %02X", args[i]);
            fprintf(stderr, "\n");
        }
        if (!HidD_SetFeature(h, req, REPORT_LEN)) { rc = RZ_E_IO; Sleep(10); continue; }

        int resend = 0;
        DWORD waited = 0;
        for (int p = 0; waited < 900; p++) {
            DWORD w = waits[p < 6 ? p : 5];
            Sleep(w);
            waited += w;
            memset(rsp, 0, sizeof rsp);
            if (!HidD_GetFeature(h, rsp, REPORT_LEN)) { rc = RZ_E_IO; continue; }
            if (rz_verbose > 1)
                fprintf(stderr, "  < st=%u tid=%u size=%u cmd=%02X:%02X data: %02X %02X %02X %02X\n",
                        rsp[1], rsp[2], rsp[6], rsp[7], rsp[8], rsp[9], rsp[10], rsp[11], rsp[12]);
            if (rsp[2] != tid || rsp[7] != cls || rsp[8] != id) {
                if (rsp[1] == RZ_ST_BUSY || rsp[1] == RZ_ST_NEW) continue;   /* not processed yet */
                resend = 1;
                break;
            }
            if (rsp[1] == RZ_ST_BUSY || rsp[1] == RZ_ST_NEW) continue;
            rc = rsp[1] == RZ_ST_OK ? RZ_OK : rsp[1];
            if (resp) memcpy(resp, rsp + 9, 80);
            if (resp_size) *resp_size = rsp[6];
            CloseHandle(h);
            return rc;
        }
        if (!resend) { if (rc == RZ_E_NORESP) rc = RZ_ST_BUSY; break; }
    }
    CloseHandle(h);
    return rc;
}

int rz_cmd(const rz_dev *d, uint8_t size, uint8_t cls, uint8_t id, const uint8_t *args, int nargs, uint8_t *resp)
{
    return rz_cmd_ex(d, size, cls, id, args, nargs, resp, NULL);
}

/* ------------------------------------------------------------------ basic commands */

int rz_battery(const rz_dev *d, int *pct)
{
    uint8_t a[1] = { 0 }, r[80];                        /* battery id 0 */
    int rc = rz_cmd(d, 0x02, 0x07, 0x80, a, 1, r);      /* Get Battery Level */
    if (rc == RZ_OK) *pct = r[1] * 100 / 255;
    return rc;
}

int rz_charging(const rz_dev *d, int *state)
{
    uint8_t a[1] = { 0 }, r[80];
    int rc = rz_cmd(d, 0x02, 0x07, 0x84, a, 1, r);      /* Get Device Charging Status */
    if (rc == RZ_OK) *state = r[1];
    return rc;
}

int rz_firmware(const rz_dev *d, int *major, int *minor)
{
    uint8_t r[80];
    int rc = rz_cmd(d, 0x02, 0x00, 0x81, NULL, 0, r);   /* Get Firmware Version */
    if (rc == RZ_OK) { *major = r[0]; *minor = r[1]; }
    return rc;
}

int rz_get_mode(const rz_dev *d, int *mode)
{
    uint8_t r[80];
    int rc = rz_cmd(d, 0x02, 0x00, 0x84, NULL, 0, r);   /* Get Device Mode */
    if (rc == RZ_OK) *mode = r[0];
    return rc;
}

int rz_set_mode(const rz_dev *d, int mode)
{
    uint8_t a[2] = { (uint8_t)mode, 0 };
    return rz_cmd(d, 0x02, 0x00, 0x04, a, 2, NULL);     /* Set Device Mode */
}

/* ------------------------------------------------------------------ probing */

static const int LEGACY_LED_IDS[] = { 0x01, 0x03, 0x04, 0x05, 0x10, 0x11 };   /* scroll, battery, logo, backlight, right, left */

int rz_probe(rz_dev *d)
{
    rz_caps c = {0};
    uint8_t r[80];
    int rc = rz_firmware(d, &c.fw_major, &c.fw_minor);
    if (rc == RZ_ST_TIMEOUT) return rc;                 /* wireless device asleep: try again later */
    int v;
    c.has_mode = rz_get_mode(d, &v) == RZ_OK;
    rc = rz_battery(d, &v);
    c.battery = rc == RZ_OK || rc == RZ_ST_TIMEOUT;
    uint8_t slot[1] = { RZ_POLL_STORED };
    if (rz_cmd(d, 0x02, 0x00, 0xC0, slot, 1, r) == RZ_OK) c.poll = RZ_POLL_HS;          /* USB High Speed Polling */
    else if (rz_cmd(d, 0x01, 0x00, 0x85, NULL, 0, r) == RZ_OK) c.poll = RZ_POLL_LEGACY; /* Device Polling Period */
    /* Get Chroma Region ID List: 5-byte entries [region, update rate, data type, columns, rows] */
    int sz = 0;
    if (rz_cmd_ex(d, 0x50, 0x0F, 0x80, NULL, 0, r, &sz) == RZ_OK)
        for (int i = 0; i + 4 < sz && i + 4 < 80; i += 5) if (r[i] < 32) c.regions |= 1u << r[i];
    int x, y;
    rz_stages st;
    c.dpi = rz_get_dpi(d, RZ_POLL_STORED, &x, &y) == RZ_OK && x > 0;
    c.stages = rz_get_stages(d, RZ_POLL_STORED, &st) == RZ_OK && st.n > 0;
    if (!c.regions)
        for (size_t i = 0; i < sizeof LEGACY_LED_IDS / sizeof *LEGACY_LED_IDS; i++) {
            uint8_t a[2] = { 1, (uint8_t)LEGACY_LED_IDS[i] };
            if (rz_cmd(d, 0x03, 0x03, 0x80, a, 2, r) == RZ_OK) c.leds |= 1u << LEGACY_LED_IDS[i];   /* Get LED State */
        }
    c.probed = 1;
    d->caps = c;
    return RZ_OK;
}

/* ------------------------------------------------------------------ polling */

static const struct { int hz; uint8_t code; } HS_RATES[] = {
    { 8000, 0x01 }, { 4000, 0x02 }, { 2000, 0x04 }, { 1000, 0x08 }, { 500, 0x10 }, { 250, 0x20 }, { 125, 0x40 },
};
static const struct { int hz; uint8_t code; } LEGACY_RATES[] = { { 1000, 0x01 }, { 500, 0x02 }, { 125, 0x08 } };
static const int HS_MENU[] = { 125, 500, 1000, 2000, 4000, 8000 }, LEGACY_MENU[] = { 125, 500, 1000 };

int rz_poll_supported(int hz)
{
    for (size_t i = 0; i < sizeof HS_RATES / sizeof *HS_RATES; i++) if (HS_RATES[i].hz == hz) return 1;
    return 0;
}

int rz_poll_rates(const rz_dev *d, int *rates, int max)
{
    const int *src = d->caps.poll == RZ_POLL_HS ? HS_MENU : d->caps.poll == RZ_POLL_LEGACY ? LEGACY_MENU : NULL;
    int n = d->caps.poll == RZ_POLL_HS ? 6 : d->caps.poll == RZ_POLL_LEGACY ? 3 : 0;
    for (int i = 0; i < n && i < max; i++) rates[i] = src[i];
    return n < max ? n : max;
}

int rz_poll_fit(const rz_dev *d, int hz)
{
    int r[8], n = rz_poll_rates(d, r, 8), best = n ? r[0] : hz;
    for (int i = 0; i < n; i++) if (r[i] <= hz) best = r[i];
    return best;
}

int rz_get_poll(const rz_dev *d, int slot, int *hz)
{
    uint8_t r[80];
    int rc;
    if (d->caps.poll != RZ_POLL_LEGACY) {
        uint8_t a[1] = { (uint8_t)slot };
        rc = rz_cmd(d, 0x02, 0x00, 0xC0, a, 1, r);      /* Get USB High Speed Polling Period */
        if (rc == RZ_OK) {
            *hz = 0;
            for (size_t i = 0; i < sizeof HS_RATES / sizeof *HS_RATES; i++) if (HS_RATES[i].code == r[1]) *hz = HS_RATES[i].hz;
            return RZ_OK;
        }
        if (rc != RZ_ST_UNSUPPORTED || d->caps.poll == RZ_POLL_HS) return rc;
    }
    rc = rz_cmd(d, 0x01, 0x00, 0x85, NULL, 0, r);       /* Get Device Polling Period */
    if (rc == RZ_OK) {
        *hz = 0;
        for (size_t i = 0; i < sizeof LEGACY_RATES / sizeof *LEGACY_RATES; i++) if (LEGACY_RATES[i].code == r[0]) *hz = LEGACY_RATES[i].hz;
    }
    return rc;
}

int rz_set_poll(const rz_dev *d, int slot, int hz)
{
    if (d->caps.poll == RZ_POLL_LEGACY) {
        for (size_t i = 0; i < sizeof LEGACY_RATES / sizeof *LEGACY_RATES; i++)
            if (LEGACY_RATES[i].hz == hz) {
                uint8_t a[1] = { LEGACY_RATES[i].code };
                return rz_cmd(d, 0x01, 0x00, 0x05, a, 1, NULL);   /* Set Device Polling Period */
            }
        return RZ_E_ARG;
    }
    for (size_t i = 0; i < sizeof HS_RATES / sizeof *HS_RATES; i++)
        if (HS_RATES[i].hz == hz) {
            uint8_t a[2] = { (uint8_t)slot, HS_RATES[i].code };
            return rz_cmd(d, 0x02, 0x00, 0x40, a, 2, NULL);       /* Set USB High Speed Polling Period */
        }
    return RZ_E_ARG;
}

int rz_ensure_poll(const rz_dev *d, int slot, int hz, int *changed, int *applied)
{
    int rates[8], n = rz_poll_rates(d, rates, 8), rc, cur = 0;
    *changed = 0;
    if (applied) *applied = 0;
    if (!n) return RZ_ST_UNSUPPORTED;
    if (d->caps.poll == RZ_POLL_LEGACY) slot = RZ_POLL_STORED;   /* single setting */
    int want = rz_poll_fit(d, hz);
    if ((rc = rz_get_poll(d, slot, &cur)) == RZ_OK && cur == want) { if (applied) *applied = cur; return RZ_OK; }
    if (rc == RZ_ST_TIMEOUT) return rc;
    /* try the wanted rate, then lower ones (an 8000 Hz setting on a 4000 Hz receiver is rejected) */
    for (int i = n - 1; i >= 0; i--) {
        if (rates[i] > want) continue;
        rc = rz_set_poll(d, slot, rates[i]);
        if (rc == RZ_OK) { *changed = 1; if (applied) *applied = rates[i]; return RZ_OK; }
        if (rc != RZ_ST_FAIL && rc != RZ_ST_UNSUPPORTED) return rc;
    }
    return rc;
}

/* ------------------------------------------------------------------ DPI */

int rz_get_dpi(const rz_dev *d, int slot, int *x, int *y)
{
    uint8_t a[1] = { (uint8_t)slot }, r[80];
    int rc = rz_cmd(d, 0x07, 0x04, 0x85, a, 1, r);      /* Get Profile Active DPI Setting */
    if (rc == RZ_OK) { *x = r[1] << 8 | r[2]; *y = r[3] << 8 | r[4]; }   /* [slot, X, Y, Z] big-endian */
    return rc;
}

int rz_set_dpi(const rz_dev *d, int slot, int x, int y)
{
    if (x < 50 || y < 50 || x > 65535 || y > 65535) return RZ_E_ARG;
    uint8_t a[7] = { (uint8_t)slot, (uint8_t)(x >> 8), (uint8_t)x, (uint8_t)(y >> 8), (uint8_t)y, 0, 0 };
    return rz_cmd(d, 0x07, 0x04, 0x05, a, 7, NULL);     /* Set Profile Active DPI Setting */
}

int rz_get_stages(const rz_dev *d, int slot, rz_stages *s)
{
    uint8_t a[1] = { (uint8_t)slot }, r[80];
    int sz = 0, rc = rz_cmd_ex(d, 0x50, 0x04, 0x86, a, 1, r, &sz);     /* Get Profile DPI Class Data */
    if (rc != RZ_OK) return rc;
    /* [slot, active stage, count, (stage id, X, Y, Z) x count], 7 bytes per stage */
    memset(s, 0, sizeof *s);
    s->active = r[1];
    s->n = r[2] > RZ_MAX_STAGES ? RZ_MAX_STAGES : r[2];
    for (int i = 0; i < s->n && 3 + i * 7 + 4 < 80; i++) {
        const uint8_t *e = r + 3 + i * 7;
        s->id[i] = e[0];
        s->x[i] = (uint16_t)(e[1] << 8 | e[2]);
        s->y[i] = (uint16_t)(e[3] << 8 | e[4]);
    }
    return RZ_OK;
}

int rz_set_stages(const rz_dev *d, int slot, const rz_stages *s)
{
    if (s->n < 1 || s->n > RZ_MAX_STAGES || s->active < 1 || s->active > s->n) return RZ_E_ARG;
    uint8_t a[80] = { (uint8_t)slot, (uint8_t)s->active, (uint8_t)s->n };
    for (int i = 0; i < s->n; i++) {
        uint8_t *e = a + 3 + i * 7;
        e[0] = s->id[i] ? s->id[i] : (uint8_t)(i + 1);
        e[1] = (uint8_t)(s->x[i] >> 8); e[2] = (uint8_t)s->x[i];
        e[3] = (uint8_t)(s->y[i] >> 8); e[4] = (uint8_t)s->y[i];
    }
    int n = 3 + 7 * s->n;
    return rz_cmd_ex(d, (uint8_t)n, 0x04, 0x06, a, n, NULL, NULL);   /* Set Profile DPI Class Data */
}

/* ------------------------------------------------------------------ lighting */

int rz_has_lighting(const rz_dev *d) { return d->caps.regions || d->caps.leds; }

int rz_get_effect(const rz_dev *d, int region, uint8_t *effect, uint8_t rgb[3])
{
    uint8_t a[2] = { 1, (uint8_t)region }, r[80];
    int rc = rz_cmd(d, 0x50, 0x0F, 0x82, a, 2, r);      /* Get Chroma Effect */
    if (rc == RZ_OK) {
        /* profile, region, effect, flags, rate, numColors, r, g, b ... */
        *effect = r[2];
        rgb[0] = r[6]; rgb[1] = r[7]; rgb[2] = r[8];
        if (r[5] == 0) rgb[0] = rgb[1] = rgb[2] = 0;
    }
    return rc;
}

int rz_get_brightness(const rz_dev *d, int region, int *b255)
{
    uint8_t a[2] = { 1, (uint8_t)region }, r[80];
    int rc = rz_cmd(d, 0x03, 0x0F, 0x84, a, 2, r);      /* Get Chroma Brightness */
    if (rc == RZ_OK) *b255 = r[2];
    return rc;
}

/* class 0x03 LED getter: response [storage, led, value...] */
static int led_get(const rz_dev *d, uint8_t size, uint8_t id, int led, uint8_t *out, int n)
{
    uint8_t a[2] = { 1, (uint8_t)led }, r[80];
    int rc = rz_cmd(d, size, 0x03, id, a, 2, r);
    if (rc == RZ_OK) memcpy(out, r + 2, n);
    return rc;
}

static int led_set(const rz_dev *d, uint8_t size, uint8_t id, int led, const uint8_t *v, int n)
{
    uint8_t a[5] = { 1, (uint8_t)led };
    memcpy(a + 2, v, n);
    return rz_cmd(d, size, 0x03, id, a, 2 + n, NULL);
}

int rz_ensure_static(const rz_dev *d, uint8_t red, uint8_t green, uint8_t blue, int b255, int *changed)
{
    int rc = RZ_ST_UNSUPPORTED;
    *changed = 0;
    if (d->caps.regions) {
        uint32_t zones = d->caps.regions;
        if (zones != 1u) zones &= ~1u;                 /* specific zones exist: skip the "all" alias */
        for (int z = 0; z < 32; z++) {
            if (!(zones & (1u << z))) continue;
            uint8_t fx = 0xFF, rgb[3] = {0};
            rc = rz_get_effect(d, z, &fx, rgb);
            if (rc == RZ_ST_TIMEOUT) return rc;
            if (rc != RZ_OK || fx != RZ_FX_STATIC || rgb[0] != red || rgb[1] != green || rgb[2] != blue) {
                uint8_t a[9] = { 1, (uint8_t)z, RZ_FX_STATIC, 0, 0, 1, red, green, blue };
                if ((rc = rz_cmd(d, 0x09, 0x0F, 0x02, a, 9, NULL)) != RZ_OK) return rc;   /* Set Chroma Effect */
                *changed = 1;
            }
            int cur = -1;
            if (rz_get_brightness(d, z, &cur) != RZ_OK || cur != b255) {
                uint8_t a[3] = { 1, (uint8_t)z, (uint8_t)b255 };
                if ((rc = rz_cmd(d, 0x03, 0x0F, 0x04, a, 3, NULL)) != RZ_OK) return rc;   /* Set Chroma Brightness */
                *changed = 1;
            }
        }
        return RZ_OK;
    }
    if (d->caps.leds) {                               /* older devices: per-LED commands (untested) */
        for (int led = 0; led < 32; led++) {
            if (!(d->caps.leds & (1u << led))) continue;
            uint8_t st = 0xFF, fx = 0xFF, rgb[3] = {0}, br = 0;
            led_get(d, 0x03, 0x80, led, &st, 1);
            led_get(d, 0x03, 0x82, led, &fx, 1);
            led_get(d, 0x05, 0x81, led, rgb, 3);
            led_get(d, 0x03, 0x83, led, &br, 1);
            if (fx != 0 || rgb[0] != red || rgb[1] != green || rgb[2] != blue) {
                if (d->kind == RZ_KEYBOARD && led == RZ_REGION_BACKLIGHT) {
                    uint8_t m[4] = { 0x06, red, green, blue };              /* matrix keyboards: static effect */
                    rz_cmd(d, 0x04, 0x03, 0x0A, m, 4, NULL);
                }
                uint8_t c3[3] = { red, green, blue }, s0[1] = { 0 };
                if ((rc = led_set(d, 0x05, 0x01, led, c3, 3)) != RZ_OK) return rc;   /* Set LED RGB */
                led_set(d, 0x03, 0x02, led, s0, 1);                                   /* Set LED Effect: static */
                *changed = 1;
            }
            if (st != 1) { uint8_t on[1] = { 1 }; led_set(d, 0x03, 0x00, led, on, 1); *changed = 1; }
            if (br != b255) { uint8_t b[1] = { (uint8_t)b255 }; led_set(d, 0x03, 0x03, led, b, 1); *changed = 1; }
        }
        return RZ_OK;
    }
    return rc;
}

int rz_ensure_off(const rz_dev *d, int *changed)
{
    int rc;
    *changed = 0;
    if (d->caps.regions) {
        uint32_t zones = d->caps.regions;
        if (zones != 1u) zones &= ~1u;
        for (int z = 0; z < 32; z++) {
            if (!(zones & (1u << z))) continue;
            uint8_t fx = 0xFF, rgb[3];
            rc = rz_get_effect(d, z, &fx, rgb);
            if (rc == RZ_ST_TIMEOUT) return rc;
            if (rc != RZ_OK || fx != RZ_FX_OFF) {
                uint8_t a[6] = { 1, (uint8_t)z, RZ_FX_OFF, 0, 0, 0 };
                if ((rc = rz_cmd(d, 0x06, 0x0F, 0x02, a, 6, NULL)) != RZ_OK) return rc;
                *changed = 1;
            }
        }
        return RZ_OK;
    }
    if (d->caps.leds) {
        for (int led = 0; led < 32; led++) {
            if (!(d->caps.leds & (1u << led))) continue;
            uint8_t st = 0xFF;
            if (led_get(d, 0x03, 0x80, led, &st, 1) == RZ_OK && st == 0) continue;
            uint8_t off[1] = { 0 };
            if ((rc = led_set(d, 0x03, 0x00, led, off, 1)) != RZ_OK) return rc;    /* Set LED State: off */
            *changed = 1;
        }
        return RZ_OK;
    }
    return RZ_OK;   /* no lighting: nothing to switch off */
}
