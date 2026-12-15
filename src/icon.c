/* icon.c - see icon.h.
 * Shape: analytic signed distance of a rounded rectangle -> exact anti-aliased edges at any size.
 * Text: GDI at 4x resolution into a coverage mask, centred on its ink bounds, box-filtered down. */
#include "icon.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define SS 4   /* text supersampling factor */

static double clampd(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

/* signed distance from point p to a rounded rectangle centred at c with half extents h, radius r */
static double sd_round_rect(double px, double py, double cx, double cy, double hx, double hy, double r)
{
    double qx = fabs(px - cx) - (hx - r), qy = fabs(py - cy) - (hy - r);
    double ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
    double inside = qx > qy ? qx : qy;
    return sqrt(ox * ox + oy * oy) + (inside < 0 ? inside : 0) - r;
}

static HFONT make_font(int h)
{
    static const wchar_t *faces[] = { L"Bahnschrift SemiBold Condensed", L"Bahnschrift", L"Segoe UI Semibold" };
    for (size_t i = 0; i < sizeof faces / sizeof *faces; i++) {
        HFONT f = CreateFontW(-h, 0, 0, 0, i == 1 ? FW_BOLD : FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET,
                              OUT_TT_PRECIS, 0, ANTIALIASED_QUALITY, 0, faces[i]);
        HDC dc = CreateCompatibleDC(NULL);
        HGDIOBJ old = SelectObject(dc, f);
        wchar_t got[64] = L"";
        GetTextFaceW(dc, 64, got);
        SelectObject(dc, old);
        DeleteDC(dc);
        if (!_wcsicmp(got, faces[i]) || (i == 0 && !_wcsnicmp(got, L"Bahnschrift", 11))) return f;
        DeleteObject(f);
    }
    return CreateFontW(-h, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
}

/* Text coverage mask (size*size, 0..1), fitted into the box (bw x bh) centred at (cx, cy), all in pixels.
 * Measured on a canvas 4x wider and 2x taller than the icon, so oversized text is never clipped into "fitting". */
static void text_mask(const wchar_t *text, int size, double cx, double cy, double bw, double bh, float *cov)
{
    int S = size * SS, MW = 4 * S, MH = 2 * S;
    BITMAPINFO bi = { .bmiHeader = { sizeof(BITMAPINFOHEADER), MW, -MH, 1, 32, BI_RGB, 0, 0, 0, 0, 0 } };
    DWORD *px;
    HDC dc = CreateCompatibleDC(NULL);
    HBITMAP bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&px, NULL, 0);
    HGDIOBJ oldbm = SelectObject(dc, bm);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    int len = (int)wcslen(text), ox = S / 4, oy = S / 4;

    /* largest font whose ink fits the box */
    int x0 = 0, y0 = 0, x1 = -1, y1 = -1;
    HFONT font = NULL;
    for (int h = (int)(bh * SS * 1.6); h > 4; h -= (h > 40 ? 2 : 1)) {
        if (font) DeleteObject(font);
        font = make_font(h);
        SelectObject(dc, font);
        memset(px, 0, (size_t)MW * MH * 4);
        TextOutW(dc, ox, oy, text, len);
        GdiFlush();
        x0 = MW; y0 = MH; x1 = -1; y1 = -1;
        for (int y = 0; y < MH; y++)
            for (int x = 0; x < MW; x++)
                if (px[y * MW + x] & 0xFF) { if (x < x0) x0 = x; if (x > x1) x1 = x; if (y < y0) y0 = y; if (y > y1) y1 = y; }
        if (x1 < 0) continue;
        if (x1 < MW - 1 && y1 < MH - 1 && x1 - x0 + 1 <= bw * SS && y1 - y0 + 1 <= bh * SS) break;
    }
    /* draw again so the ink box is centred on (cx, cy) of the icon (top-left S x S of the canvas) */
    memset(px, 0, (size_t)MW * MH * 4);
    if (x1 >= 0) {
        double inkcx = (x0 + x1 + 1) / 2.0, inkcy = (y0 + y1 + 1) / 2.0;
        int dx = (int)lround(cx * SS - inkcx), dy = (int)lround(cy * SS - inkcy);
        TextOutW(dc, ox + dx, oy + dy, text, len);
        GdiFlush();
    }
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++) {
            unsigned sum = 0;
            for (int j = 0; j < SS; j++)
                for (int i = 0; i < SS; i++) sum += px[(y * SS + j) * MW + x * SS + i] & 0xFF;
            cov[y * size + x] = sum / (255.0f * SS * SS);
        }
    SelectObject(dc, oldbm);
    DeleteObject(bm);
    if (font) DeleteObject(font);
    DeleteDC(dc);
}

static double lin(double a, double b, double t) { return a + (b - a) * t; }

