// Дополнительные инструменты: память, таймер, DNS, отчёты, бэкапы, питание
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include "app.h"
#include <winternl.h>
#include <tlhelp32.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <iphlpapi.h>
#include <icmpapi.h>
#include <ws2tcpip.h>
#include <wlanapi.h>
#include <thread>
#include <atomic>
#include <mutex>
#include <fstream>
#include <algorithm>

#include <winhttp.h>
#pragma comment(lib, "wlanapi.lib")
#pragma comment(lib, "winhttp.lib")

// ------------------------------------------------------------ общие помощники
std::wstring DesktopPath() {
    PWSTR p = nullptr; std::wstring r;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &p))) r = p;
    if (p) CoTaskMemFree(p);
    if (r.empty()) r = ExpandEnv(L"%USERPROFILE%\\Desktop");
    return r;
}
static bool WriteUtf8File(const std::wstring& path, const std::wstring& text) {
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    f << "\xEF\xBB\xBF" << ToUtf8(text);
    return (bool)f;
}
static bool EnablePrivilege(const wchar_t* name) {
    HANDLE tok;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) return false;
    TOKEN_PRIVILEGES tp{}; tp.PrivilegeCount = 1; tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    bool ok = LookupPrivilegeValueW(nullptr, name, &tp.Privileges[0].Luid) &&
              AdjustTokenPrivileges(tok, FALSE, &tp, sizeof tp, nullptr, nullptr) && GetLastError() == ERROR_SUCCESS;
    CloseHandle(tok);
    return ok;
}

// ------------------------------------------------------------ память (как ISLC: списки памяти ядра)
typedef LONG(NTAPI* NtSetSysInfo_t)(ULONG, PVOID, ULONG);
typedef LONG(NTAPI* NtQuerySysInfo_t)(ULONG, PVOID, ULONG, PULONG);
struct MEMLIST_INFO {
    ULONG_PTR ZeroPageCount, FreePageCount, ModifiedPageCount, ModifiedNoWritePageCount, BadPageCount;
    ULONG_PTR PageCountByPriority[8], RepurposedPagesByPriority[8];
    ULONG_PTR ModifiedPageCountPageFile;
};
static const ULONG SysMemoryListInformation = 80;

bool MemListInfo(uint64_t& freeB, uint64_t& standbyB) {
    static auto q = (NtQuerySysInfo_t)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation");
    if (!q) return false;
    static bool priv = EnablePrivilege(SE_PROF_SINGLE_PROCESS_NAME); (void)priv;
    MEMLIST_INFO mi{}; ULONG len = 0;
    if (q(SysMemoryListInformation, &mi, sizeof mi, &len) < 0) return false;
    SYSTEM_INFO si; GetSystemInfo(&si);
    uint64_t pg = si.dwPageSize;
    freeB = (uint64_t)(mi.ZeroPageCount + mi.FreePageCount) * pg;
    uint64_t sb = 0; for (auto v : mi.PageCountByPriority) sb += v;
    standbyB = sb * pg;
    return true;
}

// lowOnly — только низкоприоритетный кэш (мягкий режим для авто-очистки)
uint64_t PurgeStandbyMemory(bool lowOnly, std::wstring& msg) {
    static auto s = (NtSetSysInfo_t)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtSetSystemInformation");
    if (!s) { msg = L"нет NtSetSystemInformation"; return 0; }
    if (!EnablePrivilege(SE_PROF_SINGLE_PROCESS_NAME)) { msg = L"нужны права администратора"; return 0; }
    uint64_t f0 = 0, sb0 = 0, f1 = 0, sb1 = 0;
    MemListInfo(f0, sb0);
    int cmd = 3;   // MemoryFlushModifiedList
    s(SysMemoryListInformation, &cmd, sizeof cmd);
    cmd = lowOnly ? 5 : 4;   // MemoryPurgeLowPriorityStandbyList / MemoryPurgeStandbyList
    LONG st = s(SysMemoryListInformation, &cmd, sizeof cmd);
    if (st < 0) { msg = Fmt(L"ошибка 0x%08X", (unsigned)st); return 0; }
    MemListInfo(f1, sb1);
    msg.clear();
    return f1 > f0 ? f1 - f0 : 0;
}

static std::atomic<bool> g_autoRam{ false };
static std::atomic<int> g_autoRamRuns{ 0 }, g_autoRamGen{ 0 };
bool AutoRamEnabled() { return g_autoRam; }
int  AutoRamRuns() { return g_autoRamRuns; }
void SetAutoRam(bool on) {
    bool was = g_autoRam.exchange(on);
    if (on && !was) {
        int gen = ++g_autoRamGen;   // старый поток завершится, даже если выключить и сразу включить
        std::thread([gen] {
            auto alive = [gen] { return g_autoRam && gen == g_autoRamGen; };
            while (alive()) {
                for (int i = 0; i < 30 && alive(); i++) Sleep(1000);
                if (!alive()) break;
                uint64_t fr = 0, sb = 0;
                MEMORYSTATUSEX ms{ sizeof ms }; GlobalMemoryStatusEx(&ms);
                // свободной (не кэшированной) памяти меньше 1 ГБ, а кэш большой — чистим
                if (MemListInfo(fr, sb) && fr < (1ull << 30) && sb > (1ull << 30)) {
                    std::wstring m; uint64_t got = PurgeStandbyMemory(false, m);
                    if (got) { g_autoRamRuns++; Log(L"🧠 Авто-очистка ОЗУ: освобождено " + FormatSize(got)); }
                }
            }
        }).detach();
    }
}

