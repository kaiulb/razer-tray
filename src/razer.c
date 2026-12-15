/* razer.c - discovery and HID transport (Windows); commands are in razer_proto.c. See razer.h. */
#include <windows.h>
#include "razer.h"
#include <sddl.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <hidsdi.h>
#include <hidpi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

int rz_verbose = 0;

#define REPORT_LEN RZ_REPORT_LEN

/* Known devices: names and kind overrides only. Everything else is detected at runtime.
 * (Synapse product ids are the decimal USB PIDs, e.g. 193 = 0x00C1.) */
static const struct { uint16_t pid; rz_kind kind; const char *name; } QUIRKS[] = {
    { 0x00C0, RZ_MOUSE,    "Razer Viper V3 Pro (wired)" },
    { 0x00C1, RZ_MOUSE,    "Razer Viper V3 Pro (wireless)" },
    { 0x026B, RZ_KEYBOARD, "Razer Huntsman V2 TKL" },
};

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
        int pid = rz_path_pid(low);
        if (pid < 0) continue;
        hidcoll *c = &out[n];
        memset(c, 0, sizeof *c);
        c->pid = (uint16_t)pid;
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

/* One transaction at a time per machine. razer-tray and razerctl talk to the same devices; without
 * the lock one process can read back the response to the other's command. Global namespace, so a
 * razerctl in another session (SSH) takes part too. */
#define LOCK_NAME    L"Global\\RazerTray.HID"
#define LOCK_WAIT_MS 3000                     /* longer than one transaction (3 sends x 0.9 s) */

static SRWLOCK g_srw = SRWLOCK_INIT;          /* this process: guards everything below */
static HANDLE g_lock;                         /* named mutex, NULL if unavailable */
static int g_lock_tried, g_locked;
static volatile LONG g_tid = 0;

/* open device handles, reused until rz_close(): probing sends dozens of commands per device */
static struct { wchar_t path[512]; HANDLE h; } g_open[RZ_MAX_DEV];

/* Full access for the current user only: elevated and normal processes of that user share the lock,
 * other users cannot hold it (theirs fails to open and runs unlocked, as before). */
static HANDLE lock_create(void)
{
    HANDLE tok, h = NULL;
    union { TOKEN_USER u; BYTE raw[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]; } tu;
    DWORD len;
    wchar_t *sid = NULL, sddl[256];
    PSECURITY_DESCRIPTOR sd = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return NULL;
    if (GetTokenInformation(tok, TokenUser, &tu, sizeof tu, &len) && ConvertSidToStringSidW(tu.u.User.Sid, &sid)) {
        swprintf(sddl, 256, L"D:P(A;;GA;;;%ls)", sid);
        if (ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &sd, NULL)) {
            SECURITY_ATTRIBUTES sa = { sizeof sa, sd, FALSE };
            h = CreateMutexExW(&sa, LOCK_NAME, 0, SYNCHRONIZE | MUTEX_MODIFY_STATE);
            LocalFree(sd);
        }
        LocalFree(sid);
    }
    CloseHandle(tok);
    if (!h && rz_verbose) fprintf(stderr, "  HID lock unavailable (error %lu), running unlocked\n", GetLastError());
    return h;
}

static void lock(void)
{
    AcquireSRWLockExclusive(&g_srw);
    if (!g_lock_tried) { g_lock = lock_create(); g_lock_tried = 1; }
    g_locked = 0;
    if (!g_lock) return;
    DWORD w = WaitForSingleObject(g_lock, LOCK_WAIT_MS);
    if (w == WAIT_OBJECT_0 || w == WAIT_ABANDONED) g_locked = 1;   /* abandoned: the holder exited */
    else if (rz_verbose) fprintf(stderr, "  HID lock busy for %d ms, going ahead\n", LOCK_WAIT_MS);
}

static void unlock(void)
{
    if (g_locked) ReleaseMutex(g_lock);
    g_locked = 0;
    ReleaseSRWLockExclusive(&g_srw);
}

static void close_all(void)
{
    for (int i = 0; i < RZ_MAX_DEV; i++)
        if (g_open[i].h) { CloseHandle(g_open[i].h); g_open[i].h = NULL; }
}

static HANDLE dev_open(const rz_dev *d)
{
    int slot = -1;
    for (int i = 0; i < RZ_MAX_DEV; i++) {
        if (g_open[i].h && !wcscmp(g_open[i].path, d->path)) return g_open[i].h;
        if (!g_open[i].h && slot < 0) slot = i;
    }
    HANDLE h = CreateFileW(d->path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    if (slot < 0) { close_all(); slot = 0; }
    memcpy(g_open[slot].path, d->path, sizeof g_open[slot].path);
    g_open[slot].h = h;
    return h;
}

/* after an I/O error: the handle may belong to a device that was unplugged or resumed */
static void dev_drop(HANDLE h)
{
    for (int i = 0; i < RZ_MAX_DEV; i++)
        if (g_open[i].h == h) { CloseHandle(h); g_open[i].h = NULL; }
}

void rz_close(void)
{
    AcquireSRWLockExclusive(&g_srw);
    close_all();
    ReleaseSRWLockExclusive(&g_srw);
}

static int transact(const rz_dev *d, uint8_t size, uint8_t cls, uint8_t id,
                    const uint8_t *args, int nargs, uint8_t *resp, int *resp_size)
{
    HANDLE h = dev_open(d);
    if (!h) return RZ_E_OPEN;
    /* adaptive waits: wired devices answer within a few ms, dongles need 20-40 ms */
    static const DWORD waits[] = { 2, 3, 5, 8, 12, 20 };
    int rc = RZ_E_NORESP;

    for (int send = 0; send < 3; send++) {
        uint8_t req[REPORT_LEN], rsp[REPORT_LEN];
        uint8_t tid = (uint8_t)(InterlockedIncrement(&g_tid) % 31);   /* Synapse cycles 0..30 */
        rz_report(req, tid, size, cls, id, args, nargs);
        if (rz_verbose > 1) {
            fprintf(stderr, "  > tid=%u size=%u cmd=%02X:%02X args:", tid, size, cls, id);
            for (int i = 0; i < nargs && i < 12; i++) fprintf(stderr, " %02X", args[i]);
            fprintf(stderr, "\n");
        }
        if (!HidD_SetFeature(h, req, REPORT_LEN)) {
            rc = RZ_E_IO;
            dev_drop(h);                                  /* stale handle: reopen for the next send */
            Sleep(10);
            if (!(h = dev_open(d))) return RZ_E_OPEN;
            continue;
        }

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
            return rc;
        }
        if (!resend) { if (rc == RZ_E_NORESP) rc = RZ_ST_BUSY; break; }
    }
    if (rc == RZ_E_IO) dev_drop(h);
    return rc;
}

int rz_cmd_ex(const rz_dev *d, uint8_t size, uint8_t cls, uint8_t id,
              const uint8_t *args, int nargs, uint8_t *resp, int *resp_size)
{
    if (!d || nargs < 0 || nargs > 80) return RZ_E_ARG;
    lock();
    int rc = transact(d, size, cls, id, args, nargs, resp, resp_size);
    unlock();
    return rc;
}
