/* fakegame - test helper: shows an 800x600 window for N seconds (default 25), then exits. */
#include <windows.h>
#include <stdlib.h>
static LRESULT CALLBACK wp(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_TIMER || m == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProcW(h, m, w, l);
}
int WINAPI wWinMain(HINSTANCE i, HINSTANCE p, PWSTR c, int s)
{
    (void)p; (void)s;
    int secs = c && *c ? _wtoi(c) : 25;
    WNDCLASSW wc = { .lpfnWndProc = wp, .hInstance = i, .lpszClassName = L"FakeGame", .hbrBackground = (HBRUSH)(COLOR_WINDOW + 1) };
    RegisterClassW(&wc);
    HWND h = CreateWindowW(L"FakeGame", L"razer-tray test window", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 40, 40, 800, 600, NULL, NULL, i, NULL);
    SetTimer(h, 1, (UINT)(secs > 0 ? secs : 25) * 1000, NULL);
    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) DispatchMessageW(&m);
    return 0;
}
