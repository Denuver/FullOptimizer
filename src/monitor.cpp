// Монитор: графики нагрузки (ЦП, ОЗУ, видеокарта, диск, сеть) и программы, которые больше всего грузят ПК.
// Данные собирает фоновый поток раз в секунду и только пока открыта страница с графиками (главная или «Монитор»):
// в фоне и в свёрнутом окне программа ничего не замеряет.
#include <winsock2.h>   // до app.h (windows.h): иначе GetIfTable2/MIB_IF_TABLE2 не объявлены
#include <ws2ipdef.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include "app.h"
#include <pdh.h>
#include <pdhmsg.h>
#include <tlhelp32.h>
#include <psapi.h>
#include <thread>
#include <mutex>
#include <atomic>
#include <map>
#include <algorithm>
#include <cwctype>
#pragma comment(lib, "pdh.lib")
#pragma comment(lib, "version.lib")

namespace {
const size_t HIST = 120;   // две минуты истории
std::mutex g_mx;
std::vector<MonSample> g_hist;
std::vector<ProcGroup> g_procs;
std::atomic<ULONGLONG> g_aliveUntil{ 0 }, g_procsUntil{ 0 };
std::atomic<bool> g_started{ false };
std::atomic<int> g_ver{ 0 };   // номер замера: растёт раз в секунду

ULONGLONG FT(const FILETIME& f) { return ((ULONGLONG)f.dwHighDateTime << 32) | f.dwLowDateTime; }
std::wstring Lower(std::wstring s) { if (!s.empty()) CharLowerBuffW(&s[0], (DWORD)s.size()); return s; }

// ---- процессы
std::map<DWORD, ULONGLONG> g_prevCpu;             // pid → время ЦП в прошлом замере
std::map<std::wstring, std::wstring> g_descCache;  // путь → «описание файла» (Google Chrome, Discord…)

std::wstring FileDesc(const std::wstring& path) {
    if (path.empty()) return L"";
    auto it = g_descCache.find(path);
    if (it != g_descCache.end()) return it->second;
    std::wstring d;
    DWORD hnd = 0, sz = GetFileVersionInfoSizeW(path.c_str(), &hnd);
    if (sz) {
        std::vector<BYTE> buf(sz);
        if (GetFileVersionInfoW(path.c_str(), 0, sz, buf.data())) {
            struct LangCp { WORD lang, cp; } *lc = nullptr;
            UINT n = 0;
            if (VerQueryValueW(buf.data(), L"\\VarFileInfo\\Translation", (void**)&lc, &n) && lc && n >= sizeof(LangCp)) {
                wchar_t key[80];
                swprintf_s(key, L"\\StringFileInfo\\%04x%04x\\FileDescription", lc->lang, lc->cp);
                wchar_t* v = nullptr; UINT vl = 0;
                if (VerQueryValueW(buf.data(), key, (void**)&v, &vl) && v && vl > 1) d = v;
            }
        }
    }
    while (!d.empty() && iswspace(d.back())) d.pop_back();
    if (d.size() > 60) d = d.substr(0, 60);
    g_descCache[path] = d;
    return d;
}

void SampleProcesses(double sec) {
    int ncpu = (int)GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    if (ncpu < 1) ncpu = 1;
    std::map<std::wstring, ProcGroup> groups;
    std::map<DWORD, ULONGLONG> cur;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe{ sizeof pe };
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        DWORD pid = pe.th32ProcessID;
        if (pid == 0) continue;   // «Бездействие системы»
        double cpu = 0; uint64_t ram = 0; std::wstring path;
        if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
            FILETIME c, e, k, u;
            if (GetProcessTimes(h, &c, &e, &k, &u)) {
                ULONGLONG t = FT(k) + FT(u);
                cur[pid] = t;
                auto it = g_prevCpu.find(pid);
                if (it != g_prevCpu.end() && sec > 0 && t >= it->second) cpu = (double)(t - it->second) / 1e7 / sec / ncpu * 100.0;
            }
            PROCESS_MEMORY_COUNTERS pmc{ sizeof pmc };
            if (GetProcessMemoryInfo(h, &pmc, sizeof pmc)) ram = pmc.WorkingSetSize;
            wchar_t buf[1024]; DWORD n = 1024;
            if (QueryFullProcessImageNameW(h, 0, buf, &n)) path.assign(buf, n);
            CloseHandle(h);
        }
        ProcGroup& g = groups[Lower(pe.szExeFile)];
        if (g.exe.empty()) g.exe = pe.szExeFile;
        if (g.path.empty()) g.path = path;
        g.cpu += cpu; g.ram += ram; g.count++;
        g.pids.push_back(pid);
        if (pid == GetCurrentProcessId()) g.self = true;
    }
    CloseHandle(snap);
    g_prevCpu.swap(cur);
    std::vector<ProcGroup> v;
    v.reserve(groups.size());
    for (auto& kv : groups) {
        ProcGroup g = kv.second;
        std::wstring d = FileDesc(g.path);
        std::wstring base = g.exe;
        if (base.size() > 4 && Lower(base.substr(base.size() - 4)) == L".exe") base.resize(base.size() - 4);
        g.title = d.empty() ? base : d;
        g.protect = g.self || IsProtectedProcess(g.exe);
        if (g.cpu > 100) g.cpu = 100;
        v.push_back(std::move(g));
    }
    std::lock_guard<std::mutex> lk(g_mx);
    g_procs.swap(v);
}