// ------------------------------------------------------------ режим матча
// Пока запущена игра, браузеры, лаунчеры и синхронизация получают приоритет «ниже среднего». Процесс игры не трогаем.
// Discord, OBS, Teams и музыка сюда не входят — иначе заикался бы звук или запись.
static const wchar_t* MATCH_BG[] = {
    L"chrome.exe", L"msedge.exe", L"firefox.exe", L"opera.exe", L"brave.exe", L"browser.exe", L"vivaldi.exe",
    L"steamwebhelper.exe", L"EpicGamesLauncher.exe", L"EpicWebHelper.exe", L"Battle.net.exe", L"EADesktop.exe", L"EABackgroundService.exe", L"upc.exe", L"UbisoftConnect.exe", L"GalaxyClient.exe",
    L"wallpaper32.exe", L"wallpaper64.exe", L"OneDrive.exe", L"GoogleDriveFS.exe", L"Dropbox.exe", L"qbittorrent.exe", L"uTorrent.exe", L"CCXProcess.exe", L"Creative Cloud.exe",
};
struct Lowered { DWORD pid; uint64_t born; };
static std::mutex g_matchMx;
static std::vector<std::pair<std::wstring, std::wstring>> g_matchGames;   // exe, название
static std::vector<Lowered> g_lowered;
static std::wstring g_matchGame;
static std::atomic<bool> g_match{ false };
static std::atomic<int> g_matchGen{ 0 };

static uint64_t ProcBorn(HANDLE h) {
    FILETIME c, e, k, u; if (!GetProcessTimes(h, &c, &e, &k, &u)) return 0;
    return ((uint64_t)c.dwHighDateTime << 32) | c.dwLowDateTime;
}
static bool LowerProc(DWORD pid) {   // только с обычного приоритета; вызывать под g_matchMx
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_SET_INFORMATION, FALSE, pid);
    if (!h) return false;
    bool ok = false; uint64_t born = ProcBorn(h);
    if (born && GetPriorityClass(h) == NORMAL_PRIORITY_CLASS && SetPriorityClass(h, BELOW_NORMAL_PRIORITY_CLASS)) {
        bool known = false; for (auto& l : g_lowered) if (l.pid == pid && l.born == born) known = true;
        if (!known) g_lowered.push_back({ pid, born });
        ok = true;
    }
    CloseHandle(h);
    return ok;
}
static int RestoreLowered() {        // вызывать под g_matchMx
    int n = 0;
    for (auto& l : g_lowered) {
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_SET_INFORMATION, FALSE, l.pid);
        if (!h) continue;
        // тот же процесс (номер мог достаться другому) и приоритет никто больше не менял
        if (ProcBorn(h) == l.born && GetPriorityClass(h) == BELOW_NORMAL_PRIORITY_CLASS && SetPriorityClass(h, NORMAL_PRIORITY_CLASS)) n++;
        CloseHandle(h);
    }
    g_lowered.clear(); g_matchGame.clear();
    return n;
}
bool MatchModeOn() { return g_match; }
std::wstring MatchGame() { std::lock_guard<std::mutex> lk(g_matchMx); return g_matchGame; }
int MatchLowered() { std::lock_guard<std::mutex> lk(g_matchMx); return (int)g_lowered.size(); }
int MatchSelfTest(DWORD pid, bool restore) { std::lock_guard<std::mutex> lk(g_matchMx); return restore ? RestoreLowered() : LowerProc(pid); }
void SetMatchGames(const std::vector<GameInfo>& games) {
    std::lock_guard<std::mutex> lk(g_matchMx);
    g_matchGames.clear();
    for (auto& g : games) if (!g.exe.empty()) g_matchGames.push_back({ g.exe.substr(g.exe.find_last_of(L'\\') + 1), g.name });
}
static bool MatchSnapshot(std::wstring& game, std::vector<DWORD>& bg) {   // вызывать под g_matchMx
    HANDLE sn = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (sn == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe{ sizeof pe };
    if (Process32FirstW(sn, &pe)) do {
        if (game.empty()) for (auto& g : g_matchGames) if (!_wcsicmp(pe.szExeFile, g.first.c_str())) { game = g.second; break; }
        for (auto b : MATCH_BG) if (!_wcsicmp(pe.szExeFile, b)) { bg.push_back(pe.th32ProcessID); break; }
    } while (Process32NextW(sn, &pe));
    CloseHandle(sn);
    return true;
}
std::wstring MatchDetect(int& background) {
    std::lock_guard<std::mutex> lk(g_matchMx);
    std::vector<DWORD> bg; std::wstring game; MatchSnapshot(game, bg); background = (int)bg.size();
    return game;
}
static void MatchTick() {            // вызывать под g_matchMx
    std::vector<DWORD> bg; std::wstring game;
    if (!MatchSnapshot(game, bg)) return;
    if (game.empty()) {
        if (!g_matchGame.empty()) { std::wstring was = g_matchGame; int n = RestoreLowered(); Log(Fmt(L"🎮 Режим матча: %s закрыта, приоритет возвращён процессам: %d", was.c_str(), n)); }
        return;
    }
    int n = 0; for (DWORD pid : bg) if (LowerProc(pid)) n++;
    if (g_matchGame != game) { g_matchGame = game; Log(Fmt(L"🎮 Режим матча: запущена %s, понижен приоритет фоновых процессов: %d", game.c_str(), n)); }
}
void SetMatchMode(bool on) {
    bool was = g_match.exchange(on);
    if (!on) { ++g_matchGen; std::lock_guard<std::mutex> lk(g_matchMx); RestoreLowered(); return; }
    if (was) return;
    int gen = ++g_matchGen;
    std::thread([gen] {
        while (gen == g_matchGen) {
            { std::lock_guard<std::mutex> lk(g_matchMx); if (gen == g_matchGen) MatchTick(); }
            for (int i = 0; i < 20 && gen == g_matchGen; i++) Sleep(250);
        }
    }).detach();
}

// ------------------------------------------------------------ разрешение системного таймера
typedef LONG(NTAPI* NtSetTimerRes_t)(ULONG, BOOLEAN, PULONG);
typedef LONG(NTAPI* NtQueryTimerRes_t)(PULONG, PULONG, PULONG);
static bool g_timerHeld = false;
bool TimerResHeld() { return g_timerHeld; }
float TimerResCurrentMs() {
    static auto q = (NtQueryTimerRes_t)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryTimerResolution");
    ULONG mn = 0, mx = 0, cur = 0;
    if (!q || q(&mn, &mx, &cur) < 0) return -1;
    return cur / 10000.f;
}
bool SetTimerResHold(bool on) {
    static auto s = (NtSetTimerRes_t)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtSetTimerResolution");
    static auto q = (NtQueryTimerRes_t)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryTimerResolution");
    if (!s || !q) return false;
    ULONG mn = 0, mx = 0, cur = 0; q(&mn, &mx, &cur);
    ULONG want = std::max<ULONG>(mx, 5000);   // 0.5 мс или максимум, который даёт железо
    if (on == g_timerHeld) return true;
    LONG st = s(want, on ? TRUE : FALSE, &cur);
    if (st < 0) return false;
    g_timerHeld = on;
    // процесс должен быть не «фоновым», иначе Windows 11 игнорирует запрос
    if (on) {
        PROCESS_POWER_THROTTLING_STATE pt{ PROCESS_POWER_THROTTLING_CURRENT_VERSION, PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION, 0 };
        SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &pt, sizeof pt);
    }
    return true;
}

