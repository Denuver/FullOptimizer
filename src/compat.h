#pragma once
// Совместимость: функции новых версий Windows вызываются через GetProcAddress,
// поэтому программы запускаются на любой Windows 10/11, а на более старой показывают понятное сообщение
// вместо системной ошибки «точка входа не найдена».
#include <windows.h>
#pragma comment(lib, "gdi32.lib")   // GetDeviceCaps — запасной способ узнать DPI

inline DWORD WinBuild() {   // номер сборки Windows 10/11; 1 — Windows 8.1 и старше
    static DWORD b = 0;
    if (!b) {
        typedef LONG(WINAPI* RtlGetVersion_t)(PRTL_OSVERSIONINFOW);
        RTL_OSVERSIONINFOW v{ sizeof v };
        auto f = (RtlGetVersion_t)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
        b = f && f(&v) == 0 && v.dwMajorVersion >= 10 ? v.dwBuildNumber : 1;
    }
    return b;
}
inline bool IsWin11() { return WinBuild() >= 22000; }

// x64-программа на 64-битной Windows 10 (1607+) или 11; иначе — сообщение и выход
inline bool RequireSupportedWindows(const wchar_t* app) {
    if (WinBuild() >= 14393) return true;
    MessageBoxW(nullptr, WinBuild() >= 10240
        ? L"Нужна Windows 10 версии 1607 или новее (или Windows 11). Обновите Windows через «Центр обновления» и запустите программу снова."
        : L"Программа работает на Windows 10 и Windows 11 (64-бит). На Windows 7 и 8.1 она не запускается.", app, MB_ICONINFORMATION);
    return false;
}

inline BOOL Compat_SetProcessDpiAware() {
    typedef BOOL(WINAPI* F)(DPI_AWARENESS_CONTEXT);
    if (auto f = (F)GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext"))
        if (f(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) || f(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE)) return TRUE;
    return SetProcessDPIAware();
}
inline UINT Compat_GetDpiForWindow(HWND h) {
    typedef UINT(WINAPI* F)(HWND);
    static F f = (F)GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
    if (f) return f(h);
    HDC dc = GetDC(h); int d = GetDeviceCaps(dc, LOGPIXELSX); ReleaseDC(h, dc);
    return d > 0 ? (UINT)d : 96;
}
inline int Compat_GetSystemMetricsForDpi(int i, UINT dpi) {
    typedef int(WINAPI* F)(int, UINT);
    static F f = (F)GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetSystemMetricsForDpi");
    return f ? f(i, dpi) : GetSystemMetrics(i);
}
inline BOOL Compat_SetProcessInformation(HANDLE p, PROCESS_INFORMATION_CLASS c, LPVOID info, DWORD size) {
    typedef BOOL(WINAPI* F)(HANDLE, PROCESS_INFORMATION_CLASS, LPVOID, DWORD);
    static F f = (F)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetProcessInformation");
    return f ? f(p, c, info, size) : FALSE;
}
#define SetProcessDpiAwarenessContext(x) Compat_SetProcessDpiAware()
#define GetDpiForWindow(h) Compat_GetDpiForWindow(h)
#define GetSystemMetricsForDpi(i, d) Compat_GetSystemMetricsForDpi(i, d)
#define SetProcessInformation(p, c, i, s) Compat_SetProcessInformation(p, c, i, s)
