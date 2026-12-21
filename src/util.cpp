#include "app.h"
#include <shellapi.h>
#include <objbase.h>
#include <mutex>
#include <cstdarg>
#include <cwchar>
#include <fstream>
#include <sstream>

HWND g_mainHwnd = nullptr;

// ============================================================ журнал
static std::mutex g_logMx;
static std::vector<std::wstring> g_log;

void Log(const std::wstring& s) {
    SYSTEMTIME st; GetLocalTime(&st);
    wchar_t ts[16]; swprintf_s(ts, L"%02d:%02d:%02d  ", st.wHour, st.wMinute, st.wSecond);
    {
        std::lock_guard<std::mutex> lk(g_logMx);
        g_log.push_back(ts + s);
        if (g_log.size() > 1000) g_log.erase(g_log.begin(), g_log.begin() + 200);
    }
    if (g_mainHwnd) PostMessageW(g_mainHwnd, WM_APP_REDRAW, 0, 0);
}
std::vector<std::wstring> LogSnapshot() { std::lock_guard<std::mutex> lk(g_logMx); return g_log; }
std::wstring LastLog() { std::lock_guard<std::mutex> lk(g_logMx); return g_log.empty() ? L"" : g_log.back(); }

// ============================================================ строки
std::wstring Fmt(const wchar_t* f, ...) {
    wchar_t buf[2048];
    // длинная строка обрезается: vswprintf_s при переполнении завершал бы программу
    va_list a; va_start(a, f); _vsnwprintf_s(buf, _TRUNCATE, f, a); va_end(a);
    return buf;
}
std::wstring FormatSize(uint64_t b) {
    if (b >= (1ull << 30)) return Fmt(L"%.2f ГБ", b / 1073741824.0);
    if (b >= (1ull << 20)) return Fmt(L"%.1f МБ", b / 1048576.0);
    if (b >= 1024) return Fmt(L"%.0f КБ", b / 1024.0);
    return Fmt(L"%llu Б", (unsigned long long)b);
}
std::wstring ExpandEnv(const std::wstring& s) {
    wchar_t buf[4096]; DWORD n = ExpandEnvironmentStringsW(s.c_str(), buf, 4096);
    return (n && n <= 4096) ? std::wstring(buf) : s;
}
std::wstring ExeDir() {
    wchar_t p[MAX_PATH]; GetModuleFileNameW(nullptr, p, MAX_PATH);
    std::wstring s = p; return s.substr(0, s.find_last_of(L'\\'));
}
std::string ToUtf8(const std::wstring& s) {
    if (s.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string r(n, 0); WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), &r[0], n, nullptr, nullptr);
    return r;
}
std::wstring FromUtf8(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring r(n, 0); MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &r[0], n);
    return r;
}
std::wstring GuidStr(const GUID& g) { wchar_t b[64]; StringFromGUID2(g, b, 64); return b; }
bool StrGuid(const std::wstring& s, GUID& g) { return SUCCEEDED(CLSIDFromString(s.c_str(), &g)); }
bool IEq(const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) == 0; }