// ------------------------------------------------------------ фоновые программы
struct BgApp { const wchar_t* exe; const wchar_t* name; };
static const BgApp BG_APPS[] = {
    { L"OneDrive.exe", L"OneDrive" }, { L"Teams.exe", L"Teams" }, { L"ms-teams.exe", L"Teams" }, { L"Skype.exe", L"Skype" },
    { L"PhoneExperienceHost.exe", L"Связь с телефоном" }, { L"Widgets.exe", L"Виджеты" }, { L"WidgetService.exe", L"Виджеты" },
    { L"Cortana.exe", L"Cortana" }, { L"YourPhone.exe", L"Ваш телефон" }, { L"GameBar.exe", L"Xbox Game Bar" },
    { L"XboxPcAppFT.exe", L"Xbox" }, { L"AdobeARM.exe", L"Adobe Updater" }, { L"AdobeCollabSync.exe", L"Adobe Sync" },
    { L"CCXProcess.exe", L"Adobe CC" }, { L"Creative Cloud.exe", L"Adobe CC" }, { L"GoogleDriveFS.exe", L"Google Drive" },
    { L"Dropbox.exe", L"Dropbox" }, { L"iCloudServices.exe", L"iCloud" }, { L"jusched.exe", L"Java Update" },
    { L"CCleaner64.exe", L"CCleaner" }, { L"CCleanerBrowser.exe", L"CCleaner Browser" }, { L"MicrosoftEdgeUpdate.exe", L"Edge Update" },
    { L"GoogleUpdate.exe", L"Google Update" }, { L"Copilot.exe", L"Copilot" }, { L"msedge.exe", L"Microsoft Edge" },
};
static std::vector<std::pair<DWORD, std::wstring>> FindBg() {
    std::vector<std::pair<DWORD, std::wstring>> r;
    HANDLE sn = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (sn == INVALID_HANDLE_VALUE) return r;
    PROCESSENTRY32W pe{ sizeof pe };
    if (Process32FirstW(sn, &pe)) do {
        for (auto& b : BG_APPS) if (!_wcsicmp(pe.szExeFile, b.exe)) { r.push_back({ pe.th32ProcessID, b.name }); break; }
    } while (Process32NextW(sn, &pe));
    CloseHandle(sn);
    return r;
}
std::vector<std::wstring> RunningBackgroundApps() {
    std::vector<std::wstring> names;
    for (auto& p : FindBg()) if (std::find(names.begin(), names.end(), p.second) == names.end()) names.push_back(p.second);
    return names;
}
int KillBackgroundApps() {
    int n = 0;
    for (auto& p : FindBg()) {
        HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, p.first);
        if (h) { if (TerminateProcess(h, 0)) n++; CloseHandle(h); }
    }
    return n;
}

