/* nvdrs-settings - research tool: per DRS profile, list predefined setting ids/values (TSV, UTF-8).
 * profile \t numApps \t id=value,id=value,...   (read-only) */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint16_t nv_ustr[2048];
typedef struct { uint32_t version; nv_ustr profileName; uint32_t gpuSupport, isPredefined, numOfApps, numOfSettings; } PROFILE;
typedef struct { uint32_t len; uint8_t data[4096]; } BIN;
typedef union { uint32_t u32; BIN bin; nv_ustr wsz; uint64_t u64; float f32; } VAL;
typedef struct {
    uint32_t version;
    nv_ustr  settingName;
    uint32_t settingId, settingType, settingLocation, isCurrentPredefined, isPredefinedValid;
    VAL predefined, current;
} SETTING;
#define NV_VER(t, v) ((uint32_t)sizeof(t) | ((uint32_t)(v) << 16))
typedef void *(__cdecl *qi_t)(uint32_t);

int main(void)
{
    HMODULE m = LoadLibraryW(L"nvapi64.dll");
    if (!m) return 1;
    qi_t qi = (qi_t)(void *)GetProcAddress(m, "nvapi_QueryInterface");
    int (__cdecl *Init)(void) = qi(0x0150E828);
    int (__cdecl *Create)(void **) = qi(0x0694D52E);
    int (__cdecl *Load)(void *) = qi(0x375DBD6B);
    int (__cdecl *EnumP)(void *, uint32_t, void **) = qi(0xBC371EE0);
    int (__cdecl *Info)(void *, void *, PROFILE *) = qi(0x61CD6FD6);
    int (__cdecl *EnumS)(void *, void *, uint32_t, uint32_t *, SETTING *) = qi(0xAE3039DA);
    void *s, *p;
    if (Init() || Create(&s) || Load(s)) return 2;
    PROFILE *pi = calloc(1, sizeof *pi);
    enum { B = 16 };
    SETTING *st = calloc(B, sizeof *st);
    char name[4096];
    for (uint32_t i = 0; EnumP(s, i, &p) == 0; i++) {
        memset(pi, 0, sizeof *pi);
        pi->version = NV_VER(PROFILE, 1);
        if (Info(s, p, pi)) continue;
        WideCharToMultiByte(CP_UTF8, 0, (wchar_t *)pi->profileName, -1, name, sizeof name, NULL, NULL);
        printf("%s\t%u\t", name, pi->numOfApps);
        for (uint32_t start = 0; start < pi->numOfSettings;) {
            uint32_t n = B;
            memset(st, 0, sizeof *st * B);
            for (int k = 0; k < B; k++) st[k].version = NV_VER(SETTING, 1);
            if (EnumS(s, p, start, &n, st) || !n) break;
            for (uint32_t k = 0; k < n; k++) {
                if (st[k].settingType == 0) printf("%08X=%X,", st[k].settingId, st[k].current.u32);
                else printf("%08X=t%u,", st[k].settingId, st[k].settingType);
            }
            start += n;
        }
        putchar('\n');
    }
    fprintf(stderr, "sizeof SETTING=%u\n", (unsigned)sizeof(SETTING));
    return 0;
}
