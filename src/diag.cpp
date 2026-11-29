#include "app.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <icmpapi.h>
#include <commdlg.h>
#include <shlobj.h>
#include <algorithm>
#include <fstream>
#include <sstream>

// ============================================================ пинг-тест
std::vector<PingResult> PingTest(std::function<void(int)> progress) {
    static const wchar_t* hosts[][2] = {
        { L"Cloudflare DNS", L"1.1.1.1" }, { L"Google DNS", L"8.8.8.8" }, { L"Яндекс DNS", L"77.88.8.8" },
        { L"Google", L"google.com" }, { L"YouTube", L"youtube.com" }, { L"Discord", L"discord.com" },
        { L"Steam", L"store.steampowered.com" }, { L"Epic Games", L"epicgames.com" }, { L"Twitch", L"twitch.tv" },
        { L"Riot Games", L"riotgames.com" },
    };
    WSADATA wsa; WSAStartup(MAKEWORD(2, 2), &wsa);
    HANDLE icmp = IcmpCreateFile();
    std::vector<PingResult> res;
    int idx = 0;
    for (auto& h : hosts) {
        PingResult r; r.name = h[0]; r.host = h[1];
        ADDRINFOW hints{}; hints.ai_family = AF_INET; ADDRINFOW* ai = nullptr;
        if (GetAddrInfoW(h[1], nullptr, &hints, &ai) == 0 && ai) {
            IPAddr addr = ((sockaddr_in*)ai->ai_addr)->sin_addr.S_un.S_addr;
            wchar_t ip[64]; InetNtopW(AF_INET, &((sockaddr_in*)ai->ai_addr)->sin_addr, ip, 64); r.ip = ip;
            FreeAddrInfoW(ai);
            char data[32] = "PCOptimizerPing";
            BYTE reply[sizeof(ICMP_ECHO_REPLY) + 64];
            int ok = 0; ULONG sum = 0;
            for (int i = 0; i < 4; i++) {
                if (IcmpSendEcho(icmp, addr, data, sizeof data, nullptr, reply, sizeof reply, 1000) > 0) {
                    auto er = (PICMP_ECHO_REPLY)reply;
                    if (er->Status == IP_SUCCESS) { ok++; sum += er->RoundTripTime; }
                }
            }
            r.loss = (4 - ok) * 25;
            r.ms = ok ? (int)(sum / ok) : -1;
        }
        res.push_back(r);
        if (progress) progress(++idx);
    }
    if (icmp != INVALID_HANDLE_VALUE) IcmpCloseHandle(icmp);
    WSACleanup();
    return res;
}

// ============================================================ большие файлы
static void ScanBig(const std::wstring& dir, uint64_t minSize, std::vector<BigFile>& out, std::function<void(const std::wstring&)>& progress, int depth) {
    if (depth > 24) return;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW((dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        std::wstring p = dir + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (depth < 3 && progress) progress(p);
            ScanBig(p, minSize, out, progress, depth + 1);
        } else {
            uint64_t s = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            if (s >= minSize) out.push_back({ p, s });
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}
std::vector<BigFile> FindBigFiles(uint64_t minSize, int maxCount, std::function<void(const std::wstring&)> progress) {
    std::vector<BigFile> out;
    ScanBig(ExpandEnv(L"%USERPROFILE%"), minSize, out, progress, 0);
    std::sort(out.begin(), out.end(), [](const BigFile& a, const BigFile& b) { return a.size > b.size; });
    if ((int)out.size() > maxCount) out.resize(maxCount);
    return out;
}

// ============================================================ профиль твиков
static std::wstring DesktopDir() {
    wchar_t* p = nullptr; std::wstring r;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &p))) r = p;
    CoTaskMemFree(p);
    return r;
}
std::wstring ExportTweakProfile() {
    std::wstring path = DesktopDir() + L"\\FullOptimizer-профиль.txt";
    std::wstring out = L"# Профиль FullOptimizer: включённые твики. Импортируйте его на другом ПК (Диагностика → Импорт профиля).\r\n";
    int n = 0;
    for (auto& t : Tweaks()) if (t.available && t.applied && t.cat != CAT_APPS) { out += t.id + L"\r\n"; n++; }
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return L"";
    std::string u = "\xEF\xBB\xBF" + ToUtf8(out);
    f.write(u.data(), u.size());
    return n ? path : L"";
}
std::vector<std::wstring> ReadTweakProfile(const std::wstring& path) {
    std::vector<std::wstring> ids;
    std::ifstream f(path, std::ios::binary);
    if (!f) return ids;
    std::stringstream ss; ss << f.rdbuf();
    std::string s = ss.str();
    if (s.size() >= 3 && (BYTE)s[0] == 0xEF && (BYTE)s[1] == 0xBB && (BYTE)s[2] == 0xBF) s = s.substr(3);
    std::wstring w = FromUtf8(s);
    size_t p = 0;
    while (p < w.size()) {
        size_t e = w.find(L'\n', p); if (e == std::wstring::npos) e = w.size();
        std::wstring line = w.substr(p, e - p); p = e + 1;
        while (!line.empty() && (line.back() == L'\r' || line.back() == L' ')) line.pop_back();
        if (!line.empty() && line[0] != L'#') ids.push_back(line);
    }
    return ids;
}
std::wstring PickProfileFile(HWND owner) {
    wchar_t file[MAX_PATH] = L"";
    std::wstring dir = DesktopDir();
    OPENFILENAMEW of{ sizeof of };
    of.hwndOwner = owner;
    of.lpstrFilter = L"Профиль FullOptimizer (*.txt)\0*.txt\0Все файлы\0*.*\0";
    of.lpstrFile = file; of.nMaxFile = MAX_PATH;
    of.lpstrInitialDir = dir.c_str();
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    return GetOpenFileNameW(&of) ? file : L"";
}