// ------------------------------------------------------------ видеодрайвер / звук
void RestartGpuDriver() {
    // Win + Ctrl + Shift + B — штатный перезапуск графического стека Windows
    INPUT in[8]{};
    WORD keys[4] = { VK_LWIN, VK_CONTROL, VK_SHIFT, 'B' };
    for (int i = 0; i < 4; i++) { in[i].type = INPUT_KEYBOARD; in[i].ki.wVk = keys[i]; }
    for (int i = 0; i < 4; i++) { in[4 + i].type = INPUT_KEYBOARD; in[4 + i].ki.wVk = keys[3 - i]; in[4 + i].ki.dwFlags = KEYEVENTF_KEYUP; }
    SendInput(8, in, sizeof(INPUT));
}
bool RestartAudio() {
    DWORD c = RunHidden(L"cmd.exe /c net stop AudioEndpointBuilder /y & net start AudioEndpointBuilder & net start Audiosrv", nullptr, 60000);
    return c == 0;
}

// ------------------------------------------------------------ DNS
static const wchar_t* DNS_SERVERS[] = {
    L"", L"'1.1.1.1','1.0.0.1','2606:4700:4700::1111','2606:4700:4700::1001'",
    L"'8.8.8.8','8.8.4.4','2001:4860:4860::8888','2001:4860:4860::8844'",
    L"'9.9.9.9','149.112.112.112','2620:fe::fe','2620:fe::9'",
    L"'94.140.14.14','94.140.15.15','2a10:50c0::ad1:ff','2a10:50c0::ad2:ff'",
};
static const wchar_t* DNS_PRIMARY[] = { L"", L"1.1.1.1", L"8.8.8.8", L"9.9.9.9", L"94.140.14.14" };
const wchar_t* DnsPresetName(int i) {
    static const wchar_t* n[] = { L"Авто (провайдер)", L"Cloudflare", L"Google", L"Quad9", L"AdGuard (без рекламы)" };
    return i >= 0 && i < 5 ? n[i] : L"";
}
int DnsPresetCount() { return 5; }
bool SetDnsPreset(int i, std::wstring& err) {
    if (i < 0 || i >= 5) return false;
    std::wstring ps = L"powershell.exe -NoProfile -ExecutionPolicy Bypass -Command \"Get-NetAdapter -Physical | Where-Object Status -eq 'Up' | ";
    ps += i == 0 ? L"Set-DnsClientServerAddress -ResetServerAddresses\"" : std::wstring(L"Set-DnsClientServerAddress -ServerAddresses (") + DNS_SERVERS[i] + L")\"";
    std::wstring out;
    DWORD c = RunHidden(ps, &out, 60000);
    RunHidden(L"ipconfig.exe /flushdns");
    if (c != 0) { err = out.empty() ? Fmt(L"код %u", c) : out.substr(0, 200); return false; }
    return true;
}
std::wstring CurrentDns() {
    ULONG len = 15000; std::vector<BYTE> buf(len);
    auto aa = (IP_ADAPTER_ADDRESSES*)buf.data();
    ULONG fl = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_INCLUDE_GATEWAYS;
    if (GetAdaptersAddresses(AF_UNSPEC, fl, nullptr, aa, &len) == ERROR_BUFFER_OVERFLOW) { buf.resize(len); aa = (IP_ADAPTER_ADDRESSES*)buf.data(); }
    if (GetAdaptersAddresses(AF_UNSPEC, fl, nullptr, aa, &len) != NO_ERROR) return L"";
    std::wstring r;
    for (auto a = aa; a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK || !a->FirstGatewayAddress) continue;
        for (auto d = a->FirstDnsServerAddress; d; d = d->Next) {
            if (d->Address.lpSockaddr->sa_family != AF_INET) continue;
            wchar_t s[64]{};
            InetNtopW(AF_INET, &((sockaddr_in*)d->Address.lpSockaddr)->sin_addr, s, 64);
            if (r.find(s) == std::wstring::npos) { if (!r.empty()) r += L", "; r += s; }
        }
    }
    return r;
}
int DnsPresetMatch(const std::wstring& cur) {
    for (int i = 1; i < 5; i++) if (cur.find(DNS_PRIMARY[i]) == 0) return i;
    return 0;
}
std::vector<int> DnsLatency() {
    std::vector<int> r(5, -1);
    HANDLE ic = IcmpCreateFile();
    if (ic == INVALID_HANDLE_VALUE) return r;
    char data[32] = "FullOptimizer"; BYTE reply[sizeof(ICMP_ECHO_REPLY) + 64];
    for (int i = 1; i < 5; i++) {
        IN_ADDR a; InetPtonW(AF_INET, DNS_PRIMARY[i], &a);
        int best = -1;
        for (int k = 0; k < 4; k++) {
            if (IcmpSendEcho(ic, a.S_un.S_addr, data, sizeof data, nullptr, reply, sizeof reply, 1000)) {
                auto e = (ICMP_ECHO_REPLY*)reply;
                if (e->Status == IP_SUCCESS && (best < 0 || (int)e->RoundTripTime < best)) best = (int)e->RoundTripTime;
            }
        }
        r[i] = best;
    }
    IcmpCloseHandle(ic);
    return r;
}

