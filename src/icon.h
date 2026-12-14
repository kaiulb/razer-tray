/* icon.h - anti-aliased tray badge: rounded square with gradient, centred text, optional level bar. */
#pragma once
#include <windows.h>
#include <stdint.h>

typedef struct {
    const wchar_t *text;   /* e.g. L"1k" */
    COLORREF bg;           /* badge colour */
    COLORREF fg;           /* text colour */
    int bar_pct;           /* 0..100 draws a level bar at the bottom, -1 = none */
} icon_spec;

/* Render size x size pixels as straight (non-premultiplied) BGRA, top-down. */
void icon_render_bgra(const icon_spec *s, int size, uint32_t *out);

/* Same as an HICON for the tray. */
HICON icon_render(const icon_spec *s, int size);
