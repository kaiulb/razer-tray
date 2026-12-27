/* razer_proto.c - reports and commands (see razer.h). Portable C: no Windows API, all device I/O goes
 * through rz_cmd_ex (razer.c), so tests/unit.c runs this file against a simulated device. */
#include "razer.h"
#include <string.h>
#include <wctype.h>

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

/* ------------------------------------------------------------------ reports */

uint8_t rz_crc(const uint8_t req[RZ_REPORT_LEN])
{
    uint8_t crc = 0;
    for (int i = 3; i < 89; i++) crc ^= req[i];         /* XOR of report bytes 2..87 */
    return crc;
}

void rz_report(uint8_t req[RZ_REPORT_LEN], uint8_t tid, uint8_t size, uint8_t cls, uint8_t id,
               const uint8_t *args, int nargs)
{
    memset(req, 0, RZ_REPORT_LEN);
    req[2] = tid;
    req[6] = size;
    req[7] = cls;
    req[8] = id;
    if (args && nargs > 0) memcpy(req + 9, args, nargs > 80 ? 80 : (size_t)nargs);
    req[89] = rz_crc(req);
}

int rz_path_pid(const wchar_t *path)
{
    static const wchar_t key[] = L"vid_1532&pid_";
    for (const wchar_t *p = path; p && *p; p++) {
        size_t k = 0;
        while (key[k] && (wchar_t)towlower((wint_t)p[k]) == key[k]) k++;
        if (key[k]) continue;
        int pid = 0, digits = 0;
        for (const wchar_t *h = p + k; digits < 4 && iswxdigit((wint_t)*h); h++, digits++)
            pid = pid * 16 + (*h <= L'9' ? *h - L'0' : (int)towlower((wint_t)*h) - L'a' + 10);
        return digits ? pid : -1;
    }
    return -1;
}

/* ------------------------------------------------------------------ basic commands */

int rz_cmd(const rz_dev *d, uint8_t size, uint8_t cls, uint8_t id, const uint8_t *args, int nargs, uint8_t *resp)
{
    return rz_cmd_ex(d, size, cls, id, args, nargs, resp, NULL);
}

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
    if (rc != RZ_OK) cur = 0;
    /* try the wanted rate, then lower ones (an 8000 Hz setting on a 4000 Hz receiver is rejected) */
    for (int i = n - 1; i >= 0; i--) {
        if (rates[i] > want) continue;
        /* the higher rates were rejected and this one is already set: nothing to write */
        if (rates[i] == cur) { if (applied) *applied = cur; return RZ_OK; }
        rc = rz_set_poll(d, slot, rates[i]);
        if (rc == RZ_OK) { *changed = 1; if (applied) *applied = rates[i]; return RZ_OK; }
        if (rc != RZ_ST_FAIL && rc != RZ_ST_UNSUPPORTED) return rc;
    }
    return rc;
}

/* ------------------------------------------------------------------ lighting */

int rz_has_lighting(const rz_dev *d) { return d->caps.regions || d->caps.leds; }

int rz_parse_rgb(const char *s)
{
    int v = 0, n = 0;
    while (*s == ' ' || *s == '\t') s++;
    if (*s == '#') s++;
    for (; n < 6; n++, s++) {
        int c = *s >= '0' && *s <= '9' ? *s - '0' : *s >= 'a' && *s <= 'f' ? *s - 'a' + 10
              : *s >= 'A' && *s <= 'F' ? *s - 'A' + 10 : -1;
        if (c < 0) return -1;
        v = v * 16 + c;
    }
    while (*s == ' ' || *s == '\t') s++;
    return *s == 0 || *s == ';' ? v : -1;               /* an ini value may carry a comment */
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