// ------------------------------------------------------------ Wi-Fi пароли (WLAN API)
static std::wstring XmlTag(const std::wstring& x, const wchar_t* tag) {
    std::wstring o = std::wstring(L"<") + tag + L">", c = std::wstring(L"</") + tag + L">";
    size_t a = x.find(o); if (a == std::wstring::npos) return L"";
    a += o.size(); size_t b = x.find(c, a); if (b == std::wstring::npos) return L"";
    return x.substr(a, b - a);
}
std::wstring ExportWifiPasswords(int& count) {
    count = 0;
    HANDLE h = nullptr; DWORD ver = 0;
    if (WlanOpenHandle(2, nullptr, &ver, &h) != ERROR_SUCCESS) return L"";
    std::wstring txt = L"Сохранённые сети Wi-Fi и пароли (FullOptimizer)\r\n================================================\r\n\r\n";
    std::vector<std::wstring> seen;
    PWLAN_INTERFACE_INFO_LIST il = nullptr;
    if (WlanEnumInterfaces(h, nullptr, &il) == ERROR_SUCCESS) {
        for (DWORD i = 0; i < il->dwNumberOfItems; i++) {
            PWLAN_PROFILE_INFO_LIST pl = nullptr;
            GUID g = il->InterfaceInfo[i].InterfaceGuid;
            if (WlanGetProfileList(h, &g, nullptr, &pl) != ERROR_SUCCESS) continue;
            for (DWORD j = 0; j < pl->dwNumberOfItems; j++) {
                std::wstring name = pl->ProfileInfo[j].strProfileName;
                if (std::find(seen.begin(), seen.end(), name) != seen.end()) continue;
                seen.push_back(name);
                LPWSTR xml = nullptr; DWORD flags = WLAN_PROFILE_GET_PLAINTEXT_KEY, acc = 0;
                std::wstring key;
                if (WlanGetProfile(h, &g, name.c_str(), nullptr, &xml, &flags, &acc) == ERROR_SUCCESS && xml) {
                    key = XmlTag(xml, L"keyMaterial"); WlanFreeMemory(xml);
                }
                txt += L"Сеть:   " + name + L"\r\nПароль: " + (key.empty() ? L"(открытая сеть или нет доступа)" : key) + L"\r\n\r\n";
                count++;
            }
            WlanFreeMemory(pl);
        }
        WlanFreeMemory(il);
    }
    WlanCloseHandle(h, nullptr);
    if (!count) return L"";
    std::wstring path = ExpandEnv(L"%TEMP%\\FullOptimizer-WiFi.txt");
    return WriteUtf8File(path, txt) ? path : L"";
}

