/* razer.c - Razer HID control over Windows HID feature reports. See razer.h. */
#include "razer.h"
#include <setupapi.h>
#include <hidsdi.h>
#include <hidpi.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

int rz_verbose = 0;

/* Synapse product ids are the decimal USB PIDs: 192/193 = Viper V3 Pro, 619 = Huntsman V2 TKL. */
const rz_model rz_models[] = {
    { 0x00C0, RZ_MOUSE,    0, "Razer Viper V3 Pro (wired)" },
    { 0x00C1, RZ_MOUSE,    1, "Razer Viper V3 Pro (wireless)" },
    { 0x026B, RZ_KEYBOARD, 0, "Razer Huntsman V2 TKL" },
    { 0, 0, 0, NULL }
};

#define REPORT_LEN 91   /* report id 0 + 90 byte Razer report */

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

static const rz_model *model_for_path(const wchar_t *path)
{
    wchar_t low[512];
    size_t i;
    for (i = 0; path[i] && i < 511; i++) low[i] = towlower(path[i]);
    low[i] = 0;
    if (wcsncmp(low, L"\\\\?\\hid#", 8) != 0) return NULL;   /* skips Razer's RZVIRTUAL collections */
    /* the control collection is the one with a 91-byte feature report:
       Viper V3 Pro = MI_00 (mouse), Huntsman V2 TKL = MI_03 (consumer control) */
    for (const rz_model *m = rz_models; m->name; m++) {
        wchar_t key[32];
        swprintf(key, 32, L"vid_%04x&pid_%04x", RZ_VID, m->pid);
        if (wcsstr(low, key)) return m;
    }
    return NULL;
}

static int feature_len(const wchar_t *path)
{
    HANDLE h = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return -1;
    PHIDP_PREPARSED_DATA pp;
    HIDP_CAPS caps;
    int len = -1;
    if (HidD_GetPreparsedData(h, &pp)) {
        if (HidP_GetCaps(pp, &caps) == HIDP_STATUS_SUCCESS) len = caps.FeatureReportByteLength;
        HidD_FreePreparsedData(pp);
    }
    CloseHandle(h);
    return len;
}

int rz_find(rz_dev *out, int max)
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
        if (!SetupDiGetDeviceInterfaceDetailW(set, &ifd, &det.d, sizeof det, NULL, NULL)) continue;
        const rz_model *m = model_for_path(det.d.DevicePath);
        if (!m) continue;
        int fl = feature_len(det.d.DevicePath);
        if (rz_verbose) fwprintf(stderr, L"  candidate %ls feature=%d\n", det.d.DevicePath, fl);
        if (fl != REPORT_LEN) continue;
        int dup = 0;
        for (int k = 0; k < n; k++) if (out[k].model == m) dup = 1;   /* first matching collection wins */
        if (dup) continue;
        out[n].model = m;
        wcsncpy(out[n].path, det.d.DevicePath, 511);
        out[n].path[511] = 0;
        n++;
    }
    SetupDiDestroyDeviceInfoList(set);
    return n;
}

const rz_dev *rz_pick(const rz_dev *devs, int n, rz_kind kind)
{
    const rz_dev *best = NULL;
    for (int i = 0; i < n; i++) {
        if (devs[i].model->kind != kind) continue;
        if (!best || (best->model->wireless && !devs[i].model->wireless)) best = &devs[i];
    }
    return best;
}

static volatile LONG g_tid = 0;

