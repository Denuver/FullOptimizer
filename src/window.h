#pragma once
// Общие помощники для окна без системной рамки (PC Optimizer и AfterInstall):
// изменение размера за края, корректное развёртывание на весь экран, привязка Aero Snap.
#include <windows.h>

// WM_NCCALCSIZE: вся площадь окна — клиентская. В развёрнутом состоянии Windows
// выносит окно за край монитора на толщину рамки — убираем этот вылет.
inline LRESULT BorderlessCalcSize(HWND h, LPARAM lp) {
    if (IsZoomed(h)) {
        auto p = (NCCALCSIZE_PARAMS*)lp;
        UINT dpi = GetDpiForWindow(h);
        int pad = GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
        int fx = GetSystemMetricsForDpi(SM_CXFRAME, dpi) + pad;
        int fy = GetSystemMetricsForDpi(SM_CYFRAME, dpi) + pad;
        p->rgrc[0].left += fx; p->rgrc[0].right -= fx;
        p->rgrc[0].top += fy; p->rgrc[0].bottom -= fy;
    }
    return 0;
}

// Зоны изменения размера по краям окна (6 логических пикселей). 0 — не край.
inline LRESULT ResizeHitTest(HWND h, POINT client) {
    if (IsZoomed(h)) return 0;
    RECT rc; GetClientRect(h, &rc);
    int b = MulDiv(6, (int)GetDpiForWindow(h), 96);
    bool l = client.x < b, r = client.x >= rc.right - b, t = client.y < b, bt = client.y >= rc.bottom - b;
    if (t && l) return HTTOPLEFT;
    if (t && r) return HTTOPRIGHT;
    if (bt && l) return HTBOTTOMLEFT;
    if (bt && r) return HTBOTTOMRIGHT;
    if (l) return HTLEFT;
    if (r) return HTRIGHT;
    if (t) return HTTOP;
    if (bt) return HTBOTTOM;
    return 0;
}

// Кнопки окна вызываются во время отрисовки кадра. Менять размер окна прямо там нельзя:
// холст Direct2D в этот момент занят и не меняет размер — картинка растягивается.
// Поэтому команду ставим в очередь, она выполнится после кадра.
inline void ToggleMaximize(HWND h) { PostMessageW(h, WM_SYSCOMMAND, IsZoomed(h) ? SC_RESTORE : SC_MAXIMIZE, 0); }
inline void MinimizeLater(HWND h) { PostMessageW(h, WM_SYSCOMMAND, SC_MINIMIZE, 0); }

// Страховка: перед кадром холст всегда совпадает с окном по размеру.
template <class RT> inline void SyncTargetSize(HWND h, RT* target) {
    RECT rc; GetClientRect(h, &rc);
    if (rc.right <= 0 || rc.bottom <= 0) return;
    D2D1_SIZE_U ps = target->GetPixelSize();
    if (ps.width != (UINT32)rc.right || ps.height != (UINT32)rc.bottom) target->Resize(D2D1::SizeU(rc.right, rc.bottom));
}

// Маленький экран (ноутбук 1366×768 с масштабом 125% и т.п.): во сколько раз уменьшить интерфейс,
// чтобы минимальное окно поместилось в рабочую область монитора. 1 — уменьшать не нужно.
inline float FitScale(HWND h, float scale, float minW, float minH, const RECT* target = nullptr) {
    MONITORINFO mi{ sizeof mi };
    GetMonitorInfoW(target ? MonitorFromRect(target, MONITOR_DEFAULTTONEAREST) : MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi);
    float aw = (float)(mi.rcWork.right - mi.rcWork.left), ah = (float)(mi.rcWork.bottom - mi.rcWork.top);
    float k = aw / (minW * scale), k2 = ah / (minH * scale);
    if (k2 < k) k = k2;
    if (k > 1.f) k = 1.f;
    return k < 0.6f ? 0.6f : k;
}

// Начальный размер: желаемый, но не больше рабочей области монитора; окно по центру.
inline void PlaceInitial(HWND h, float wantW, float wantH, float scale) {
    HMONITOR mon = MonitorFromWindow(h, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{ sizeof mi }; GetMonitorInfoW(mon, &mi);
    RECT wa = mi.rcWork;
    int aw = wa.right - wa.left, ah = wa.bottom - wa.top;
    int ww = (int)(wantW * scale), wh = (int)(wantH * scale);
    if (ww > aw) ww = aw;
    if (wh > ah) wh = ah;
    SetWindowPos(h, nullptr, wa.left + (aw - ww) / 2, wa.top + (ah - wh) / 2, ww, wh, SWP_NOZORDER | SWP_FRAMECHANGED);
}
