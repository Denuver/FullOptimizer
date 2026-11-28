#include "app.h"

static const std::wstring APPROVED = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\";

static bool ReadApproved(HKEY root, const std::wstring& sub, const std::wstring& name) {
    HKEY k; bool on = true;
    if (RegOpenKeyExW(root, (APPROVED + sub).c_str(), 0, KEY_READ | KEY_WOW64_64KEY, &k) == ERROR_SUCCESS) {
        BYTE b[16]; DWORD sz = sizeof b, type = 0;
        if (RegQueryValueExW(k, name.c_str(), nullptr, &type, b, &sz) == ERROR_SUCCESS && sz >= 1) on = (b[0] & 1) == 0;
        RegCloseKey(k);
    }
    return on;
}

static void EnumRun(std::vector<StartupItem>& out, HKEY root, const std::wstring& path, const std::wstring& approvedSub, const wchar_t* source) {
    HKEY k;
    if (RegOpenKeyExW(root, path.c_str(), 0, KEY_READ | KEY_WOW64_64KEY, &k) != ERROR_SUCCESS) return;
    for (DWORD i = 0;; i++) {
        wchar_t name[512]; DWORD nl = 512, type = 0, dl = 0;
        if (RegEnumValueW(k, i, name, &nl, nullptr, &type, nullptr, &dl) != ERROR_SUCCESS) break;
        std::vector<BYTE> data(dl + 4); nl = 512;
        RegEnumValueW(k, i, name, &nl, nullptr, &type, data.data(), &dl);
        if (type != REG_SZ && type != REG_EXPAND_SZ) continue;
        StartupItem it;
        it.name = name; it.command = (const wchar_t*)data.data(); it.source = source;
        it.approvedRoot = root; it.approvedPath = APPROVED + approvedSub;
        it.enabled = ReadApproved(root, approvedSub, name);
        out.push_back(it);
    }
    RegCloseKey(k);
}
static void EnumFolder(std::vector<StartupItem>& out, const std::wstring& dir, HKEY root, const wchar_t* source) {
    WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (!_wcsicmp(fd.cFileName, L"desktop.ini")) continue;
        StartupItem it;
        std::wstring fn = fd.cFileName;
        it.name = fn.size() > 4 && !_wcsicmp(fn.c_str() + fn.size() - 4, L".lnk") ? fn.substr(0, fn.size() - 4) : fn;
        it.command = dir + L"\\" + fn; it.source = source;
        it.approvedRoot = root; it.approvedPath = APPROVED + L"StartupFolder";
        it.enabled = ReadApproved(root, L"StartupFolder", fn);
        it.approvedPath += L"|" + fn;   // имя значения для папки = имя файла
        out.push_back(it);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

std::vector<StartupItem> EnumStartup() {
    std::vector<StartupItem> r;
    const std::wstring RUN = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
    EnumRun(r, HKEY_CURRENT_USER, RUN, L"Run", L"Реестр · пользователь");
    EnumRun(r, HKEY_LOCAL_MACHINE, RUN, L"Run", L"Реестр · все пользователи");
    EnumRun(r, HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Run", L"Run32", L"Реестр · 32-бит");
    EnumFolder(r, ExpandEnv(L"%APPDATA%\\Microsoft\\Windows\\Start Menu\\Programs\\Startup"), HKEY_CURRENT_USER, L"Папка автозагрузки");
    EnumFolder(r, ExpandEnv(L"%ProgramData%\\Microsoft\\Windows\\Start Menu\\Programs\\StartUp"), HKEY_LOCAL_MACHINE, L"Папка автозагрузки · все");
    return r;
}

bool SetStartupEnabled(StartupItem& it, bool on) {
    std::wstring path = it.approvedPath, value = it.name;
    size_t bar = path.find(L'|');
    if (bar != std::wstring::npos) { value = path.substr(bar + 1); path = path.substr(0, bar); }
    BYTE b[12] = {};
    b[0] = on ? 2 : 3;
    if (!on) { FILETIME ft; GetSystemTimeAsFileTime(&ft); memcpy(b + 4, &ft, 8); }
    HKEY k;
    if (RegCreateKeyExW(it.approvedRoot, path.c_str(), 0, nullptr, 0, KEY_WRITE | KEY_WOW64_64KEY, nullptr, &k, nullptr) != ERROR_SUCCESS) return false;
    bool ok = RegSetValueExW(k, value.c_str(), 0, REG_BINARY, b, sizeof b) == ERROR_SUCCESS;
    RegCloseKey(k);
    if (ok) it.enabled = on;
    return ok;
}