// ---- общая нагрузка
struct Pdh {
    PDH_HQUERY q = nullptr;
    PDH_HCOUNTER disk = nullptr, gpu = nullptr;
    void Open() {
        if (PdhOpenQueryW(nullptr, 0, &q) != ERROR_SUCCESS) { q = nullptr; return; }
        // самый загруженный диск (как «Активность» в диспетчере задач), а не среднее по всем
        if (PdhAddEnglishCounterW(q, L"\\PhysicalDisk(*)\\% Idle Time", 0, &disk) != ERROR_SUCCESS) disk = nullptr;
        // видеокарта: движки 3D всех процессов (так считает диспетчер задач); есть с Windows 10 1709
        if (PdhAddEnglishCounterW(q, L"\\GPU Engine(*engtype_3D)\\Utilization Percentage", 0, &gpu) != ERROR_SUCCESS) gpu = nullptr;
        PdhCollectQueryData(q);
    }
    template <class F> void Each(PDH_HCOUNTER c, F fn) {
        DWORD size = 0, count = 0;
        if (PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &size, &count, nullptr) != PDH_MORE_DATA || !size) return;
        std::vector<BYTE> buf(size);
        auto items = (PDH_FMT_COUNTERVALUE_ITEM_W*)buf.data();
        if (PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &size, &count, items) != ERROR_SUCCESS) return;
        for (DWORD i = 0; i < count; i++)
            if (items[i].FmtValue.CStatus == PDH_CSTATUS_VALID_DATA || items[i].FmtValue.CStatus == PDH_CSTATUS_NEW_DATA) fn(items[i].szName, items[i].FmtValue.doubleValue);
    }
    void Sample(MonSample& s) {
        if (!q || PdhCollectQueryData(q) != ERROR_SUCCESS) return;
        if (disk) {
            double minIdle = -1;
            Each(disk, [&](const wchar_t* name, double v) { if (wcscmp(name, L"_Total") && (minIdle < 0 || v < minIdle)) minIdle = v; });
            if (minIdle >= 0) s.disk = (float)(std::max)(0.0, (std::min)(100.0, 100.0 - minIdle));
        }
        if (gpu) {
            std::map<std::wstring, double> engines;   // «luid_…_phys_0_eng_0» → сумма по процессам
            Each(gpu, [&](const wchar_t* name, double v) {
                const wchar_t* p = wcsstr(name, L"luid_");
                engines[p ? p : name] += v;
            });
            double mx = 0;
            for (auto& e : engines) mx = (std::max)(mx, e.second);
            s.gpu = (float)(std::min)(100.0, mx);   // нет ни одного движка в работе — 0 %
        }
    }
};

ULONGLONG g_pi = 0, g_pk = 0, g_pu = 0, g_netIn = 0, g_netOut = 0;