void icon_render_bgra(const icon_spec *s, int size, uint32_t *out)
{
    const double n = size, r = n * 0.28;
    const int bar = s->bar_pct >= 0;
    /* layout: text box and optional level bar */
    double bar_h = bar ? (n < 24 ? 2 : n * 0.11) : 0, bar_y = n - n * 0.10 - bar_h;   /* 2 px in the tray, proportional when large */
    double bar_x0 = n * 0.17, bar_x1 = n - n * 0.17;
    double tcx = n / 2.0, tcy = bar ? bar_y / 2.0 + 0.3 : n / 2.0;
    double tbw = n * 0.84, tbh = bar ? n * 0.55 : n * 0.62;

    float *cov = calloc((size_t)size * size, sizeof *cov);
    text_mask(s->text, size, tcx, tcy, tbw, tbh, cov);

    double br = GetRValue(s->bg), bgc = GetGValue(s->bg), bb = GetBValue(s->bg);
    double fr = GetRValue(s->fg), fgc = GetGValue(s->fg), fb = GetBValue(s->fg);
    int light_text = (fr + fgc + fb) > 384;
    double shadow_y = n < 24 ? 0.75 : n * 0.035;

    for (int y = 0; y < size; y++) {
        /* vertical gradient: 14 % lighter at the top, 12 % darker at the bottom */
        double t = (y + 0.5) / n, k = t < 0.5 ? (0.5 - t) * 2 * 0.14 : -(t - 0.5) * 2 * 0.12;
        double gr = k > 0 ? lin(br, 255, k) : lin(br, 0, -k);
        double gg = k > 0 ? lin(bgc, 255, k) : lin(bgc, 0, -k);
        double gb = k > 0 ? lin(bb, 255, k) : lin(bb, 0, -k);
        for (int x = 0; x < size; x++) {
            double a = clampd(0.5 - sd_round_rect(x + 0.5, y + 0.5, n / 2, n / 2, n / 2, n / 2, r), 0, 1);
            double cr = gr, cg = gg, cb = gb;
            /* soft shadow under light text */
            if (light_text) {
                int sy = (int)floor(y - shadow_y);
                double sc = sy >= 0 ? cov[sy * size + x] * (1 - (y - shadow_y - sy)) + (sy + 1 < size && sy + 1 >= 0 ? cov[(sy + 1) * size + x] * (y - shadow_y - sy) : 0) : 0;
                double d = 0.30 * sc;
                cr *= 1 - d; cg *= 1 - d; cb *= 1 - d;
            }
            /* level bar: dark track, light fill */
            if (bar) {
                double ba = clampd(0.5 - sd_round_rect(x + 0.5, y + 0.5, (bar_x0 + bar_x1) / 2, bar_y + bar_h / 2,
                                                       (bar_x1 - bar_x0) / 2, bar_h / 2, bar_h / 2), 0, 1);
                if (ba > 0) {
                    double fill_x = bar_x0 + (bar_x1 - bar_x0) * clampd(s->bar_pct / 100.0, 0, 1);
                    double fa = clampd(fill_x - x, 0, 1);                       /* horizontal AA at the fill edge */
                    double tr = cr * 0.62, tg = cg * 0.62, tb = cb * 0.62;      /* track */
                    double lr = lin(tr, fr, 0.92), lg = lin(tg, fgc, 0.92), lb = lin(tb, fb, 0.92);
                    double mr = lin(tr, lr, fa), mg = lin(tg, lg, fa), mb = lin(tb, lb, fa);
                    cr = lin(cr, mr, ba); cg = lin(cg, mg, ba); cb = lin(cb, mb, ba);
                }
            }
            double c = cov[y * size + x];
            cr = lin(cr, fr, c); cg = lin(cg, fgc, c); cb = lin(cb, fb, c);
            uint32_t A = (uint32_t)lround(a * 255);
            out[y * size + x] = A ? (A << 24) | ((uint32_t)lround(cr) << 16) | ((uint32_t)lround(cg) << 8) | (uint32_t)lround(cb) : 0;
        }
    }
    free(cov);
}

HICON icon_render(const icon_spec *s, int size)
{
    BITMAPINFO bi = { .bmiHeader = { sizeof(BITMAPINFOHEADER), size, -size, 1, 32, BI_RGB, 0, 0, 0, 0, 0 } };
    uint32_t *px;
    HDC dc = GetDC(NULL);
    HBITMAP color = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&px, NULL, 0);
    ReleaseDC(NULL, dc);
    HBITMAP mask = CreateBitmap(size, size, 1, 1, NULL);
    icon_render_bgra(s, size, px);
    GdiFlush();
    ICONINFO ii = { TRUE, 0, 0, mask, color };
    HICON ic = CreateIconIndirect(&ii);
    DeleteObject(color);
    DeleteObject(mask);
    return ic;
}