int rz_cmd(const rz_dev *d, uint8_t size, uint8_t cls, uint8_t id,
           const uint8_t *args, int nargs, uint8_t *resp)
{
    if (!d || nargs < 0 || nargs > 80) return RZ_E_ARG;
    HANDLE h = CreateFileW(d->path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return RZ_E_OPEN;

    const DWORD wait = d->model->wireless ? 20 : 4;
    const int polls = d->model->wireless ? 25 : 30;
    int rc = RZ_E_NORESP;

    for (int send = 0; send < 3; send++) {
        uint8_t req[REPORT_LEN] = {0}, rsp[REPORT_LEN];
        /* Synapse cycles the transaction id 0..30 and checks the echo */
        uint8_t tid = (uint8_t)(InterlockedIncrement(&g_tid) % 31);
        req[2] = tid;
        req[6] = size;
        req[7] = cls;
        req[8] = id;
        if (nargs) memcpy(req + 9, args, nargs);
        uint8_t crc = 0;
        for (int i = 3; i < 89; i++) crc ^= req[i];     /* XOR of report bytes 2..87 */
        req[89] = crc;
        if (rz_verbose > 1) {
            fprintf(stderr, "  > tid=%u size=%u cmd=%02X:%02X args:", tid, size, cls, id);
            for (int i = 0; i < nargs && i < 12; i++) fprintf(stderr, " %02X", args[i]);
            fprintf(stderr, "\n");
        }
        if (!HidD_SetFeature(h, req, REPORT_LEN)) { rc = RZ_E_IO; Sleep(wait); continue; }

        int resend = 0;
        for (int p = 0; p < polls; p++) {
            Sleep(wait);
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
            CloseHandle(h);
            return rc;
        }
        if (!resend) { if (rc == RZ_E_NORESP) rc = RZ_ST_BUSY; break; }
    }
    CloseHandle(h);
    return rc;
}

/* ---- commands (size, class, id) ---- */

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

static const struct { int hz; uint8_t code; } hs_rates[] = {
    { 8000, 0x01 }, { 4000, 0x02 }, { 2000, 0x04 }, { 1000, 0x08 }, { 500, 0x10 }, { 250, 0x20 }, { 125, 0x40 },
};

int rz_poll_supported(int hz)
{
    for (size_t i = 0; i < sizeof hs_rates / sizeof *hs_rates; i++) if (hs_rates[i].hz == hz) return 1;
    return 0;
}

int rz_get_poll(const rz_dev *d, int slot, int *hz)
{
    uint8_t a[1] = { (uint8_t)slot }, r[80];
    int rc = rz_cmd(d, 0x02, 0x00, 0xC0, a, 1, r);      /* Get USB High Speed Polling Period */
    if (rc == RZ_OK) {
        *hz = 0;
        for (size_t i = 0; i < sizeof hs_rates / sizeof *hs_rates; i++) if (hs_rates[i].code == r[1]) *hz = hs_rates[i].hz;
        return RZ_OK;
    }
    if (rc != RZ_ST_UNSUPPORTED) return rc;
    rc = rz_cmd(d, 0x01, 0x00, 0x85, NULL, 0, r);       /* legacy Get Device Polling Period */
    if (rc == RZ_OK) *hz = r[0] == 1 ? 1000 : r[0] == 2 ? 500 : r[0] == 8 ? 125 : 0;
    return rc;
}

int rz_set_poll(const rz_dev *d, int slot, int hz)
{
    for (size_t i = 0; i < sizeof hs_rates / sizeof *hs_rates; i++) {
        if (hs_rates[i].hz != hz) continue;
        uint8_t a[2] = { (uint8_t)slot, hs_rates[i].code };
        return rz_cmd(d, 0x02, 0x00, 0x40, a, 2, NULL); /* Set USB High Speed Polling Period */
    }
    return RZ_E_ARG;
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

int rz_firmware(const rz_dev *d, int *major, int *minor)
{
    uint8_t r[80];
    int rc = rz_cmd(d, 0x02, 0x00, 0x81, NULL, 0, r);   /* Get Firmware Version */
    if (rc == RZ_OK) { *major = r[0]; *minor = r[1]; }
    return rc;
}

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

int rz_set_static(const rz_dev *d, int region, uint8_t red, uint8_t green, uint8_t blue)
{
    /* profile 1, region, effect Static, flags 0, rate 0, 1 colour */
    uint8_t a[9] = { 1, (uint8_t)region, RZ_FX_STATIC, 0, 0, 1, red, green, blue };
    return rz_cmd(d, 0x09, 0x0F, 0x02, a, 9, NULL);     /* Set Chroma Effect */
}

int rz_set_off(const rz_dev *d, int region)
{
    uint8_t a[6] = { 1, (uint8_t)region, RZ_FX_OFF, 0, 0, 0 };
    return rz_cmd(d, 0x06, 0x0F, 0x02, a, 6, NULL);
}

int rz_get_brightness(const rz_dev *d, int region, int *b255)
{
    uint8_t a[2] = { 1, (uint8_t)region }, r[80];
    int rc = rz_cmd(d, 0x03, 0x0F, 0x84, a, 2, r);      /* Get Chroma Brightness */
    if (rc == RZ_OK) *b255 = r[2];
    return rc;
}

int rz_set_brightness(const rz_dev *d, int region, int b255)
{
    uint8_t a[3] = { 1, (uint8_t)region, (uint8_t)b255 };
    return rz_cmd(d, 0x03, 0x0F, 0x04, a, 3, NULL);     /* Set Chroma Brightness */
}

int rz_ensure_static(const rz_dev *d, uint8_t red, uint8_t green, uint8_t blue, int b255, int *changed)
{
    int rc, mode = -1;
    *changed = 0;
    /* Synapse leaves devices in driver mode (3) where the firmware effect is not shown */
    if (rz_get_mode(d, &mode) == RZ_OK && mode != 0) {
        if ((rc = rz_set_mode(d, 0)) != RZ_OK) return rc;
        *changed = 1;
    }
    int region = RZ_REGION_BACKLIGHT;
    uint8_t fx = 0xFF, rgb[3] = { 0 };
    rc = rz_get_effect(d, region, &fx, rgb);
    if (rc == RZ_ST_UNSUPPORTED || rc == RZ_ST_FAIL) {
        region = RZ_REGION_ALL;
        rc = rz_get_effect(d, region, &fx, rgb);
    }
    if (rc != RZ_OK || fx != RZ_FX_STATIC || rgb[0] != red || rgb[1] != green || rgb[2] != blue) {
        if ((rc = rz_set_static(d, region, red, green, blue)) != RZ_OK) return rc;
        *changed = 1;
    }
    int cur = -1;
    if (rz_get_brightness(d, region, &cur) != RZ_OK || cur != b255) {
        if ((rc = rz_set_brightness(d, region, b255)) != RZ_OK) return rc;
        *changed = 1;
    }
    return RZ_OK;
}

int rz_ensure_poll(const rz_dev *d, int slot, int hz, int *changed)
{
    int cur = 0, rc;
    *changed = 0;
    if (!rz_poll_supported(hz)) return RZ_E_ARG;
    if ((rc = rz_get_poll(d, slot, &cur)) == RZ_OK && cur == hz) return RZ_OK;
    if (rc == RZ_ST_TIMEOUT) return rc;
    if ((rc = rz_set_poll(d, slot, hz)) != RZ_OK) return rc;
    *changed = 1;
    return RZ_OK;
}