// ============================================================ процессы
DWORD RunHidden(const std::wstring& cmd, std::wstring* out, DWORD timeoutMs) {
    SECURITY_ATTRIBUTES sa{ sizeof(sa), nullptr, TRUE };
    HANDLE rd = nullptr, wr = nullptr;
    CreatePipe(&rd, &wr, &sa, 0);
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{ sizeof(si) };
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
    si.hStdOutput = wr; si.hStdError = wr; si.hStdInput = nullptr;
    PROCESS_INFORMATION pi{};
    std::wstring c = cmd;
    if (!CreateProcessW(nullptr, &c[0], nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(rd); CloseHandle(wr); return (DWORD)-1;
    }
    CloseHandle(wr);
    std::string raw; char buf[4096]; DWORD n;
    // Обычный ReadFile ждал бы закрытия вывода без ограничения времени: зависшая команда (или запущенная ею программа,
    // унаследовавшая вывод) держала бы «Подождите…» вечно. Поэтому читаем только готовое и сами следим за временем.
    const ULONGLONG t0 = GetTickCount64();
    bool exited = false;
    for (;;) {
        if (timeoutMs != INFINITE && GetTickCount64() - t0 >= timeoutMs) break;   // процесс не убиваем: DISM нельзя обрывать
        DWORD avail = 0;
        if (PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr) && avail) {
            if (ReadFile(rd, buf, sizeof buf, &n, nullptr) && n) raw.append(buf, n);
            continue;
        }
        if (exited) break;   // завершился, и весь вывод уже прочитан
        exited = WaitForSingleObject(pi.hProcess, 30) == WAIT_OBJECT_0;
    }
    DWORD code = 0; GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread); CloseHandle(rd);
    if (out) {
        int m = MultiByteToWideChar(CP_OEMCP, 0, raw.data(), (int)raw.size(), nullptr, 0);
        out->assign(m, 0); MultiByteToWideChar(CP_OEMCP, 0, raw.data(), (int)raw.size(), &(*out)[0], m);
    }
    return code;
}
// winget нет на Windows 10 LTSC, старых сборках и урезанных образах. Ставим официальным способом из документации Microsoft:
// модуль Microsoft.WinGet.Client из PowerShell Gallery и Repair-WinGetPackageManager (скачивает App Installer и зависимости).
bool InstallWinget(std::wstring& err) {
    if (RunHidden(L"winget.exe --version", nullptr, 30000) == 0) return true;
    std::wstring out;
    RunHidden(L"powershell.exe -NoProfile -ExecutionPolicy Bypass -Command \"$ProgressPreference='SilentlyContinue'; "
              L"[Net.ServicePointManager]::SecurityProtocol=[Net.SecurityProtocolType]::Tls12; "
              L"Install-PackageProvider -Name NuGet -MinimumVersion 2.8.5.201 -Force | Out-Null; "
              L"Install-Module -Name Microsoft.WinGet.Client -Force -Repository PSGallery -Scope AllUsers | Out-Null; "
              L"Repair-WinGetPackageManager -AllUsers -Force -Latest\"", &out, 20 * 60000);
    if (RunHidden(L"winget.exe --version", nullptr, 30000) == 0) return true;
    // ярлык winget появляется в папке WindowsApps пользователя — она может быть ещё не в PATH этого процесса
    std::wstring alias = ExpandEnv(L"%LOCALAPPDATA%\\Microsoft\\WindowsApps\\winget.exe");
    if (GetFileAttributesW(alias.c_str()) != INVALID_FILE_ATTRIBUTES) {
        std::wstring path(32767, L'\0'); DWORD n = GetEnvironmentVariableW(L"PATH", &path[0], 32767); path.resize(n);
        SetEnvironmentVariableW(L"PATH", (path + L";" + ExpandEnv(L"%LOCALAPPDATA%\\Microsoft\\WindowsApps")).c_str());
        if (RunHidden(L"winget.exe --version", nullptr, 30000) == 0) return true;
    }
    err = L"не удалось установить winget автоматически — поставьте «Установщик приложений» из Microsoft Store и перезапустите программу";
    return false;
}

void RunConsole(const std::wstring& cmd) {
    std::wstring c = L"cmd.exe /k chcp 65001>nul & " + cmd;
    STARTUPINFOW si{ sizeof(si) }; PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, &c[0], nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    }
}
void OpenTarget(const std::wstring& target, const std::wstring& args) {
    ShellExecuteW(nullptr, L"open", target.c_str(), args.empty() ? nullptr : args.c_str(), nullptr, SW_SHOWNORMAL);
}
bool IsLaptop() {
    SYSTEM_POWER_STATUS ps{};
    if (!GetSystemPowerStatus(&ps)) return false;
    return ps.BatteryFlag != 128 && ps.BatteryFlag != 255;
}
bool IsAdmin() {
    BOOL admin = FALSE; PSID grp = nullptr;
    SID_IDENTIFIER_AUTHORITY nt = SECURITY_NT_AUTHORITY;
    if (AllocateAndInitializeSid(&nt, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &grp)) {
        CheckTokenMembership(nullptr, grp, &admin); FreeSid(grp);
    }
    return admin != FALSE;
}

