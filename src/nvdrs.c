/* nvdrs.c - read application entries from the NVIDIA driver profile database (DRS) via NVAPI.
 * Read-only: CreateSession / LoadSettings / EnumProfiles / EnumApplications, nothing is written.
 * Function ids and struct layouts from NVIDIA's public nvapi.h / nvapi_interface.h.
 */
#include "nvdrs.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef uint16_t nv_ustr[2048];

typedef struct {
    uint32_t version;
    nv_ustr  profileName;
    uint32_t gpuSupport;
    uint32_t isPredefined;
    uint32_t numOfApps;
    uint32_t numOfSettings;
} NVDRS_PROFILE_V1;

typedef struct {
    uint32_t version;
    uint32_t isPredefined;
    nv_ustr  appName;
    nv_ustr  userFriendlyName;
    nv_ustr  launcher;
    nv_ustr  fileInFolder;
    uint32_t flags;          /* isMetro:1, isCommandLine:1 */
    nv_ustr  commandLine;
} NVDRS_APPLICATION_V4;

#define NV_VER(t, v) ((uint32_t)sizeof(t) | ((uint32_t)(v) << 16))

typedef void *(__cdecl *qi_t)(uint32_t);
typedef int (__cdecl *init_t)(void);
typedef int (__cdecl *create_t)(void **);
typedef int (__cdecl *destroy_t)(void *);
typedef int (__cdecl *load_t)(void *);
typedef int (__cdecl *enump_t)(void *, uint32_t, void **);
typedef int (__cdecl *pinfo_t)(void *, void *, NVDRS_PROFILE_V1 *);
typedef int (__cdecl *enuma_t)(void *, void *, uint32_t, uint32_t *, NVDRS_APPLICATION_V4 *);

int nvdrs_enum(nvdrs_cb cb, void *ctx)
{
    HMODULE m = LoadLibraryW(L"nvapi64.dll");
    if (!m) return -1;
    qi_t qi = (qi_t)(void *)GetProcAddress(m, "nvapi_QueryInterface");
    if (!qi) { FreeLibrary(m); return -1; }
    init_t    Initialize     = (init_t)qi(0x0150E828);
    create_t  CreateSession  = (create_t)qi(0x0694D52E);
    destroy_t DestroySession = (destroy_t)qi(0xDAD9CFF8);
    load_t    LoadSettings   = (load_t)qi(0x375DBD6B);
    enump_t   EnumProfiles   = (enump_t)qi(0xBC371EE0);
    pinfo_t   GetProfileInfo = (pinfo_t)qi(0x61CD6FD6);
    enuma_t   EnumApps       = (enuma_t)qi(0x7FA2173A);
    if (!Initialize || !CreateSession || !DestroySession || !LoadSettings || !EnumProfiles || !GetProfileInfo || !EnumApps) {
        FreeLibrary(m);
        return -2;
    }
    void *s = NULL;
    if (Initialize() != 0 || CreateSession(&s) != 0) { FreeLibrary(m); return -3; }
    if (LoadSettings(s) != 0) { DestroySession(s); FreeLibrary(m); return -4; }

    NVDRS_PROFILE_V1 *pi = calloc(1, sizeof *pi);
    enum { BATCH = 32 };
    NVDRS_APPLICATION_V4 *apps = calloc(BATCH, sizeof *apps);
    int count = 0;
    void *p;
    for (uint32_t i = 0; EnumProfiles(s, i, &p) == 0; i++) {
        memset(pi, 0, sizeof *pi);
        pi->version = NV_VER(NVDRS_PROFILE_V1, 1);
        if (GetProfileInfo(s, p, pi) != 0 || pi->numOfApps == 0) continue;
        for (uint32_t start = 0; start < pi->numOfApps;) {
            uint32_t n = BATCH;
            memset(apps, 0, sizeof *apps * BATCH);
            for (int k = 0; k < BATCH; k++) apps[k].version = NV_VER(NVDRS_APPLICATION_V4, 4);
            if (EnumApps(s, p, start, &n, apps) != 0 || n == 0) break;
            for (uint32_t k = 0; k < n; k++) {
                nvdrs_app a = {
                    .profile = (const wchar_t *)pi->profileName,
                    .exe = (const wchar_t *)apps[k].appName,
                    .friendly = (const wchar_t *)apps[k].userFriendlyName,
                    .launcher = (const wchar_t *)apps[k].launcher,
                    .file_in_folder = (const wchar_t *)apps[k].fileInFolder,
                    .predefined = (int)apps[k].isPredefined,
                    .is_metro = (int)(apps[k].flags & 1),
                    .is_cmdline = (int)((apps[k].flags >> 1) & 1),
                };
                cb(&a, ctx);
                count++;
            }
            start += n;
        }
    }
    free(apps);
    free(pi);
    DestroySession(s);
    FreeLibrary(m);
    return count;
}
