#include "app.h"
#include <winioctl.h>
#include <dxgi.h>
#include <powrprof.h>

static SysInfo g_sys;
SysInfo& Sys() { return g_sys; }

// жёсткий диск или SSD: у HDD есть «штраф за поиск» (головки двигаются), у SSD нет. Без прав администратора тоже работает
static int SystemDiskIsHdd() {
    wchar_t win[MAX_PATH]; if (!GetWindowsDirectoryW(win, MAX_PATH)) return -1;
    wchar_t dev[] = L"\\\\.\\C:"; dev[4] = win[0];
    HANDLE h = CreateFileW(dev, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return -1;
    STORAGE_PROPERTY_QUERY q{}; q.PropertyId = StorageDeviceSeekPenaltyProperty; q.QueryType = PropertyStandardQuery;
    DEVICE_SEEK_PENALTY_DESCRIPTOR d{}; DWORD got = 0;
    BOOL ok = DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, &d, sizeof d, &got, nullptr);
    CloseHandle(h);
    return ok && got >= sizeof d ? (d.IncursSeekPenalty ? 1 : 0) : -1;
}

static ULONGLONG g_pi, g_pk, g_pu;
static ULONGLONG FT(const FILETIME& f) { return ((ULONGLONG)f.dwHighDateTime << 32) | f.dwLowDateTime; }

void SampleSys() {
    FILETIME i, k, u;
    if (GetSystemTimes(&i, &k, &u)) {
        ULONGLONG di = FT(i) - g_pi, tot = (FT(k) - g_pk) + (FT(u) - g_pu);
        g_pi = FT(i); g_pk = FT(k); g_pu = FT(u);
        if (tot > 0) g_sys.cpuLoad = (double)(tot - di) * 100.0 / (double)tot;
        if (g_sys.cpuLoad < 0) g_sys.cpuLoad = 0; if (g_sys.cpuLoad > 100) g_sys.cpuLoad = 100;
    }
    MEMORYSTATUSEX m{ sizeof m };
    if (GlobalMemoryStatusEx(&m)) {
        g_sys.ramTotal = m.ullTotalPhys; g_sys.ramUsed = m.ullTotalPhys - m.ullAvailPhys; g_sys.ramLoad = m.dwMemoryLoad;
    }
    SYSTEM_POWER_STATUS ps{};
    if (GetSystemPowerStatus(&ps)) g_sys.onBattery = g_sys.laptop && ps.ACLineStatus == 0;
}

std::wstring UptimeStr() {
    ULONGLONG s = GetTickCount64() / 1000;
    ULONGLONG d = s / 86400, h = (s / 3600) % 24, m = (s / 60) % 60;
    if (d) return Fmt(L"%llu д %llu ч %llu мин", d, h, m);
    return Fmt(L"%llu ч %llu мин", h, m);
}

static void ReadSmbiosMemory() {
    UINT size = GetSystemFirmwareTable('RSMB', 0, nullptr, 0);
    if (!size) return;
    std::vector<BYTE> buf(size);
    if (GetSystemFirmwareTable('RSMB', 0, buf.data(), size) != size) return;
    DWORD len = *(DWORD*)(buf.data() + 4);
    BYTE* p = buf.data() + 8; BYTE* end = p + len;
    if (end > buf.data() + size) end = buf.data() + size;
    int type = 0, configured = 0, rated = 0, modules = 0;
    while (p + 4 <= end) {
        BYTE t = p[0], l = p[1];
        if (l < 4 || p + l > end) break;
        if (t == 17 && l >= 0x17) {
            WORD sz = *(WORD*)(p + 0x0C);
            if (sz != 0 && sz != 0xFFFF) {
                modules++;
                type = p[0x12];
                WORD sp = *(WORD*)(p + 0x15); if (sp > rated) rated = sp;
                if (l >= 0x22) { WORD cs = *(WORD*)(p + 0x20); if (cs > configured) configured = cs; }
            }
        }
        if (t == 127) break;
        BYTE* q = p + l;
        while (q + 1 < end && !(q[0] == 0 && q[1] == 0)) q++;
        p = q + 2;
    }
    g_sys.ramModules = modules;
    g_sys.ramSpeed = configured ? configured : rated;
    switch (type) {
    case 0x18: g_sys.ramType = L"DDR3"; break;
    case 0x1A: g_sys.ramType = L"DDR4"; break;
    case 0x1E: g_sys.ramType = L"LPDDR4"; break;
    case 0x22: g_sys.ramType = L"DDR5"; break;
    case 0x23: g_sys.ramType = L"LPDDR5"; break;
    default:   g_sys.ramType = L"";
    }
}