// ------------------------------------------------------------ отчёты
static void AddUninstall(HKEY root, const wchar_t* path, REGSAM extra, std::vector<std::wstring>& out) {
    HKEY k;
    if (RegOpenKeyExW(root, path, 0, KEY_READ | extra, &k) != ERROR_SUCCESS) return;
    wchar_t sub[256];
    for (DWORD i = 0;; i++) {
        DWORD n = 256;
        if (RegEnumKeyExW(k, i, sub, &n, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        HKEY s;
        if (RegOpenKeyExW(k, sub, 0, KEY_READ | extra, &s) != ERROR_SUCCESS) continue;
        auto get = [&](const wchar_t* v) { wchar_t b[512]{}; DWORD sz = sizeof b, t = 0; if (RegQueryValueExW(s, v, nullptr, &t, (BYTE*)b, &sz) == ERROR_SUCCESS && t == REG_SZ) return std::wstring(b); return std::wstring(); };
        DWORD sys = 0, sz = 4;
        RegQueryValueExW(s, L"SystemComponent", nullptr, nullptr, (BYTE*)&sys, &sz);
        std::wstring dn = get(L"DisplayName");
        if (!dn.empty() && !sys && get(L"ParentKeyName").empty()) {
            std::wstring line = dn;
            std::wstring v = get(L"DisplayVersion"), p = get(L"Publisher");
            if (!v.empty()) line += L"  —  " + v;
            if (!p.empty()) line += L"  (" + p + L")";
            if (std::find(out.begin(), out.end(), line) == out.end()) out.push_back(line);
        }
        RegCloseKey(s);
    }
    RegCloseKey(k);
}
std::wstring ExportInstalledApps(int& count) {
    std::vector<std::wstring> v;
    const wchar_t* U = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall";
    AddUninstall(HKEY_LOCAL_MACHINE, U, KEY_WOW64_64KEY, v);
    AddUninstall(HKEY_LOCAL_MACHINE, U, KEY_WOW64_32KEY, v);
    AddUninstall(HKEY_CURRENT_USER, U, 0, v);
    std::sort(v.begin(), v.end(), [](const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) < 0; });
    count = (int)v.size();
    std::wstring t = Fmt(L"Установленные программы — %d шт. (FullOptimizer %s)\r\n\r\n", count, APP_VERSION);
    for (auto& s : v) t += s + L"\r\n";
    std::wstring path = DesktopPath() + L"\\Установленные программы.txt";
    return WriteUtf8File(path, t) ? path : L"";
}
std::wstring ExportSystemReport() {
    SysInfo& s = Sys();
    std::wstring t = Fmt(L"Отчёт о системе — %s %s\r\n================================\r\n\r\n", APP_NAME, APP_VERSION);
    t += L"Процессор:   " + s.cpu + Fmt(L" (%d ядер / %d потоков)\r\n", s.cores, s.threads);
    t += L"Видеокарта:  " + s.gpu + L" — " + FormatSize(s.vram) + L"\r\n";
    t += L"Память:      " + FormatSize(s.ramTotal) + L" " + s.ramType + (s.ramSpeed ? Fmt(L" %d МГц", s.ramSpeed) : L"") + Fmt(L", модулей: %d\r\n", s.ramModules);
    t += L"Система:     " + s.os + L" (сборка " + s.build + L")\r\n";
    t += L"Монитор:     " + s.monitor + Fmt(L" %dx%d, %d Гц (макс. %d Гц)\r\n", s.monW, s.monH, s.monHz, s.monMaxHz);
    t += L"Диск C:      свободно " + FormatSize(s.diskFree) + L" из " + FormatSize(s.diskTotal) + L"\r\n";
    t += L"Питание:     " + s.plan + (s.laptop ? L" (ноутбук)" : L" (ПК)") + L"\r\n";
    t += L"Работает:    " + UptimeStr() + L"\r\n";
    t += L"DNS:         " + CurrentDns() + L"\r\n\r\n";
    int ap = 0; std::wstring list;
    for (auto& tw : Tweaks()) if (tw.applied) { ap++; list += L"  ✔ " + tw.title + L"\r\n"; }
    t += Fmt(L"Применено твиков: %d из %d\r\n", ap, (int)Tweaks().size()) + list + L"\r\n";
    auto games = DetectGames();
    t += Fmt(L"Найдено игр: %d\r\n", (int)games.size());
    for (auto& g : games) t += L"  • " + g.name + L" [" + g.source + L"] " + g.dir + L"\r\n";
    t += L"\r\nСоветы:\r\n";
    for (auto& tip : s.tips) t += std::wstring(tip.level == 2 ? L"  ! " : tip.level == 1 ? L"  • " : L"  ✔ ") + tip.text + L"\r\n";
    std::wstring dq;
    RunHidden(L"driverquery.exe /fo list /si", &dq, 60000);
    if (!dq.empty()) t += L"\r\nПодписанные драйверы:\r\n" + dq;
    std::wstring path = DesktopPath() + L"\\FullOptimizer-отчёт о системе.txt";
    return WriteUtf8File(path, t) ? path : L"";
}

// ------------------------------------------------------------ ярлыки
bool CreateGodMode() {
    std::wstring p = DesktopPath() + L"\\Все настройки.{ED7BA470-8E54-465E-825C-99712043E01C}";
    return CreateDirectoryW(p.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS;
}
bool CreateDesktopShortcut() {
    wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
    IShellLinkW* sl = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&sl)))) return false;
    sl->SetPath(exe); sl->SetWorkingDirectory(ExeDir().c_str()); sl->SetDescription(L"FullOptimizer — оптимизация ПК");
    sl->SetIconLocation(exe, 0);
    IPersistFile* pf = nullptr; bool ok = false;
    if (SUCCEEDED(sl->QueryInterface(IID_PPV_ARGS(&pf)))) {
        ok = SUCCEEDED(pf->Save((DesktopPath() + L"\\FullOptimizer.lnk").c_str(), TRUE));
        pf->Release();
    }
    sl->Release();
    return ok;
}

// ------------------------------------------------------------ кэш значков
void RebuildIconCache() {
    RunHidden(L"ie4uinit.exe -show", nullptr, 15000);
    RunHidden(L"taskkill.exe /f /im explorer.exe");
    Sleep(1200);
    std::wstring base = ExpandEnv(L"%LOCALAPPDATA%");
    DeleteFileW((base + L"\\IconCache.db").c_str());
    WIN32_FIND_DATAW fd; std::wstring dir = base + L"\\Microsoft\\Windows\\Explorer\\";
    HANDLE f = FindFirstFileW((dir + L"iconcache_*.db").c_str(), &fd);
    if (f != INVALID_HANDLE_VALUE) { do DeleteFileW((dir + fd.cFileName).c_str()); while (FindNextFileW(f, &fd)); FindClose(f); }
    Sleep(800);
    if (!ProcessRunning(L"explorer.exe")) RunHidden(L"runas.exe /trustlevel:0x20000 explorer.exe", nullptr, 5000);
}