void SampleNet(MonSample& s, double sec) {
    MIB_IF_TABLE2* t = nullptr;
    if (GetIfTable2(&t) != NO_ERROR || !t) return;
    ULONGLONG in = 0, out = 0;
    for (ULONG i = 0; i < t->NumEntries; i++) {
        const MIB_IF_ROW2& r = t->Table[i];
        if (!r.InterfaceAndOperStatusFlags.HardwareInterface || r.InterfaceAndOperStatusFlags.FilterInterface) continue;
        if (r.OperStatus != IfOperStatusUp || r.Type == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        in += r.InOctets; out += r.OutOctets;
    }
    FreeMibTable(t);
    if (g_netIn && sec > 0 && in >= g_netIn && out >= g_netOut) { s.down = (in - g_netIn) / sec; s.up = (out - g_netOut) / sec; }
    g_netIn = in; g_netOut = out;
}

void Worker() {
    Pdh pdh; pdh.Open();
    ULONGLONG last = 0;
    for (;;) {
        ULONGLONG now = GetTickCount64();
        if (now >= g_aliveUntil) { Sleep(200); continue; }
        if (last && now - last < 1000) { Sleep((DWORD)(1000 - (now - last))); continue; }
        double sec = last ? (now - last) / 1000.0 : 0;
        last = now;
        MonSample s;
        FILETIME fi, fk, fu;
        if (GetSystemTimes(&fi, &fk, &fu)) {
            ULONGLONG di = FT(fi) - g_pi, tot = (FT(fk) - g_pk) + (FT(fu) - g_pu);
            if (g_pk && tot > 0) s.cpu = (float)(std::max)(0.0, (std::min)(100.0, (double)(tot - di) * 100.0 / (double)tot));
            g_pi = FT(fi); g_pk = FT(fk); g_pu = FT(fu);
        }
        MEMORYSTATUSEX m{ sizeof m };
        if (GlobalMemoryStatusEx(&m)) s.ram = (float)m.dwMemoryLoad;
        pdh.Sample(s);
        SampleNet(s, sec);
        if (now < g_procsUntil) SampleProcesses(sec);
        if (sec > 0) {   // первый замер — только точка отсчёта для разностей
            std::lock_guard<std::mutex> lk(g_mx);
            g_hist.push_back(s);
            g_ver++;   // новые данные — интерфейс пересчитает графики и список программ
            if (g_hist.size() > HIST) g_hist.erase(g_hist.begin(), g_hist.begin() + (g_hist.size() - HIST));
        }
        // окно и так перерисовывается раз в секунду (таймер) — отдельное сообщение не нужно
    }
}
}

bool IsProtectedProcess(const std::wstring& exe) {
    static const wchar_t* sys[] = {
        L"system", L"registry", L"secure system", L"memory compression", L"smss.exe", L"csrss.exe", L"wininit.exe", L"winlogon.exe",
        L"services.exe", L"lsass.exe", L"lsaiso.exe", L"svchost.exe", L"dwm.exe", L"fontdrvhost.exe", L"sihost.exe", L"ctfmon.exe",
        L"explorer.exe", L"audiodg.exe", L"spoolsv.exe", L"msmpeng.exe", L"nissrv.exe", L"securityhealthservice.exe", L"wudfhost.exe",
        L"conhost.exe", L"runtimebroker.exe", L"taskhostw.exe", L"startmenuexperiencehost.exe", L"shellexperiencehost.exe",
        L"searchhost.exe", L"textinputhost.exe", L"lockapp.exe", L"logonui.exe", L"userinit.exe", L"dllhost.exe", L"wmiprvse.exe",
    };
    std::wstring l = Lower(exe);
    for (auto s : sys) if (l == s) return true;
    return false;
}

void MonitorKeepAlive(bool processes) {
    ULONGLONG until = GetTickCount64() + 2500;
    g_aliveUntil = until;
    if (processes) g_procsUntil = until;
    if (!g_started.exchange(true)) std::thread(Worker).detach();
}

std::vector<MonSample> MonitorHistory() { std::lock_guard<std::mutex> lk(g_mx); return g_hist; }
int MonitorVersion() { return g_ver; }
std::vector<ProcGroup> MonitorProcesses() { std::lock_guard<std::mutex> lk(g_mx); return g_procs; }

int KillProcessGroup(const ProcGroup& g, std::wstring& err) {
    if (g.protect) { err = L"системный процесс"; return 0; }
    int killed = 0; DWORD lastErr = 0;
    for (DWORD pid : g.pids) {
        if (pid == GetCurrentProcessId()) continue;
        HANDLE h = OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (h) {   // пока было открыто подтверждение, Windows могла отдать этот номер другой программе
            wchar_t buf[1024]; DWORD n = 1024;
            if (QueryFullProcessImageNameW(h, 0, buf, &n)) {
                std::wstring p(buf, n);
                if (!IEq(p.substr(p.find_last_of(L'\\') + 1), g.exe)) { CloseHandle(h); continue; }
            }
        }
        if (h && TerminateProcess(h, 1)) killed++;
        else lastErr = GetLastError();
        if (h) CloseHandle(h);
    }
    if (!killed) err = !lastErr ? L"программа уже закрыта" : lastErr == ERROR_ACCESS_DENIED ? L"нет доступа" : Fmt(L"ошибка %lu", lastErr);
    return killed;
}
