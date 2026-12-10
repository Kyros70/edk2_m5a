/*
 * M5A brightness slider. Writes HKLM\SOFTWARE\SprdPwrKey\Brightness (0..255), which the
 * sprdpwrkey driver polls and applies to the PWM backlight. The panel is fully bright at
 * 128, so the slider 0..100% maps to 13..128 (5%..50% of the Android level range).
 * Built as a 32-bit exe (runs on ARM64 Windows via emulation), so the 64-bit registry view
 * is requested explicitly.
 */
#include <windows.h>
#include <commctrl.h>
#include <stdio.h>

#define LV_MIN 13
#define LV_MAX 128
#define ID_TRACK 101
#define ID_LABEL 102

static HWND g_Track, g_Label;
static HFONT g_Font;

static HKEY OpenKey(void)
{
    HKEY k = NULL;
    RegCreateKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\SprdPwrKey", 0, NULL, 0,
                    KEY_READ | KEY_WRITE | KEY_WOW64_64KEY, NULL, &k, NULL);
    return k;
}

static int PctToLevel(int pct)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    return LV_MIN + (pct * (LV_MAX - LV_MIN)) / 100;
}

static int LevelToPct(int lv)
{
    int p = ((lv - LV_MIN) * 100) / (LV_MAX - LV_MIN);
    if (p < 0) p = 0;
    if (p > 100) p = 100;
    return p;
}

static void Apply(int pct)
{
    HKEY k = OpenKey();
    WCHAR t[64];
    DWORD v = (DWORD)PctToLevel(pct);
    if (k != NULL) {
        RegSetValueExW(k, L"Brightness", 0, REG_DWORD, (const BYTE *)&v, sizeof(v));
        RegCloseKey(k);
        swprintf(t, 64, L"Brightness: %d%%", pct);
    } else {
        swprintf(t, 64, L"Cannot write registry (run as administrator)");
    }
    SetWindowTextW(g_Label, t);
}

static int ReadPct(void)
{
    HKEY k = OpenKey();
    DWORD v = 0, sz = sizeof(v), type = 0;
    int pct = 100;
    if (k != NULL) {
        if (RegQueryValueExW(k, L"Brightness", NULL, &type, (BYTE *)&v, &sz) == ERROR_SUCCESS && type == REG_DWORD) {
            pct = LevelToPct((int)v);
        }
        RegCloseKey(k);
    }
    return pct;
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_CREATE: {
        int pct = ReadPct();
        g_Font = CreateFontW(34, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        g_Label = CreateWindowW(L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_CENTER, 20, 20, 560, 50, h, (HMENU)ID_LABEL, NULL, NULL);
        SendMessageW(g_Label, WM_SETFONT, (WPARAM)g_Font, TRUE);
        g_Track = CreateWindowW(TRACKBAR_CLASSW, L"", WS_CHILD | WS_VISIBLE | TBS_HORZ | TBS_NOTICKS,
                                20, 90, 560, 90, h, (HMENU)ID_TRACK, NULL, NULL);
        SendMessageW(g_Track, TBM_SETRANGE, TRUE, MAKELONG(0, 100));
        SendMessageW(g_Track, TBM_SETPAGESIZE, 0, 10);
        SendMessageW(g_Track, TBM_SETPOS, TRUE, pct);
        {
            WCHAR t[64];
            swprintf(t, 64, L"Brightness: %d%%", pct);
            SetWindowTextW(g_Label, t);
        }
        return 0;
    }
    case WM_HSCROLL:
        if ((HWND)l == g_Track) {
            Apply((int)SendMessageW(g_Track, TBM_GETPOS, 0, 0));
        }
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

int WINAPI wWinMain(HINSTANCE hi, HINSTANCE hp, LPWSTR cmd, int show)
{
    WNDCLASSW wc;
    HWND w;
    MSG msg;
    INITCOMMONCONTROLSEX ic = { sizeof(ic), ICC_BAR_CLASSES };
    (void)hp; (void)cmd;
    InitCommonControlsEx(&ic);
    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hi;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = L"M5ABrightness";
    RegisterClassW(&wc);
    w = CreateWindowW(L"M5ABrightness", L"M5A Brightness", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                      CW_USEDEFAULT, CW_USEDEFAULT, 620, 260, NULL, NULL, hi, NULL);
    ShowWindow(w, show);
    UpdateWindow(w);
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return (int)msg.wParam;
}
