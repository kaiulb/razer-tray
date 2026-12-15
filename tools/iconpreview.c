/* iconpreview - render all tray icon states at 16/20/24/32 px, with and without battery bar,
 * zoomed 4x (nearest neighbour) on dark and light taskbar backgrounds, into a 24-bit BMP.
 * usage: iconpreview out.bmp            all states and sizes
 *        iconpreview out.bmp readme [2] README legend (optionally at 2x)
 *        iconpreview out.bmp hero       README top image (192 px badges) */
#include "../src/icon.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define Z 4
#define CELL (32 * Z + 16)
#define COLS 8
#define ROWS 6

typedef struct { const wchar_t *t; COLORREF bg, fg; int pct; } st;
static const st states[ROWS] = {
    { L"1k",  RGB(46, 125, 50),  RGB(255, 255, 255), 87 },
    { L"1k",  RGB(249, 168, 37), RGB(24, 24, 24),    34 },
    { L"4k",  RGB(198, 40, 40),  RGB(255, 255, 255), 12 },
    { L"8k",  RGB(21, 101, 192), RGB(255, 255, 255), 100 },
    { L"500", RGB(97, 97, 97),   RGB(255, 255, 255), 62 },
    { L"\x2013", RGB(97, 97, 97), RGB(255, 255, 255), 0 },
};
static const int sizes[4] = { 16, 20, 24, 32 };

static int write_bmp(const char *outp, const unsigned char *img, int W, int H);

static void blend(unsigned char *img, int W, int ox, int oy, const uint32_t *px, int sz)
{
    for (int y = 0; y < sz; y++)
        for (int x = 0; x < sz; x++) {
            uint32_t v = px[y * sz + x];
            double a = (v >> 24) / 255.0;
            unsigned char *p = img + ((size_t)(oy + y) * W + ox + x) * 3;
            p[0] = (unsigned char)(p[0] * (1 - a) + (v & 0xFF) * a);
            p[1] = (unsigned char)(p[1] * (1 - a) + ((v >> 8) & 0xFF) * a);
            p[2] = (unsigned char)(p[2] * (1 - a) + ((v >> 16) & 0xFF) * a);
        }
}

/* "readme" mode: legend image for the README, badges at 56 px x scale on the panel colour */
static int readme(const char *outp, int scale)
{
    int W = 640 * scale, H = 250 * scale, SZ = 56 * scale;
    unsigned char *img = malloc((size_t)W * H * 3);
    uint32_t *px = malloc((size_t)SZ * SZ * 4);
    for (int i = 0; i < W * H * 3; i++) img[i] = 0x1c;
    const st row1[5] = { { L"1k", RGB(46,125,50), RGB(255,255,255), 87 }, { L"1k", RGB(249,168,37), RGB(24,24,24), 34 },
                         { L"1k", RGB(198,40,40), RGB(255,255,255), 12 }, { L"1k", RGB(21,101,192), RGB(255,255,255), 100 },
                         { L"1k", RGB(97,97,97), RGB(255,255,255), 62 } };
    const st row2[4] = { { L"1k", RGB(46,125,50), RGB(255,255,255), 87 }, { L"4k", RGB(46,125,50), RGB(255,255,255), 87 },
                         { L"8k", RGB(46,125,50), RGB(255,255,255), 87 }, { L"500", RGB(46,125,50), RGB(255,255,255), 87 } };
    for (int r = 0; r < 2; r++)
        for (int i = 0; i < (r ? 4 : 5); i++) {
            const st *e = r ? &row2[i] : &row1[i];
            icon_spec sp = { e->t, e->bg, e->fg, e->pct };
            icon_render_bgra(&sp, SZ, px);
            blend(img, W, (170 + i * 84) * scale, (r ? 136 : 26) * scale, px, SZ);
        }
    int rc = write_bmp(outp, img, W, H);
    free(px); free(img);
    return rc;
}

