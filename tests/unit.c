/* unit.c - tests for the portable logic: report layout and checksum, device path filter, polling rate
 * fallback (against a simulated device), game name lists, deny list and library folders.
 * Host compiler, no Windows, no hardware: tests/run.sh */
#include "razer.h"
#include "gamelist.h"
#include <stdio.h>
#include <string.h>

static int checks, fails;

#define EQ(a, b) do { long long a_ = (long long)(a), b_ = (long long)(b); checks++; \
    if (a_ != b_) { fails++; fprintf(stderr, "%s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #a, a_, b_); } } while (0)
#define STREQ(a, b) do { const char *a_ = (a), *b_ = (b); checks++; \
    if (strcmp(a_, b_)) { fails++; fprintf(stderr, "%s:%d: %s = \"%s\", want \"%s\"\n", __FILE__, __LINE__, #a, a_, b_); } } while (0)

/* ------------------------------------------------------------------ simulated device */

/* Answers the polling commands like the real devices (docs/PROTOCOL.md): HS command with a live and a
 * stored slot, or the legacy command. Rates above max_hz are rejected, as by a 4000 Hz receiver. */
static struct {
    int max_hz, asleep;
    uint8_t live, stored, legacy;       /* rate codes */
    int set_calls, set_ok;
    uint8_t fx[32][9], bright[32];      /* Chroma zones: last Set Chroma Effect arguments, brightness */
    int fx_sets, bright_sets;
} sim;

static int code_hz(uint8_t code) { return code ? 8000 / code : 0; }   /* 01 = 8000 ... 40 = 125 */

int rz_cmd_ex(const rz_dev *d, uint8_t size, uint8_t cls, uint8_t id,
              const uint8_t *args, int nargs, uint8_t *resp, int *resp_size)
{
    uint8_t r[80] = {0};
    if (sim.asleep) return RZ_ST_TIMEOUT;
    if (cls == 0x0F && nargs >= 2 && args[1] < 32) {          /* Chroma effect and brightness per zone */
        int z = args[1];
        if (id == 0x82) { memcpy(r, sim.fx[z], 9); r[0] = args[0]; r[1] = args[1]; }
        else if (id == 0x84) { r[0] = args[0]; r[1] = args[1]; r[2] = sim.bright[z]; }
        else if (id == 0x02) { memset(sim.fx[z], 0, 9); memcpy(sim.fx[z], args, nargs > 9 ? 9 : (size_t)nargs); sim.fx_sets++; }
        else if (id == 0x04) { sim.bright[z] = args[2]; sim.bright_sets++; }
        else return RZ_ST_UNSUPPORTED;
        if (resp) memcpy(resp, r, sizeof r);
        if (resp_size) *resp_size = size;
        return RZ_OK;
    }
    if (cls != 0x00) return RZ_ST_UNSUPPORTED;
    int hs = d->caps.poll == RZ_POLL_HS;
    if (hs && id == 0xC0) {                                   /* Get USB High Speed Polling Period */
        r[0] = args[0];
        r[1] = args[0] ? sim.stored : sim.live;
    } else if (hs && id == 0x40) {                            /* Set: the stored slot sets live too */
        sim.set_calls++;
        if (code_hz(args[1]) > sim.max_hz) return RZ_ST_FAIL;
        sim.live = args[1];
        if (args[0]) sim.stored = args[1];
        sim.set_ok++;
    } else if (!hs && id == 0x85) {                           /* Get Device Polling Period */
        r[0] = sim.legacy;
    } else if (!hs && id == 0x05) {
        sim.set_calls++;
        if (args[0] == 0x01 && sim.max_hz < 1000) return RZ_ST_FAIL;
        sim.legacy = args[0];
        sim.set_ok++;
    } else {
        return RZ_ST_UNSUPPORTED;
    }
    if (resp) memcpy(resp, r, sizeof r);
    if (resp_size) *resp_size = size;
    return RZ_OK;
}

static rz_dev device(int poll)
{
    rz_dev d;
    memset(&d, 0, sizeof d);
    d.caps.probed = 1;
    d.caps.poll = poll;
    return d;
}

/* ------------------------------------------------------------------ reports */

static void test_report(void)
{
    uint8_t req[RZ_REPORT_LEN], a1[1] = { 0 }, a2[2] = { 1, 0x08 }, full[80];

    rz_report(req, 5, 0x02, 0x07, 0x80, a1, 1);              /* Get Battery Level */
    EQ(req[0], 0);                                            /* report id */
    EQ(req[1], 0);                                            /* status: new */
    EQ(req[2], 5);                                            /* transaction id */
    EQ(req[6], 0x02); EQ(req[7], 0x07); EQ(req[8], 0x80);
    EQ(req[89], 0x02 ^ 0x07 ^ 0x80);
    EQ(rz_crc(req), req[89]);
    EQ(req[90], 0);

    rz_report(req, 30, 0x02, 0x00, 0x40, a2, 2);             /* Set HS polling: stored slot, 1000 Hz */
    EQ(req[9], 1); EQ(req[10], 0x08);
    EQ(req[89], 0x4B);                                        /* the tid is not part of the checksum */

    memset(full, 0xFF, sizeof full);
    rz_report(req, 1, 0x50, 0x0F, 0x80, full, 80);            /* 80 argument bytes fill 9..88 */
    EQ(req[88], 0xFF);
    EQ(req[89], 0x50 ^ 0x0F ^ 0x80);                          /* 80 x FF cancel out */

    rz_report(req, 1, 0x02, 0x00, 0x81, NULL, 0);
    EQ(req[9], 0);
    EQ(req[89], 0x02 ^ 0x81);
}

static void test_path_pid(void)
{
    EQ(rz_path_pid(L"\\\\?\\HID#VID_1532&PID_00C1&MI_00#7&2a1b&0&0000#{4d1e55b2-f16f-11cf-88cb-001111000030}"), 0x00C1);
    EQ(rz_path_pid(L"\\\\?\\hid#vid_1532&pid_026b&mi_03#8&1&0&0000#{4d1e55b2-f16f-11cf-88cb-001111000030}"), 0x026B);
    EQ(rz_path_pid(L"\\\\?\\HID#Vid_1532&Pid_00c0"), 0x00C0);
    /* "1532" elsewhere in the path is no Razer device (the old filter matched these) */
    EQ(rz_path_pid(L"\\\\?\\HID#VID_046D&PID_1532#7&1532&0&0000"), -1);
    EQ(rz_path_pid(L"\\\\?\\USB#VID_0B05&PID_1939#1532"), -1);
    EQ(rz_path_pid(L"\\\\?\\HID#VID_1532&PID_"), -1);
    EQ(rz_path_pid(L""), -1);
    EQ(rz_path_pid(NULL), -1);
}

/* ------------------------------------------------------------------ polling */

static void test_poll_fit(void)
{
    rz_dev hs = device(RZ_POLL_HS), legacy = device(RZ_POLL_LEGACY), none = device(RZ_POLL_NONE);
    int r[8];
    EQ(rz_poll_rates(&hs, r, 8), 6);
    EQ(r[0], 125); EQ(r[5], 8000);
    EQ(rz_poll_rates(&hs, r, 2), 2);
    EQ(rz_poll_fit(&hs, 8000), 8000);
    EQ(rz_poll_fit(&hs, 3000), 2000);
    EQ(rz_poll_fit(&hs, 1000), 1000);
    EQ(rz_poll_fit(&hs, 250), 125);                           /* 250 is not offered */
    EQ(rz_poll_fit(&hs, 50), 125);                            /* below the lowest: the lowest */
    EQ(rz_poll_fit(&legacy, 8000), 1000);
    EQ(rz_poll_fit(&legacy, 600), 500);
    EQ(rz_poll_fit(&none, 4000), 4000);
    EQ(rz_poll_supported(250), 1);
    EQ(rz_poll_supported(300), 0);
}

static void test_ensure_poll(void)
{
    rz_dev d = device(RZ_POLL_HS);
    int changed = -1, applied = -1, hz = 0;

    memset(&sim, 0, sizeof sim);
    sim.max_hz = 4000;                                        /* 8000 Hz mouse on a 4000 Hz receiver */
    sim.live = sim.stored = 0x08;
    EQ(rz_ensure_poll(&d, RZ_POLL_LIVE, 8000, &changed, &applied), RZ_OK);
    EQ(changed, 1);
    EQ(applied, 4000);
    EQ(code_hz(sim.live), 4000);
    EQ(code_hz(sim.stored), 1000);                            /* the live slot leaves flash alone */

    /* next cycle: 4000 is the best the receiver takes, so nothing is written or logged again */
    sim.set_calls = sim.set_ok = 0;
    EQ(rz_ensure_poll(&d, RZ_POLL_LIVE, 8000, &changed, &applied), RZ_OK);
    EQ(changed, 0);
    EQ(applied, 4000);
    EQ(sim.set_ok, 0);

    EQ(rz_ensure_poll(&d, RZ_POLL_LIVE, 4000, &changed, &applied), RZ_OK);
    EQ(changed, 0);

    EQ(rz_ensure_poll(&d, RZ_POLL_STORED, 500, &changed, &applied), RZ_OK);
    EQ(changed, 1);
    EQ(code_hz(sim.stored), 500);
    EQ(rz_get_poll(&d, RZ_POLL_LIVE, &hz), RZ_OK);
    EQ(hz, 500);

    sim.asleep = 1;                                           /* dongle cannot reach the mouse */
    EQ(rz_ensure_poll(&d, RZ_POLL_LIVE, 1000, &changed, &applied), RZ_ST_TIMEOUT);
    EQ(changed, 0);
    sim.asleep = 0;

    rz_dev legacy = device(RZ_POLL_LEGACY);
    sim.legacy = 0x08;                                        /* 125 Hz */
    sim.max_hz = 8000;
    EQ(rz_ensure_poll(&legacy, RZ_POLL_LIVE, 8000, &changed, &applied), RZ_OK);
    EQ(changed, 1);
    EQ(applied, 1000);
    EQ(sim.legacy, 0x01);

    rz_dev none = device(RZ_POLL_NONE);
    EQ(rz_ensure_poll(&none, RZ_POLL_LIVE, 1000, &changed, &applied), RZ_ST_UNSUPPORTED);
}

/* ------------------------------------------------------------------ lighting */

static void test_parse_rgb(void)
{
    EQ(rz_parse_rgb("FF0000"), 0xFF0000);
    EQ(rz_parse_rgb("#00ff7f"), 0x00FF7F);
    EQ(rz_parse_rgb(" 000000 "), 0);
    EQ(rz_parse_rgb("0000FF   ; blue"), 0x0000FF);
    EQ(rz_parse_rgb(""), -1);
    EQ(rz_parse_rgb("FF00"), -1);
    EQ(rz_parse_rgb("FF00000"), -1);
    EQ(rz_parse_rgb("red"), -1);
}

static void test_ensure_static(void)
{
    rz_dev d = device(RZ_POLL_NONE);
    int changed = -1;

    memset(&sim, 0, sizeof sim);
    d.kind = RZ_MOUSE;
    d.caps.regions = 1u << RZ_REGION_SCROLL | 1u << RZ_REGION_LOGO;   /* Basilisk V2 */
    EQ(rz_ensure_static(&d, 0xFF, 0x20, 0x01, 255, &changed), RZ_OK);
    EQ(changed, 1);
    EQ(sim.fx_sets, 2);
    EQ(sim.bright_sets, 2);
    EQ(sim.fx[RZ_REGION_LOGO][2], RZ_FX_STATIC);
    EQ(sim.fx[RZ_REGION_LOGO][6], 0xFF); EQ(sim.fx[RZ_REGION_LOGO][7], 0x20); EQ(sim.fx[RZ_REGION_LOGO][8], 0x01);

    EQ(rz_ensure_static(&d, 0xFF, 0x20, 0x01, 255, &changed), RZ_OK);   /* already set: no writes */
    EQ(changed, 0);
    EQ(sim.fx_sets, 2);
    EQ(sim.bright_sets, 2);

    memset(&sim, 0, sizeof sim);
    d.kind = RZ_KEYBOARD;
    d.caps.regions = 1u << RZ_REGION_ALL | 1u << RZ_REGION_BACKLIGHT;   /* BlackWidow Elite: skip "all" */
    EQ(rz_ensure_static(&d, 0, 0, 0xFF, 128, &changed), RZ_OK);
    EQ(sim.fx_sets, 1);
    EQ(sim.fx[RZ_REGION_BACKLIGHT][8], 0xFF);
    EQ(sim.bright[RZ_REGION_BACKLIGHT], 128);
}

/* ------------------------------------------------------------------ game lists */

static void test_exe_key(void)
{
    char k[64];
    EQ(gl_exe_key(L"C:\\Games\\Foo\\Game.EXE", k, sizeof k), 1);
    STREQ(k, "game.exe");
    EQ(gl_exe_key(L"D:/x/y/Hollow Knight.exe", k, sizeof k), 1);
    STREQ(k, "hollow knight.exe");
    EQ(gl_exe_key(L"a.exe", k, sizeof k), 1);
    EQ(gl_exe_key(L".exe", k, sizeof k), 0);
    EQ(gl_exe_key(L"readme.txt", k, sizeof k), 0);
    EQ(gl_exe_key(L"C:\\Games\\", k, sizeof k), 0);
    EQ(gl_exe_key(L"Spi\x00E9l.exe", k, sizeof k), 1);           /* UTF-8, only ASCII is lowercased */
    STREQ(k, "spi\xC3\xA9l.exe");
    EQ(gl_exe_key(L"\x00C4.exe", k, sizeof k), 1);
    STREQ(k, "\xC3\x84.exe");
    EQ(gl_exe_key(L"\U0001F3AE.exe", k, sizeof k), 1);          /* surrogate pair on Windows */
    STREQ(k, "\xF0\x9F\x8E\xAE.exe");
    const wchar_t pair[] = { 0xD83C, 0xDFAE, L'.', L'e', L'x', L'e', 0 };   /* UTF-16 on any host */
    EQ(gl_exe_key(pair, k, sizeof k), 1);
    STREQ(k, "\xF0\x9F\x8E\xAE.exe");
    const wchar_t lone[] = { L'a', 0xD83C, L'.', L'e', L'x', L'e', 0 };     /* unpaired: U+FFFD */
    EQ(gl_exe_key(lone, k, sizeof k), 1);
    STREQ(k, "a\xEF\xBF\xBD.exe");
    EQ(gl_exe_key(L"verylongname.exe", k, 8), 0);               /* does not fit */
}

static void test_csv(void)
{
    gl_list x = {0};
    gl_add_csv(&x, L" a.exe, B.EXE;c.exe ,, notes.txt ; Hollow Knight.exe ;a.exe;");
    gl_add_csv(&x, NULL);
    gl_add_csv(&x, L"");
    gl_sort_unique(&x);
    EQ(x.n, 4);
    if (x.n == 4) {
        STREQ(x.v[0], "a.exe");
        STREQ(x.v[1], "b.exe");
        STREQ(x.v[2], "c.exe");
        STREQ(x.v[3], "hollow knight.exe");                   /* spaces inside a name are kept */
    }
    EQ(gl_has(&x, "hollow knight.exe"), 1);
    EQ(gl_has(&x, "knight.exe"), 0);
    gl_free(&x);
    EQ(x.n, 0);
    EQ(gl_has(&x, "a.exe"), 0);                               /* empty list */
}

static void test_deny(void)
{
    gl_list deny = {0};
    gl_add_deny(&deny);
    gl_add_csv(&deny, L"SomeApp.exe, steam.exe");
    gl_sort_unique(&deny);
    EQ(gl_has(&deny, "steam.exe"), 1);
    EQ(gl_has(&deny, "riot client.exe"), 1);
    EQ(gl_has(&deny, "someapp.exe"), 1);
    EQ(gl_has(&deny, "explorer.exe"), 1);
    EQ(gl_has(&deny, "game.exe"), 0);
    EQ(gl_has(&deny, "steam"), 0);
    for (int i = 1; i < deny.n; i++) EQ(strcmp(deny.v[i - 1], deny.v[i]) < 0, 1);   /* sorted, no duplicates */
    gl_free(&deny);
}

static void test_libs(void)
{
    gl_libs_init(L" D:/Games , E:\\More\\Stuff\\;;");
    EQ(gl_in_lib(L"D:\\Games\\Foo\\foo.exe"), 1);
    EQ(gl_in_lib(L"e:\\more\\stuff\\g.exe"), 1);
    EQ(gl_in_lib(L"D:\\GamesOld\\x.exe"), 0);                 /* folder names match whole */
    EQ(gl_in_lib(L"C:\\Program Files (x86)\\Steam\\steamapps\\common\\Hades\\Hades.exe"), 1);
    EQ(gl_in_lib(L"C:\\Riot Games\\VALORANT\\live\\VALORANT.exe"), 1);
    EQ(gl_in_lib(L"C:\\Riot Games\\Riot Client\\RiotClientServices.exe"), 0);   /* launcher */
    EQ(gl_in_lib(L"C:\\Program Files\\Epic Games\\Launcher\\Portal\\x.exe"), 0);
    EQ(gl_in_lib(L"C:\\Program Files\\Tools\\x.exe"), 0);
    gl_libs_init(NULL);
    EQ(gl_in_lib(L"D:\\Games\\Foo\\foo.exe"), 0);
    EQ(gl_in_lib(L"C:\\XboxGames\\Forza\\Content\\forza.exe"), 1);
}

int main(void)
{
    test_report();
    test_path_pid();
    test_poll_fit();
    test_ensure_poll();
    test_parse_rgb();
    test_ensure_static();
    test_exe_key();
    test_csv();
    test_deny();
    test_libs();
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