void InitSysInfo() {
    std::wstring s;
    if (RegReadSz(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString", s)) {
        while (!s.empty() && s.back() == L' ') s.pop_back();
        size_t a = s.find_first_not_of(L' '); g_sys.cpu = a == std::wstring::npos ? s : s.substr(a);
    }
    g_sys.threads = (int)GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    g_sys.sysDiskHdd = SystemDiskIsHdd();
    DWORD len = 0; GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &len);
    std::vector<BYTE> lp(len);
    if (len && GetLogicalProcessorInformationEx(RelationProcessorCore, (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)lp.data(), &len)) {
        for (DWORD off = 0; off < len;) { auto e = (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)(lp.data() + off); g_sys.cores++; off += e->Size; }
    }

    IDXGIFactory1* f = nullptr;
    if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&f))) {
        IDXGIAdapter1* a = nullptr;
        for (UINT i = 0; f->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; i++) {
            DXGI_ADAPTER_DESC1 d; a->GetDesc1(&d);
            if (!(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && d.DedicatedVideoMemory >= g_sys.vram && d.VendorId != 0x1414) {
                g_sys.vram = d.DedicatedVideoMemory; g_sys.gpu = d.Description;
            }
            a->Release();
        }
        f->Release();
    }
    if (g_sys.gpu.empty()) g_sys.gpu = L"не определена";

    const std::wstring CV = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
    std::wstring prod, disp, build; DWORD ubr = 0;
    RegReadSz(HKEY_LOCAL_MACHINE, CV, L"ProductName", prod);
    RegReadSz(HKEY_LOCAL_MACHINE, CV, L"DisplayVersion", disp);
    RegReadSz(HKEY_LOCAL_MACHINE, CV, L"CurrentBuildNumber", build);
    RegReadDword(HKEY_LOCAL_MACHINE, CV, L"UBR", ubr);
    if (_wtoi(build.c_str()) >= 22000) { size_t p = prod.find(L"Windows 10"); if (p != std::wstring::npos) prod.replace(p, 10, L"Windows 11"); }
    g_sys.os = prod + (disp.empty() ? L"" : L" " + disp);
    g_sys.build = build + L"." + std::to_wstring(ubr);

    ULARGE_INTEGER fa, tot, fr;
    if (GetDiskFreeSpaceExW((ExpandEnv(L"%SystemDrive%") + L"\\").c_str(), &fa, &tot, &fr)) { g_sys.diskTotal = tot.QuadPart; g_sys.diskFree = fa.QuadPart; }

    DEVMODEW dm{}; dm.dmSize = sizeof dm;
    if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm)) {
        g_sys.monW = dm.dmPelsWidth; g_sys.monH = dm.dmPelsHeight; g_sys.monHz = dm.dmDisplayFrequency; g_sys.monMaxHz = g_sys.monHz;
        DEVMODEW m{}; m.dmSize = sizeof m;
        for (DWORD i = 0; EnumDisplaySettingsW(nullptr, i, &m); i++)
            if (m.dmPelsWidth == dm.dmPelsWidth && m.dmPelsHeight == dm.dmPelsHeight && (int)m.dmDisplayFrequency > g_sys.monMaxHz) g_sys.monMaxHz = m.dmDisplayFrequency;
        g_sys.monitor = Fmt(L"%d×%d · %d Гц", g_sys.monW, g_sys.monH, g_sys.monHz);
    }

    g_sys.laptop = IsLaptop();
    ReadSmbiosMemory();
    g_sys.plan = SchemeName(ActiveScheme());
    SampleSys();
}

void BuildTips() {
    auto& s = g_sys; s.tips.clear();
    s.plan = SchemeName(ActiveScheme());
    bool ddr4 = s.ramType == L"DDR4", ddr5 = s.ramType == L"DDR5";
    if (s.ramSpeed && ((ddr4 && s.ramSpeed <= 2666) || (ddr5 && s.ramSpeed <= 4800)) && !s.laptop)
        s.tips.push_back({ 2, Fmt(L"Память работает на %d МТ/с — похоже, XMP/EXPO выключен в BIOS. Включение даёт +10–20%% FPS в процессорных играх.", s.ramSpeed) });
    if (s.monMaxHz > s.monHz && s.monHz > 0)
        s.tips.push_back({ 2, Fmt(L"Монитор работает на %d Гц, а поддерживает %d Гц. Смените частоту: Параметры → Дисплей → Расширенные параметры.", s.monHz, s.monMaxHz) });
    if (s.onBattery)
        s.tips.push_back({ 1, L"Ноутбук работает от батареи — производительность ограничена. Для игр подключите зарядку." });
    if (s.diskTotal && s.diskFree * 100 / s.diskTotal < 12)
        s.tips.push_back({ 1, L"На системном диске меньше 12% свободного места — запустите очистку." });
    if (s.ramModules == 1 && !s.laptop)
        s.tips.push_back({ 1, L"Установлен один модуль памяти: двухканальный режим (2 планки) заметно поднимает FPS." });
    int recTotal = 0, recApplied = 0;
    for (auto& t : Tweaks()) if (InFullOptimize(t) && t.available) { recTotal++; if (t.applied) recApplied++; }
    if (recApplied < recTotal)
        s.tips.push_back({ 1, Fmt(L"Применено %d из %d рекомендуемых твиков — нажмите «Оптимизировать».", recApplied, recTotal) });
    if (s.tips.empty()) s.tips.push_back({ 0, L"Проблем не найдено. Система настроена хорошо." });
}