/* "hero" mode: the two states for the top of the README, 192 px badges on a 1200 x 440 panel */
static int hero(const char *outp)
{
    enum { W = 1200, H = 440, SZ = 192 };
    unsigned char *img = malloc((size_t)W * H * 3);
    uint32_t *px = malloc((size_t)SZ * SZ * 4);
    for (int i = 0; i < W * H * 3; i++) img[i] = 0x1c;
    const st e[2] = { { L"1k", RGB(46,125,50), RGB(255,255,255), 87 }, { L"4k", RGB(46,125,50), RGB(255,255,255), 87 } };
    for (int i = 0; i < 2; i++) {
        icon_spec sp = { e[i].t, e[i].bg, e[i].fg, e[i].pct };
        icon_render_bgra(&sp, SZ, px);
        blend(img, W, (i ? 900 : 300) - SZ / 2, 72, px, SZ);
    }
    int rc = write_bmp(outp, img, W, H);
    free(px); free(img);
    return rc;
}

int main(int argc, char **argv)
{
    const char *outp = argc > 1 ? argv[1] : "iconpreview.bmp";
    if (argc > 2 && !strcmp(argv[2], "readme")) return readme(outp, argc > 3 ? atoi(argv[3]) : 1);
    if (argc > 2 && !strcmp(argv[2], "hero")) return hero(outp);
    int W = COLS * CELL + 16, H = 2 * ROWS * CELL + 32;
    unsigned char *img = malloc((size_t)W * H * 3);
    uint32_t px[32 * 32];
    for (int panel = 0; panel < 2; panel++) {
        unsigned char back = panel == 0 ? 0x1c : 0xf3;
        int py0 = panel * (ROWS * CELL + 16);
        for (int y = py0; y < py0 + ROWS * CELL + 16 && y < H; y++)
            for (int x = 0; x < W; x++) { unsigned char *p = img + ((size_t)y * W + x) * 3; p[0] = p[1] = p[2] = back; }
        for (int r = 0; r < ROWS; r++)
            for (int c = 0; c < COLS; c++) {
                int size = sizes[c % 4], withbar = c >= 4;
                icon_spec s = { states[r].t, states[r].bg, states[r].fg, withbar ? states[r].pct : -1 };
                icon_render_bgra(&s, size, px);
                int ox = 8 + c * CELL + (CELL - size * Z) / 2, oy = py0 + 8 + r * CELL + (CELL - size * Z) / 2;
                for (int y = 0; y < size * Z; y++)
                    for (int x = 0; x < size * Z; x++) {
                        uint32_t v = px[(y / Z) * size + x / Z];
                        double a = (v >> 24) / 255.0;
                        unsigned char *p = img + ((size_t)(oy + y) * W + ox + x) * 3;
                        p[0] = (unsigned char)(p[0] * (1 - a) + (v & 0xFF) * a);
                        p[1] = (unsigned char)(p[1] * (1 - a) + ((v >> 8) & 0xFF) * a);
                        p[2] = (unsigned char)(p[2] * (1 - a) + ((v >> 16) & 0xFF) * a);
                    }
            }
    }
    return write_bmp(outp, img, W, H);
}

static int write_bmp(const char *outp, const unsigned char *img, int W, int H)
{
    FILE *f = fopen(outp, "wb");
    if (!f) return 1;
    int stride = (W * 3 + 3) & ~3;
    unsigned int filesize = 54 + stride * H;
    unsigned char hdr[54] = { 'B', 'M' };
    *(unsigned int *)(hdr + 2) = filesize; *(unsigned int *)(hdr + 10) = 54; *(unsigned int *)(hdr + 14) = 40;
    *(int *)(hdr + 18) = W; *(int *)(hdr + 22) = -H; *(unsigned short *)(hdr + 26) = 1; *(unsigned short *)(hdr + 28) = 24;
    fwrite(hdr, 1, 54, f);
    unsigned char pad[3] = { 0 };
    for (int y = 0; y < H; y++) { fwrite(img + (size_t)y * W * 3, 1, W * 3, f); fwrite(pad, 1, stride - W * 3, f); }
    fclose(f);
    printf("%s %dx%d\n", outp, W, H);
    return 0;
}