// ------------------------------------------------------------ таймер выключения
static ULONGLONG g_shutAt = 0;
static int g_shutKind = 0;
bool ScheduleShutdown(int minutes, bool reboot) {
    RunHidden(L"shutdown.exe /a");
    if (minutes <= 0) { g_shutAt = 0; return true; }
    DWORD c = RunHidden(Fmt(L"shutdown.exe %s /t %d /c \"FullOptimizer: таймер\"", reboot ? L"/r" : L"/s", minutes * 60));
    if (c != 0) return false;
    g_shutAt = GetTickCount64() + (ULONGLONG)minutes * 60000; g_shutKind = reboot;
    return true;
}
int ShutdownSecondsLeft(bool* reboot) {
    if (!g_shutAt) return -1;
    ULONGLONG now = GetTickCount64();
    if (now >= g_shutAt) { g_shutAt = 0; return -1; }
    if (reboot) *reboot = g_shutKind != 0;
    return (int)((g_shutAt - now) / 1000);
}

// ------------------------------------------------------------ сброс настроек ввода к стандартным Windows
int ResetInputDefaults() {
    int n = 0;
    auto sz = [&](HKEY r, const wchar_t* p, const wchar_t* v, const wchar_t* d) { if (RegWriteSz(r, p, v, d)) n++; };
    auto dw = [&](HKEY r, const wchar_t* p, const wchar_t* v, DWORD d) { if (RegWriteDword(r, p, v, d)) n++; };
    sz(HKEY_CURRENT_USER, L"Control Panel\\Keyboard", L"KeyboardDelay", L"1");
    sz(HKEY_CURRENT_USER, L"Control Panel\\Keyboard", L"KeyboardSpeed", L"31");
    dw(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\kbdclass\\Parameters", L"KeyboardDataQueueSize", 100);
    dw(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\mouclass\\Parameters", L"MouseDataQueueSize", 100);
    const wchar_t* A = L"Control Panel\\Accessibility\\Keyboard Response";
    sz(HKEY_CURRENT_USER, L"Control Panel\\Accessibility\\StickyKeys", L"Flags", L"506");
    sz(HKEY_CURRENT_USER, L"Control Panel\\Accessibility\\ToggleKeys", L"Flags", L"58");
    sz(HKEY_CURRENT_USER, A, L"Flags", L"122");
    sz(HKEY_CURRENT_USER, A, L"DelayBeforeAcceptance", L"1000");
    sz(HKEY_CURRENT_USER, A, L"AutoRepeatDelay", L"1000");
    sz(HKEY_CURRENT_USER, A, L"AutoRepeatRate", L"500");
    sz(HKEY_CURRENT_USER, A, L"BounceTime", L"0");
    sz(HKEY_CURRENT_USER, L"Keyboard Layout\\Toggle", L"Hotkey", L"1");
    sz(HKEY_CURRENT_USER, L"Keyboard Layout\\Toggle", L"Language Hotkey", L"1");
    sz(HKEY_CURRENT_USER, L"Keyboard Layout\\Toggle", L"Layout Hotkey", L"2");
    if (RegDeleteTreeW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Image File Execution Options\\csrss.exe\\PerfOptions") == ERROR_SUCCESS) n++;
    // версия 2.5 из-за ошибки в путях писала в эти лишние ключи вместо настоящих — убираем их
    for (auto junk : { L"Control PanelKeyboard", L"Control PanelAccessibilityStickyKeys", L"Control PanelAccessibilityToggleKeys", L"Control PanelAccessibilityKeyboard Response", L"Keyboard LayoutToggle" })
        RegDeleteTreeW(HKEY_CURRENT_USER, junk);
    // применить повтор клавиш и фильтрацию сразу, без перезахода
    SystemParametersInfoW(SPI_SETKEYBOARDDELAY, 1, nullptr, SPIF_SENDCHANGE);
    SystemParametersInfoW(SPI_SETKEYBOARDSPEED, 31, nullptr, SPIF_SENDCHANGE);
    FILTERKEYS fk{ sizeof fk }; SystemParametersInfoW(SPI_GETFILTERKEYS, sizeof fk, &fk, 0);
    fk.dwFlags &= ~FKF_FILTERKEYSON; SystemParametersInfoW(SPI_SETFILTERKEYS, sizeof fk, &fk, SPIF_SENDCHANGE);
    STICKYKEYS sk{ sizeof sk }; SystemParametersInfoW(SPI_GETSTICKYKEYS, sizeof sk, &sk, 0);
    sk.dwFlags &= ~SKF_STICKYKEYSON; SystemParametersInfoW(SPI_SETSTICKYKEYS, sizeof sk, &sk, SPIF_SENDCHANGE);
    Log(L"⌨ Сброс ввода: повтор клавиш, буферы ввода, залипание/фильтрация, Alt+Shift, csrss");
    return n;
}

// ------------------------------------------------------------ подключение к интернету
std::vector<NetConn> ActiveConnections() {
    std::vector<NetConn> r;
    ULONG len = 15000; std::vector<BYTE> buf(len);
    auto aa = (IP_ADAPTER_ADDRESSES*)buf.data();
    ULONG fl = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_INCLUDE_GATEWAYS;
    if (GetAdaptersAddresses(AF_UNSPEC, fl, nullptr, aa, &len) == ERROR_BUFFER_OVERFLOW) { buf.resize(len); aa = (IP_ADAPTER_ADDRESSES*)buf.data(); }
    if (GetAdaptersAddresses(AF_UNSPEC, fl, nullptr, aa, &len) != NO_ERROR) return r;
    for (auto a = aa; a; a = a->Next) {
        // только адаптеры с выходом в сеть (есть шлюз); VPN и виртуальные помечаем отдельно
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK || !a->FirstGatewayAddress) continue;
        NetConn c;
        c.name = a->Description ? a->Description : L"";
        c.alias = a->FriendlyName ? a->FriendlyName : L"";
        c.wifi = a->IfType == IF_TYPE_IEEE80211;
        c.ethernet = a->IfType == IF_TYPE_ETHERNET_CSMACD;
        std::wstring low = c.name; for (auto& ch : low) ch = towlower(ch);
        for (auto w : { L"virtual", L"vpn", L"tap-", L"wireguard", L"hyper-v", L"vmware", L"virtualbox", L"tunnel", L"zerotier", L"radmin", L"hamachi", L"wintun", L"openvpn" })
            if (low.find(w) != std::wstring::npos) c.virt = true;
        c.speed = (std::max)(a->TransmitLinkSpeed, a->ReceiveLinkSpeed);
        if (c.speed == (ULONG64)-1) c.speed = 0;
        r.push_back(c);
    }
    // сначала настоящие адаптеры
    std::stable_sort(r.begin(), r.end(), [](const NetConn& a, const NetConn& b) { return a.virt < b.virt; });
    return r;
}

// пинг и разброс (джиттер) до узла
static void PingStats(const wchar_t* ip, int count, int& avg, int& jitter, int& loss) {
    avg = jitter = -1; loss = 0;
    HANDLE ic = IcmpCreateFile(); if (ic == INVALID_HANDLE_VALUE) return;
    IN_ADDR a; InetPtonW(AF_INET, ip, &a);
    char data[32] = "FullOptimizer"; BYTE reply[sizeof(ICMP_ECHO_REPLY) + 64];
    std::vector<int> t;
    for (int k = 0; k < count; k++) {
        if (IcmpSendEcho(ic, a.S_un.S_addr, data, sizeof data, nullptr, reply, sizeof reply, 1000) && ((ICMP_ECHO_REPLY*)reply)->Status == IP_SUCCESS)
            t.push_back((int)((ICMP_ECHO_REPLY*)reply)->RoundTripTime);
        else loss++;
        Sleep(60);
    }
    IcmpCloseHandle(ic);
    loss = count ? loss * 100 / count : 0;
    if (t.empty()) return;
    int s = 0; for (int v : t) s += v; avg = s / (int)t.size();
    int j = 0; for (size_t i = 1; i < t.size(); i++) j += abs(t[i] - t[i - 1]);
    jitter = t.size() > 1 ? j / (int)(t.size() - 1) : 0;
}

// Тест скорости: скачиваем до 25 МБ с сервера Cloudflare (не дольше 12 секунд).
// Никаких данных о пользователе не отправляется — обычная загрузка файла.
SpeedResult SpeedTest(std::function<void(double mbps, int pct)> progress) {
    SpeedResult res;
    PingStats(L"1.1.1.1", 12, res.ping, res.jitter, res.loss);
    HINTERNET s = WinHttpOpen(L"FullOptimizer", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) { res.err = L"WinHTTP недоступен"; return res; }
    WinHttpSetTimeouts(s, 5000, 5000, 5000, 8000);
    HINTERNET c = WinHttpConnect(s, L"speed.cloudflare.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
    HINTERNET q = c ? WinHttpOpenRequest(c, L"GET", L"/__down?bytes=25000000", nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : nullptr;
    if (!q || !WinHttpSendRequest(q, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) || !WinHttpReceiveResponse(q, nullptr)) {
        res.err = L"Сервер теста скорости не отвечает — проверьте подключение";
    } else {
        std::vector<char> buf(256 * 1024);
        uint64_t total = 0; ULONGLONG t0 = GetTickCount64(), tStart = 0; uint64_t startBytes = 0;
        for (;;) {
            DWORD n = 0;
            if (!WinHttpReadData(q, buf.data(), (DWORD)buf.size(), &n) || !n) break;
            total += n;
            ULONGLONG now = GetTickCount64();
            if (!tStart && now - t0 > 700) { tStart = now; startBytes = total; }   // первые 0.7 с — разгон соединения, не считаем
            if (tStart && now > tStart) {
                res.mbps = (double)(total - startBytes) * 8.0 / 1e6 / ((now - tStart) / 1000.0);
                if (progress) progress(res.mbps, (int)(std::min<uint64_t>)(100, total * 100 / 25000000));
            }
            if (now - t0 > 12000) break;
        }
        if (!tStart) {   // файл скачался меньше чем за 0.7 с — очень быстрый канал
            double sec = (std::max<ULONGLONG>)(1, GetTickCount64() - t0) / 1000.0;
            res.mbps = total * 8.0 / 1e6 / sec;
        }
        res.mb = total / 1e6;
        if (total < 1000000) { res.err = L"Загрузка прервалась"; res.mbps = 0; }
    }
    if (q) WinHttpCloseHandle(q);
    if (c) WinHttpCloseHandle(c);
    WinHttpCloseHandle(s);
    return res;
}
int FastestDns(const std::vector<int>& lat) {
    int best = -1;
    for (int i = 1; i < (int)lat.size(); i++) if (lat[i] >= 0 && (best < 0 || lat[i] < lat[best])) best = i;
    return best;
}