// ============================================================ бэкап
static std::vector<BackupRec> g_bk;
static bool g_bkLoaded = false;
static std::wstring g_bkPathOverride;
// backup.dat — рядом с программой; если там нельзя писать (диск только для чтения, образ сборки, Program Files) —
// в C:\ProgramData\FullOptimizer. Уже существующий файл всегда важнее.
static std::wstring BackupPath() {
    if (!g_bkPathOverride.empty()) return g_bkPathOverride;
    static std::wstring path;
    if (path.empty()) {
        std::wstring local = ExeDir() + L"\\backup.dat";
        std::wstring dir = ExpandEnv(L"%ProgramData%\\FullOptimizer"), shared = dir + L"\\backup.dat";
        if (GetFileAttributesW(local.c_str()) != INVALID_FILE_ATTRIBUTES) path = local;
        else if (GetFileAttributesW(shared.c_str()) != INVALID_FILE_ATTRIBUTES) path = shared;
        else {
            std::wstring probe = ExeDir() + L"\\fo_write_test.tmp";
            HANDLE h = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
            if (h != INVALID_HANDLE_VALUE) { CloseHandle(h); path = local; }
            else { CreateDirectoryW(dir.c_str(), nullptr); path = shared; }
        }
    }
    return path;
}
std::wstring BackupFilePath() { return BackupPath(); }
void SetBackupPath(const std::wstring& p) { g_bkPathOverride = p; g_bkLoaded = false; }

std::vector<BackupRec>& BackupRecs() { BackupLoad(); return g_bk; }

void BackupLoad() {
    if (g_bkLoaded) return;
    g_bkLoaded = true; g_bk.clear();
    std::ifstream f(BackupPath(), std::ios::binary);
    if (!f) return;
    std::stringstream ss; ss << f.rdbuf();
    std::wstring all = FromUtf8(ss.str());
    size_t pos = 0;
    while (pos < all.size()) {
        size_t e = all.find(L'\n', pos); if (e == std::wstring::npos) e = all.size();
        std::wstring line = all.substr(pos, e - pos); pos = e + 1;
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        if (line.empty()) continue;
        std::vector<std::wstring> parts; size_t p = 0;
        for (;;) { size_t t = line.find(L'\t', p); parts.push_back(line.substr(p, t - p)); if (t == std::wstring::npos) break; p = t + 1; }
        if (parts.size() < 2) continue;
        BackupRec r; r.kind = parts[0]; r.tweak = parts[1];
        r.f.assign(parts.begin() + 2, parts.end());
        g_bk.push_back(r);
    }
}
void BackupSave() {
    std::wstring p = BackupPath();
    if (g_bk.empty()) { DeleteFileW(p.c_str()); return; }
    std::wstring out;
    for (auto& r : g_bk) {
        out += r.kind + L"\t" + r.tweak;
        for (auto& x : r.f) out += L"\t" + x;
        out += L"\r\n";
    }
    // сначала во временный файл: при сбое или нехватке места прежняя копия исходных настроек останется целой
    std::wstring tmp = p + L".tmp";
    std::string u = ToUtf8(out);
    bool ok = false;
    { std::ofstream f(tmp, std::ios::binary | std::ios::trunc); if (f) { f.write(u.data(), u.size()); f.close(); ok = !f.fail(); } }
    if (!ok || !MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        Log(L"✗ Не удалось сохранить копию исходных настроек: " + p);
    }
}
bool BackupHas(const std::wstring& kind, const std::wstring& tweak) {
    BackupLoad();
    for (auto& r : g_bk) if (r.kind == kind && r.tweak == tweak) return true;
    return false;
}
bool BackupGet(const std::wstring& kind, const std::wstring& tweak, std::vector<std::wstring>& f) {
    BackupLoad();
    for (auto& r : g_bk) if (r.kind == kind && r.tweak == tweak) { f = r.f; return true; }
    return false;
}
void BackupPut(const std::wstring& kind, const std::wstring& tweak, const std::vector<std::wstring>& f) {
    BackupLoad(); g_bk.push_back({ kind, tweak, f });
}
void BackupErase(const std::wstring& kind, const std::wstring& tweak) {
    BackupLoad();
    for (size_t i = g_bk.size(); i-- > 0;) if (g_bk[i].kind == kind && g_bk[i].tweak == tweak) g_bk.erase(g_bk.begin() + i);
}
