// Удаление программ и поиск их остатков.
// Главное правило — не удалить чужое. Папка или раздел реестра считается остатком, только если это папка самой программы
// или имя совпадает с названием программы целиком, и при этом она не системная, не общая и внутри нет другой установленной программы.
// Файлы уходят в корзину, реестр перед удалением сохраняется в .reg.
#include "app.h"
#include <shellapi.h>
#include <shlobj.h>
#include <fstream>
#include <set>
#include <algorithm>
#include <cwctype>

static const REGSAM V64 = KEY_WOW64_64KEY;
static const wchar_t* UNK = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall";
static const wchar_t* UNK32 = L"Software\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall";

// ============================================================ мелочи
static std::wstring Low(std::wstring s) { if (!s.empty()) CharLowerBuffW(&s[0], (DWORD)s.size()); return s; }
static bool Exists(const std::wstring& p) { return !p.empty() && GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }
static bool IsDir(const std::wstring& p) { DWORD a = GetFileAttributesW(p.c_str()); return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY); }
static std::wstring NameOf(const std::wstring& p) { return p.substr(p.find_last_of(L'\\') + 1); }
static std::wstring DirOf(const std::wstring& p) { size_t k = p.find_last_of(L'\\'); return k == std::wstring::npos ? L"" : p.substr(0, k); }
static std::wstring CleanPath(std::wstring p) {   // «"C:/Riot Games/…/"» → C:\Riot Games\…
    p = ExpandEnv(p);
    for (auto& c : p) if (c == L'/') c = L'\\';
    while (!p.empty() && (p[0] == L'"' || p[0] == L' ')) p.erase(0, 1);
    while (!p.empty() && (p.back() == L'"' || p.back() == L' ' || p.back() == L'\\')) p.pop_back();
    for (size_t k; (k = p.find(L"\\\\", 2)) != std::wstring::npos;) p.erase(k, 1);
    if (p.size() < 3 || p[1] != L':' || p[2] != L'\\') return L"";
    wchar_t full[MAX_PATH * 4]; DWORD n = GetLongPathNameW(p.c_str(), full, MAX_PATH * 4);
    return n && n < MAX_PATH * 4 ? std::wstring(full) : p;
}
static bool Inside(const std::wstring& path, const std::wstring& dir) {   // path лежит в dir или совпадает с ней
    return !dir.empty() && path.size() >= dir.size() && !_wcsnicmp(path.c_str(), dir.c_str(), dir.size()) && (path.size() == dir.size() || path[dir.size()] == L'\\');
}
static std::vector<std::wstring> List(const std::wstring& dir, bool dirs) {
    std::vector<std::wstring> r; WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return r;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..") || (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        if (((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) == dirs) r.push_back(fd.cFileName);
    } while (FindNextFileW(h, &fd));
    FindClose(h); return r;
}
static uint64_t SizeOf(const std::wstring& p, const std::atomic<bool>* stop = nullptr, int depth = 0) {
    if (depth > 40 || (stop && *stop)) return 0;
    WIN32_FIND_DATAW fd; uint64_t s = 0;
    HANDLE h = FindFirstFileExW((IsDir(p) ? p + L"\\*" : p).c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..") || (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) s += SizeOf(p + L"\\" + fd.cFileName, stop, depth + 1);
        else s += ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
    } while (FindNextFileW(h, &fd));
    FindClose(h); return s;
}
uint64_t FolderSize(const std::wstring& dir, const std::atomic<bool>* stop) { return SizeOf(dir, stop); }

// «Slime Rancher 2», «slime-rancher-2» → slimerancher2; версии, разрядность и всё в скобках отбрасываем
static std::wstring Compact(const std::wstring& name) {
    std::wstring s, t; int par = 0;
    for (wchar_t c : name) { if (c == L'(') par++; else if (c == L')') { if (par) par--; } else if (!par) s += c; }
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && iswspace(s[i])) i++;
        std::wstring w; while (i < s.size() && !iswspace(s[i])) w += s[i++];
        std::wstring l = Low(w);
        if (l == L"version" || l == L"x64" || l == L"x86" || l == L"64-bit" || l == L"32-bit") continue;
        size_t d = l.size() > 1 && l[0] == L'v' && iswdigit(l[1]) ? 1 : 0;
        if (d < l.size() && iswdigit(l[d]) && l.find(L'.') != std::wstring::npos && l.back() != L'.') continue;   // 0.4.32+3, 2026.6
        for (wchar_t c : l) if (iswalnum(c)) t += c;
    }
    return t;
}
static std::wstring CompactPublisher(const std::wstring& p) {
    std::wstring s = Low(p);
    for (auto w : { L", inc.", L", inc", L" inc.", L" inc", L" llc", L" ltda", L" ltd.", L" ltd", L" corporation", L" corp.", L" gmbh", L" ab", L" s.r.o.", L" fz-llc", L" pte." }) {
        size_t n = wcslen(w); if (s.size() > n && s.compare(s.size() - n, n, w) == 0) s.resize(s.size() - n);
    }
    std::wstring t; for (wchar_t c : s) if (iswalnum(c)) t += c; return t;
}
// общие имена: по ним нельзя понять, чья это папка
static bool Generic(const std::wstring& c) {
    static const std::set<std::wstring> G = { L"microsoft", L"windows", L"google", L"intel", L"amd", L"nvidia", L"nvidiacorporation", L"adobe", L"apple", L"mozilla", L"oracle", L"common", L"commonfiles",
        L"programs", L"packages", L"package", L"packagecache", L"temp", L"tmp", L"update", L"updater", L"updates", L"installer", L"installers", L"setup", L"launcher", L"client", L"app", L"apps", L"application",
        L"bin", L"current", L"live", L"game", L"games", L"user", L"users", L"data", L"system", L"system32", L"java", L"python", L"driver", L"drivers", L"shared", L"tools", L"tool", L"electron", L"crashdumps",
        L"policies", L"classes", L"software", L"clients", L"publisher", L"default", L"program", L"programfiles", L"programdata", L"documents", L"desktop", L"downloads", L"cache", L"logs", L"config", L"local",
        L"roaming", L"wow6432node", L"registeredapplications", L"odbc", L"openssh", L"internetexplorer", L"virtualstore", L"history", L"connecteddevicesplatform", L"uninstall", L"service", L"services", L"steamapps", L"x64", L"x86" };
    return c.size() < 3 || G.count(c) > 0;
}
static std::vector<std::wstring> SystemDirs() {
    static std::vector<std::wstring> v = [] {
        std::vector<std::wstring> r;
        for (auto id : { &FOLDERID_Windows, &FOLDERID_ProgramFiles, &FOLDERID_ProgramFilesX86, &FOLDERID_ProgramFilesCommon, &FOLDERID_ProgramFilesCommonX86, &FOLDERID_ProgramData, &FOLDERID_UserProfiles, &FOLDERID_Profile,
                         &FOLDERID_LocalAppData, &FOLDERID_RoamingAppData, &FOLDERID_LocalAppDataLow, &FOLDERID_Documents, &FOLDERID_Desktop, &FOLDERID_Downloads, &FOLDERID_Pictures, &FOLDERID_Music, &FOLDERID_Videos,
                         &FOLDERID_SavedGames, &FOLDERID_Public, &FOLDERID_PublicDesktop, &FOLDERID_Programs, &FOLDERID_CommonPrograms, &FOLDERID_StartMenu, &FOLDERID_CommonStartMenu, &FOLDERID_UserProgramFiles }) {
            PWSTR p = nullptr; if (SUCCEEDED(SHGetKnownFolderPath(*id, 0, nullptr, &p)) && p) r.push_back(p);
            if (p) CoTaskMemFree(p);
        }
        return r;
    }();
    return v;
}

// ============================================================ список программ
// исполняемый файл и аргументы: пути в реестре бывают без кавычек и с пробелами
static bool SplitCommand(const std::wstring& cmd, std::wstring& exe, std::wstring& args) {
    std::wstring c = ExpandEnv(cmd); while (!c.empty() && iswspace(c[0])) c.erase(0, 1);
    if (c.empty()) return false;
    if (c[0] == L'"') { size_t e = c.find(L'"', 1); if (e == std::wstring::npos) return false; exe = c.substr(1, e - 1); args = c.substr(e + 1); }
    else {
        std::wstring l = Low(c); size_t best = std::wstring::npos;
        for (size_t p = 0; (p = l.find(L".exe", p)) != std::wstring::npos; p += 4)
            if (p + 4 == l.size() || iswspace(l[p + 4])) { if (best == std::wstring::npos) best = p + 4; if (Exists(c.substr(0, p + 4))) { best = p + 4; break; } }
        if (best == std::wstring::npos) { best = c.find(L' '); if (best == std::wstring::npos) best = c.size(); }
        exe = c.substr(0, best); args = c.substr(best);
    }
    while (!args.empty() && iswspace(args[0])) args.erase(0, 1);
    if (exe.find(L'\\') == std::wstring::npos) {   // msiexec.exe, rundll32.exe, winget
        std::wstring n = exe; if (Low(n).find(L".exe") == std::wstring::npos) n += L".exe";
        wchar_t b[MAX_PATH]; if (SearchPathW(nullptr, n.c_str(), nullptr, MAX_PATH, b, nullptr)) exe = b;
    }
    return !exe.empty();
}
static bool RegStr(HKEY k, const wchar_t* n, std::wstring& out) {
    wchar_t b[2048]{}; DWORD s = sizeof b - 2, t = 0;
    if (RegQueryValueExW(k, n, nullptr, &t, (BYTE*)b, &s) != ERROR_SUCCESS || (t != REG_SZ && t != REG_EXPAND_SZ)) return false;
    out = b; return true;
}
static DWORD RegNum(HKEY k, const wchar_t* n) { DWORD v = 0, s = 4, t = 0; return RegQueryValueExW(k, n, nullptr, &t, (BYTE*)&v, &s) == ERROR_SUCCESS && t == REG_DWORD ? v : 0; }
static bool IsComponent(const std::wstring& n) {   // общие компоненты: без них перестанут запускаться другие программы и игры
    std::wstring l = Low(n);
    for (auto s : { L"microsoft visual c++", L"microsoft visual basic/c++", L"microsoft .net", L"microsoft windows desktop runtime", L"microsoft asp.net", L"microsoft xna", L"microsoft gameinput", L"microsoft edge", L"webview2",
                    L"microsoft system clr", L"microsoft windows application compat", L"windows sdk", L"windows software development kit", L"vs_", L"openal", L"directx", L"physx", L"графический драйвер", L"graphics driver", L"аудиодрайвер", L"hd audio driver", L"vulkan", L"pawnio" })
        if (l.find(s) != std::wstring::npos) return true;
    return false;
}
std::vector<Program> EnumPrograms() {
    std::vector<Program> r; std::set<std::wstring> seen;
    struct Src { HKEY root; const wchar_t* path; };
    for (auto& s : { Src{ HKEY_LOCAL_MACHINE, UNK }, Src{ HKEY_LOCAL_MACHINE, UNK32 }, Src{ HKEY_CURRENT_USER, UNK } })
        for (auto& id : RegSubkeys(s.root, s.path)) {
            HKEY k; if (RegOpenKeyExW(s.root, (std::wstring(s.path) + L"\\" + id).c_str(), 0, KEY_READ | V64, &k) != ERROR_SUCCESS) continue;
            Program p; std::wstring v, parent, rel;
            RegStr(k, L"DisplayName", p.name); RegStr(k, L"UninstallString", p.uninst); RegStr(k, L"Publisher", p.publisher); RegStr(k, L"DisplayVersion", p.version);
            RegStr(k, L"ParentKeyName", parent); RegStr(k, L"ReleaseType", rel);
            bool hide = RegNum(k, L"SystemComponent") == 1 || !parent.empty() || rel.find(L"Update") != std::wstring::npos;
            if (RegStr(k, L"InstallLocation", v)) p.location = CleanPath(v);
            if (RegStr(k, L"InstallDate", v) && v.size() == 8) p.date = _wtoi(v.c_str());
            p.size = (uint64_t)RegNum(k, L"EstimatedSize") * 1024;
            p.msi = RegNum(k, L"WindowsInstaller") == 1;
            RegCloseKey(k);
            while (!p.name.empty() && iswspace(p.name.back())) p.name.pop_back();
            if (p.name.empty() || p.uninst.empty() || hide) continue;
            p.root = s.root; p.key = std::wstring(s.path) + L"\\" + id; p.id = id;
            if (!seen.insert(Low(p.name + L"|" + p.version + L"|" + p.uninst)).second) continue;
            size_t st = Low(p.uninst).find(L"steam://uninstall/"); if (st != std::wstring::npos) p.steam = std::to_wstring(_wtoi(p.uninst.c_str() + st + 18));
            std::wstring exe, args;
            if (SplitCommand(p.uninst, exe, args)) {
                p.broken = exe.find(L'\\') != std::wstring::npos && !Exists(exe);
                std::wstring n = Low(NameOf(exe)), d = CleanPath(DirOf(exe));
                if (n != L"msiexec.exe" && n != L"rundll32.exe" && n != L"winget.exe" && n != L"sdbinst.exe" && p.steam.empty() && Low(d).find(L"package cache") == std::wstring::npos && !Inside(d, ExpandEnv(L"%WINDIR%"))) p.uninstDir = d;
            }
            p.component = IsComponent(p.name);
            r.push_back(p);
        }
    std::sort(r.begin(), r.end(), [](const Program& a, const Program& b) { return CompareStringOrdinal(Low(a.name).c_str(), -1, Low(b.name).c_str(), -1, TRUE) == CSTR_LESS_THAN; });
    return r;
}
bool ProgramInstalled(const Program& p) { return RegKeyExists(p.root, p.key); }

// ============================================================ запуск деинсталлятора
int RunUninstaller(const Program& p, const std::atomic<bool>& stop, std::wstring& err) {
    std::wstring exe, args;
    if (!SplitCommand(p.uninst, exe, args) || !Exists(exe)) { err = L"файл удаления программы не найден"; return -1; }
    if (Low(NameOf(exe)) == L"msiexec.exe") {   // «/I{код}» открывает изменение программы, нужно «/X»
        size_t k = Low(args).find(L"/i"); if (k != std::wstring::npos && args.find(L'{', k) != std::wstring::npos && args.find(L'{', k) - k <= 4) args[k + 1] = L'X';
    }
    std::wstring cmd = L"\"" + exe + L"\" " + args;
    STARTUPINFOW si{ sizeof si }; PROCESS_INFORMATION pi{};
    // рабочая папка — Windows: из папки программы запускать нельзя, иначе её не удалить
    if (!CreateProcessW(exe.c_str(), &cmd[0], nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr, ExpandEnv(L"%WINDIR%").c_str(), &si, &pi)) { err = Fmt(L"деинсталлятор не запустился (ошибка %lu)", GetLastError()); return -1; }
    // многие деинсталляторы копируют себя во временную папку и сразу выходят — ждём всю группу процессов
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    bool inJob = job && AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread); CloseHandle(pi.hThread);
    ULONGLONG t0 = GetTickCount64(), gone = 0, idle = 0;
    for (;;) {
        Sleep(250);
        if (stop) break;
        ULONGLONG now = GetTickCount64();
        bool active = WaitForSingleObject(pi.hProcess, 0) == WAIT_TIMEOUT;
        if (inJob) { JOBOBJECT_BASIC_ACCOUNTING_INFORMATION bi{}; if (QueryInformationJobObject(job, JobObjectBasicAccountingInformation, &bi, sizeof bi, nullptr)) active = bi.ActiveProcesses > 0; }
        if (!ProgramInstalled(p)) { if (!gone) gone = now; if (!active || now - gone > 5000) break; continue; }   // удалилась; мог остаться открытым браузер с опросом
        gone = 0;
        if (active) { idle = 0; continue; }
        if (!idle) idle = now;
        // Steam, Riot и подобные удаляют программу в другом процессе: наш завершился сразу — ждём, пока запись исчезнет
        bool handed = idle - t0 < 6000;
        if (now - idle > (handed ? 10 * 60000ull : 3000ull)) break;
    }
    CloseHandle(pi.hProcess); if (job) CloseHandle(job);
    return ProgramInstalled(p) ? 0 : 1;
}

// ============================================================ поиск остатков
struct Scan {
    const Program& p; std::vector<Program> others; std::vector<Leftover> out;
    std::set<std::wstring> names;            // как могут называться папки и разделы программы
    std::vector<std::wstring> dirs;          // папки самой программы (по ним ищем ярлыки, службы, задачи)
    std::wstring pub;
    std::set<std::wstring> seen;

    bool OthersUse(const std::wstring& dir) const {
        for (auto& o : others) { if (Inside(o.location, dir) || Inside(o.uninstDir, dir)) return true; if (!o.location.empty() && Inside(dir, o.location)) return true; }
        return false;
    }
    bool OthersNamed(const std::wstring& c) const {
        for (auto& o : others) if (Compact(o.name) == c || (!o.location.empty() && Compact(NameOf(o.location)) == c) || (!o.uninstDir.empty() && Compact(NameOf(o.uninstDir)) == c)) return true;
        return false;
    }
    bool SafeDir(const std::wstring& d) const {
        if (d.size() < 4 || d[1] != L':' || !IsDir(d) || (GetFileAttributesW(d.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
        for (auto& s : SystemDirs()) if (Inside(s, d)) return false;                        // системная папка или папка над ней
        if (Inside(d, ExpandEnv(L"%WINDIR%")) || Inside(ExeDir(), d)) return false;
        std::wstring n = Low(NameOf(d)); if (n == L"steamapps" || n == L"common" || n == L"steamlibrary" || n == L"windowsapps") return false;
        return !OthersUse(d);
    }
    void Dir(const std::wstring& d, const wchar_t* note, bool sel, bool data) {
        if (!SafeDir(d) || !seen.insert(Low(d)).second) return;
        for (auto& l : out) if (l.kind == LF_DIR && Inside(d, l.path)) return;
        Leftover l; l.kind = LF_DIR; l.path = d; l.note = note; l.sel = sel; l.data = data; l.size = SizeOf(d); out.push_back(l);
    }
    // у игр в HKCU лежат настройки, а иногда и сохранения (Unity) — сами не отмечаем
    void Settings(HKEY root, const std::wstring& path) { bool game = !p.steam.empty() && root == HKEY_CURRENT_USER; Key(root, path, game ? L"настройки игры, иногда и сохранения" : L"настройки в реестре", !game, game); }
    void Key(HKEY root, const std::wstring& path, const wchar_t* note, bool sel = true, bool data = false) {
        if (!RegKeyExists(root, path) || !seen.insert((root == HKEY_CURRENT_USER ? L"u" : L"m") + Low(path)).second) return;
        Leftover l; l.kind = LF_KEY; l.root = root; l.path = path; l.note = note; l.sel = sel; l.data = data; out.push_back(l);
    }
    bool Mentions(const std::wstring& text) const {   // в тексте есть путь внутрь папки программы
        std::wstring t = Low(ExpandEnv(text)); for (auto& c : t) if (c == L'/') c = L'\\';
        for (auto& d : dirs) if (t.find(Low(d) + L"\\") != std::wstring::npos) return true;
        return false;
    }
    void Values(HKEY root, const std::wstring& path, const wchar_t* note, bool byData) {
        HKEY k; if (RegOpenKeyExW(root, path.c_str(), 0, KEY_READ | V64, &k) != ERROR_SUCCESS) return;
        std::vector<wchar_t> n(16384); std::vector<BYTE> d(65536);
        for (DWORD i = 0;; i++) {
            DWORD nc = 16384, dc = (DWORD)d.size() - 2, t = 0; LONG e = RegEnumValueW(k, i, n.data(), &nc, nullptr, &t, d.data(), &dc);
            if (e == ERROR_NO_MORE_ITEMS) break; if (e != ERROR_SUCCESS) continue;
            std::wstring name(n.data(), nc), val; if (t == REG_SZ || t == REG_EXPAND_SZ) { val.assign((wchar_t*)d.data(), dc / 2); while (!val.empty() && !val.back()) val.pop_back(); }
            if (!Mentions(byData ? val : name)) continue;
            Leftover l; l.kind = LF_VALUE; l.root = root; l.path = path; l.value = name; l.note = note; l.sel = true; out.push_back(l);
        }
        RegCloseKey(k);
    }
    void Shortcuts(const std::wstring& dir, int depth) {
        for (auto& f : List(dir, false)) {
            std::wstring full = dir + L"\\" + f, l = Low(f); bool hit = false;
            if (l.size() > 4 && l.substr(l.size() - 4) == L".lnk") {
                IShellLinkW* sl = nullptr; IPersistFile* pf = nullptr;
                if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&sl))) && sl) {
                    wchar_t t[MAX_PATH]{};
                    if (SUCCEEDED(sl->QueryInterface(IID_PPV_ARGS(&pf))) && SUCCEEDED(pf->Load(full.c_str(), STGM_READ)) && SUCCEEDED(sl->GetPath(t, MAX_PATH, nullptr, SLGP_RAWPATH)) && *t) hit = Mentions(t);
                    if (pf) pf->Release(); sl->Release();
                }
            } else if (!p.steam.empty() && l.size() > 4 && l.substr(l.size() - 4) == L".url") {
                wchar_t u[256]{}; GetPrivateProfileStringW(L"InternetShortcut", L"URL", L"", u, 256, full.c_str()); hit = std::wstring(u) == L"steam://rungameid/" + p.steam;
            }
            if (hit && seen.insert(Low(full)).second) { Leftover x; x.kind = LF_FILE; x.path = full; x.note = L"ярлык"; x.sel = true; x.size = SizeOf(full); out.push_back(x); }
        }
        if (depth > 0) for (auto& s : List(dir, true)) Shortcuts(dir + L"\\" + s, depth - 1);
    }
    void Tasks(const std::wstring& dir, const std::wstring& name, int depth) {
        for (auto& f : List(dir, false)) {
            std::ifstream in(dir + L"\\" + f, std::ios::binary); std::string b((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            if (b.size() < 4 || b.size() > (1u << 20)) continue;
            std::wstring x = (BYTE)b[0] == 0xFF ? std::wstring((const wchar_t*)(b.data() + 2), (b.size() - 2) / 2) : FromUtf8(b);
            if (Mentions(x)) { Leftover l; l.kind = LF_TASK; l.path = name + L"\\" + f; l.value = dir + L"\\" + f; l.note = L"задача Планировщика"; l.sel = true; out.push_back(l); }
        }
        if (depth > 0) for (auto& s : List(dir, true)) if (!(name.empty() && IEq(s, L"Microsoft"))) Tasks(dir + L"\\" + s, name + L"\\" + s, depth - 1);
    }
    void Run();
};
void Scan::Run() {
    std::wstring self = Compact(p.name); pub = CompactPublisher(p.publisher);
    auto addName = [&](const std::wstring& c) { if (!Generic(c) && c != pub && !OthersNamed(c)) names.insert(c); };
    if (!Generic(self) && !OthersNamed(self)) names.insert(self);
    // папка программы: верим записи в реестре, только если она похожа на эту программу
    auto own = [&](const std::wstring& d, bool fromUninstaller) {
        if (d.empty()) return false;
        std::wstring c = Compact(NameOf(d)); if (Generic(c) && Compact(NameOf(DirOf(d))) != self) c = c == self ? c : L"";
        if (c.empty() || (c == pub && c != self)) return !p.steam.empty() && Low(d).find(L"\\steamapps\\common\\") != std::wstring::npos;   // общая папка издателя, как у Adobe
        if (c == self || Compact(NameOf(DirOf(d)) + NameOf(d)) == self) return true;
        if (Low(d).find(L"\\steamapps\\common\\") != std::wstring::npos && !p.steam.empty()) return true;
        if (Low(d).find(L"\\common files\\") != std::wstring::npos) return false;   // общие деинсталляторы издателя (Adobe и др.)
        if (fromUninstaller) return !OthersUse(d);
        return !p.uninstDir.empty() && (Inside(p.uninstDir, d) || Inside(d, p.uninstDir));   // деинсталлятор лежит там же
    };
    for (int i = 0; i < 2; i++) {
        const std::wstring& d = i ? p.uninstDir : p.location;
        if (!own(d, i == 1) || OthersUse(d)) continue;
        bool sys = false; for (auto& s : SystemDirs()) if (Inside(s, d)) sys = true;
        if (sys) continue;
        dirs.push_back(d); addName(Compact(NameOf(d)));
        // программы, которые живут прямо в AppData\Roaming (Telegram, Spotify), держат там и вход в аккаунт
        if (Inside(d, ExpandEnv(L"%APPDATA%"))) Dir(d, L"папка программы вместе с вашими данными", false, true);
        else Dir(d, L"папка программы", true, false);
    }
    // папки с названием программы (или издатель\программа)
    struct Base { const wchar_t* dir; const wchar_t* note; bool sel, data; };
    static const Base BASES[] = {
        { L"%ProgramFiles%", L"папка программы", true, false }, { L"%ProgramFiles(x86)%", L"папка программы", true, false }, { L"%LOCALAPPDATA%\\Programs", L"папка программы", true, false },
        { L"%ProgramData%", L"общие данные", true, false }, { L"%LOCALAPPDATA%", L"данные и кэш", false, true }, { L"%APPDATA%", L"настройки", false, true }, { L"%USERPROFILE%\\AppData\\LocalLow", L"данные и сохранения", false, true } };
    if (!names.empty()) for (auto& b : BASES) {
        std::wstring base = ExpandEnv(b.dir);
        for (auto& s : List(base, true)) {
            std::wstring c = Compact(s);
            if (names.count(c)) Dir(base + L"\\" + s, b.note, b.sel, b.data);
            else if (!pub.empty() && c == pub) for (auto& s2 : List(base + L"\\" + s, true)) if (names.count(Compact(s2))) Dir(base + L"\\" + s + L"\\" + s2, b.note, b.sel, b.data);
        }
    }
    // меню «Пуск», рабочий стол, панель задач
    for (auto d : { L"%APPDATA%\\Microsoft\\Windows\\Start Menu", L"%ProgramData%\\Microsoft\\Windows\\Start Menu", L"%APPDATA%\\Microsoft\\Internet Explorer\\Quick Launch\\User Pinned\\TaskBar" }) if (!dirs.empty() || !p.steam.empty()) Shortcuts(ExpandEnv(d), 4);
    for (auto id : { &FOLDERID_Desktop, &FOLDERID_PublicDesktop }) { PWSTR d = nullptr; if ((!dirs.empty() || !p.steam.empty()) && SUCCEEDED(SHGetKnownFolderPath(*id, 0, nullptr, &d)) && d) Shortcuts(d, 0); if (d) CoTaskMemFree(d); }
    for (auto d : { L"%APPDATA%\\Microsoft\\Windows\\Start Menu\\Programs", L"%ProgramData%\\Microsoft\\Windows\\Start Menu\\Programs" }) for (auto& s : List(ExpandEnv(d), true)) if (names.count(Compact(s))) {
        std::wstring f = ExpandEnv(d) + L"\\" + s; if (List(f, true).empty()) Dir(f, L"папка в меню «Пуск»", true, false);
    }
    // реестр
    Key(p.root, p.key, L"запись в списке программ");
    for (auto& r : { std::make_pair(HKEY_CURRENT_USER, L"Software"), std::make_pair(HKEY_LOCAL_MACHINE, L"SOFTWARE"), std::make_pair(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node") })
        if (!names.empty()) for (auto& s : RegSubkeys(r.first, r.second)) {
            std::wstring c = Compact(s), path = std::wstring(r.second) + L"\\" + s;
            if (names.count(c)) Settings(r.first, path);
            else if (!pub.empty() && c == pub) for (auto& s2 : RegSubkeys(r.first, path)) if (names.count(Compact(s2))) Settings(r.first, path + L"\\" + s2);
        }
    if (dirs.empty()) return;
    const std::wstring CV = L"Software\\Microsoft\\Windows\\CurrentVersion\\", CV32 = L"Software\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\", NT = L"Software\\Microsoft\\Windows NT\\CurrentVersion\\AppCompatFlags\\";
    for (HKEY root : { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE }) {
        for (auto n : { L"Run", L"RunOnce" }) { Values(root, CV + n, L"автозагрузка", true); if (root == HKEY_LOCAL_MACHINE) Values(root, CV32 + n, L"автозагрузка", true); }
        for (auto& b : { CV + L"App Paths", CV32 + L"App Paths" }) if (root == HKEY_LOCAL_MACHINE || b.find(L"WOW") == std::wstring::npos)
            for (auto& s : RegSubkeys(root, b)) { std::wstring v; if (RegReadSz(root, b + L"\\" + s, L"", v) && Mentions(v)) Key(root, b + L"\\" + s, L"путь запуска"); }
        Values(root, NT + L"Layers", L"режим совместимости", false);
    }
    Values(HKEY_CURRENT_USER, NT + L"Compatibility Assistant\\Store", L"след запуска", false);
    Values(HKEY_CURRENT_USER, L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\Shell\\MuiCache", L"след запуска", false);
    Values(HKEY_CURRENT_USER, L"Software\\Microsoft\\DirectX\\UserGpuPreferences", L"настройка видеокарты", false);
    Values(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\SharedAccess\\Parameters\\FirewallPolicy\\FirewallRules", L"правило брандмауэра", true);
    for (auto& s : RegSubkeys(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services")) {
        std::wstring v; if (!RegReadSz(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\" + s, L"ImagePath", v)) continue;
        if (!v.compare(0, 4, L"\\??\\")) v = v.substr(4);
        if (Mentions(v)) { Leftover l; l.kind = LF_SERVICE; l.path = s; l.note = L"служба Windows"; l.sel = true; out.push_back(l); }
    }
    Tasks(ExpandEnv(L"%WINDIR%\\System32\\Tasks"), L"", 4);
}
std::vector<Leftover> FindLeftovers(const Program& p) {
    Scan s{ p };
    for (auto& o : EnumPrograms()) if (!(o.root == p.root && IEq(o.key, p.key))) s.others.push_back(o);
    s.Run();
    return s.out;
}

// ============================================================ удаление остатков
static std::wstring RootName(HKEY r) { return r == HKEY_CURRENT_USER ? L"HKEY_CURRENT_USER" : L"HKEY_LOCAL_MACHINE"; }
static bool SaveValue(const Leftover& l, const std::wstring& file) {   // копия одного параметра в .reg
    HKEY k; if (RegOpenKeyExW(l.root, l.path.c_str(), 0, KEY_READ | V64, &k) != ERROR_SUCCESS) return false;
    DWORD t = 0, n = 0; std::vector<BYTE> d; bool ok = RegQueryValueExW(k, l.value.c_str(), nullptr, &t, nullptr, &n) == ERROR_SUCCESS;
    if (ok) { d.resize(n + 2); ok = RegQueryValueExW(k, l.value.c_str(), nullptr, &t, d.data(), &n) == ERROR_SUCCESS; }
    RegCloseKey(k); if (!ok) return false;
    std::wstring esc; for (wchar_t c : l.value) { if (c == L'\\' || c == L'"') esc += L'\\'; esc += c; }
    std::wstring s = L"Windows Registry Editor Version 5.00\r\n\r\n[" + RootName(l.root) + L"\\" + l.path + L"]\r\n\"" + esc + Fmt(L"\"=hex(%x):", t);
    for (DWORD i = 0; i < n; i++) s += Fmt(i ? L",%02x" : L"%02x", d[i]);
    s += L"\r\n";
    std::ofstream f(file, std::ios::binary); f.write("\xFF\xFE", 2); f.write((const char*)s.data(), s.size() * 2); f.close(); return !f.fail();
}
static bool DropService(const std::wstring& name) {
    SC_HANDLE m = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT); if (!m) return false;
    SC_HANDLE s = OpenServiceW(m, name.c_str(), SERVICE_STOP | DELETE | SERVICE_QUERY_STATUS); bool ok = false;
    if (s) { SERVICE_STATUS st; ControlService(s, SERVICE_CONTROL_STOP, &st); ok = DeleteService(s) || GetLastError() == ERROR_SERVICE_MARKED_FOR_DELETE; CloseServiceHandle(s); }
    CloseServiceHandle(m); return ok;
}
std::wstring UninstallBackupDir() { std::wstring d = ExpandEnv(L"%ProgramData%\\FullOptimizer\\Uninstall"); SHCreateDirectoryExW(nullptr, d.c_str(), nullptr); return d; }
bool RemoveLeftover(const Leftover& l, const std::wstring& dir, int index, std::wstring& err) {
    std::wstring file = dir + Fmt(L"\\%03d", index);
    switch (l.kind) {
    case LF_DIR: case LF_FILE: {
        std::wstring from = l.path; from.push_back(L'\0');   // список заканчивается двумя нулями
        SHFILEOPSTRUCTW op{}; op.hwnd = g_mainHwnd; op.wFunc = FO_DELETE; op.pFrom = from.c_str();
        op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI | FOF_WANTNUKEWARNING;   // если в корзину не влезает — Windows спросит
        int e = SHFileOperationW(&op);
        if (e || op.fAnyOperationsAborted || Exists(l.path)) { err = L"занято другой программой или нет доступа"; return false; }
        return true;
    }
    case LF_KEY: {
        std::wstring full = RootName(l.root) + L"\\" + l.path;
        if (RunHidden(L"\"" + ExpandEnv(L"%WINDIR%\\System32\\reg.exe") + L"\" export \"" + full + L"\" \"" + file + L".reg\" /y /reg:64", nullptr, 60000) != 0 || !Exists(file + L".reg")) { err = L"не удалось сохранить копию раздела"; return false; }
        HKEY k; std::wstring par = DirOf(l.path); LONG e = RegOpenKeyExW(l.root, par.c_str(), 0, KEY_ALL_ACCESS | V64, &k);
        if (e == ERROR_SUCCESS) { e = RegDeleteTreeW(k, NameOf(l.path).c_str()); RegCloseKey(k); }
        if (e != ERROR_SUCCESS && e != ERROR_FILE_NOT_FOUND) { err = Fmt(L"реестр не дал удалить (ошибка %ld)", e); return false; }
        return true;
    }
    case LF_VALUE: {
        if (!SaveValue(l, file + L".reg")) { err = L"не удалось сохранить копию параметра"; return false; }
        HKEY k; LONG e = RegOpenKeyExW(l.root, l.path.c_str(), 0, KEY_SET_VALUE | V64, &k);
        if (e == ERROR_SUCCESS) { e = RegDeleteValueW(k, l.value.c_str()); RegCloseKey(k); }
        if (e != ERROR_SUCCESS && e != ERROR_FILE_NOT_FOUND) { err = Fmt(L"реестр не дал удалить (ошибка %ld)", e); return false; }
        return true;
    }
    case LF_SERVICE:
        if (RunHidden(L"\"" + ExpandEnv(L"%WINDIR%\\System32\\reg.exe") + L"\" export \"HKEY_LOCAL_MACHINE\\SYSTEM\\CurrentControlSet\\Services\\" + l.path + L"\" \"" + file + L".reg\" /y", nullptr, 60000) != 0) { err = L"не удалось сохранить копию службы"; return false; }
        if (!DropService(l.path)) { err = L"служба не удалилась"; return false; }
        return true;
    case LF_TASK:
        if (!CopyFileW(l.value.c_str(), (file + L".xml").c_str(), FALSE)) { err = L"не удалось сохранить копию задачи"; return false; }
        if (RunHidden(L"\"" + ExpandEnv(L"%WINDIR%\\System32\\schtasks.exe") + L"\" /delete /tn \"" + l.path + L"\" /f", nullptr, 60000) != 0) { err = L"задача не удалилась"; return false; }
        return true;
    }
    return false;
}

// ============================================================ проверка
// 1) для каждой установленной программы — что было бы найдено (ничего не удаляет); 2) полный цикл на выдуманной программе
bool UninstallSelfTest(std::wstring& r) {
    auto all = EnumPrograms(); int bad = 0;
    const wchar_t* KN[] = { L"папка", L"файл", L"раздел", L"параметр", L"служба", L"задача" };
    r += Fmt(L"программ: %d\r\n", (int)all.size());
    for (auto& p : all) {
        auto v = FindLeftovers(p);
        r += L"== " + p.name + (p.component ? L" [компонент]" : L"") + (p.broken ? L" [деинсталлятора нет]" : L"") + L"\r\n";
        for (auto& l : v) {
            if (l.kind == LF_KEY && IEq(l.path, p.key)) continue;
            bool clash = false; if (l.kind == LF_DIR) for (auto& o : all) if (!IEq(o.key, p.key) && (Inside(o.location, l.path) || Inside(o.uninstDir, l.path))) clash = true;
            if (l.kind == LF_DIR && l.sel && Low(l.path).find(L"\\common files\\") != std::wstring::npos) clash = true;
            if (clash) bad++;
            r += Fmt(L"   %s%s %s%s%s (%s)\r\n", clash ? L"!!! ЧУЖОЕ " : l.sel ? L"[x] " : L"[ ] ", KN[l.kind], l.path.c_str(), l.value.empty() ? L"" : L" → ", l.value.substr(0, 90).c_str(), l.note.c_str());
        }
    }
    r += Fmt(L"\r\nзадето чужих программ: %d\r\n\r\n", bad);

    const std::wstring N = L"FOTestProgram", loc = ExpandEnv(L"%LOCALAPPDATA%\\Programs\\") + N, data = ExpandEnv(L"%APPDATA%\\") + N, key = std::wstring(UNK) + L"\\" + N, soft = L"Software\\" + N, other = ExpandEnv(L"%APPDATA%\\") + N + L"Other";
    for (auto& d : { loc, data, other }) { SHCreateDirectoryExW(nullptr, d.c_str(), nullptr); std::ofstream(d + L"\\file.txt") << "test"; }
    HKEY U = HKEY_CURRENT_USER;
    RegWriteSz(U, key, L"DisplayName", N + L" 1.2.3 (x64)"); RegWriteSz(U, key, L"InstallLocation", loc + L"\\"); RegWriteSz(U, key, L"Publisher", L"FO Test Inc.");
    // деинсталлятор, который убирает только запись, — остатки должны найтись
    RegWriteSz(U, key, L"UninstallString", L"cmd.exe /c ping -n 3 127.0.0.1 >nul & reg delete \"HKCU\\" + key + L"\" /f");
    RegWriteSz(U, soft, L"Setting", L"1"); RegWriteSz(U, soft + L"Other", L"Setting", L"1"); RegWriteSz(U, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", N, L"\"" + loc + L"\\app.exe\" -tray");
    bool ok = false; std::wstring err; std::atomic<bool> stop{ false };
    for (auto& p : EnumPrograms()) if (p.id == N) {
        ULONGLONG t = GetTickCount64(); int res = RunUninstaller(p, stop, err); t = GetTickCount64() - t;
        auto v = FindLeftovers(p); std::wstring bd = UninstallBackupDir() + L"\\" + N; CreateDirectoryW(bd.c_str(), nullptr);
        r += Fmt(L"деинсталлятор: %d за %llu мс, остатков %d %s\r\n", res, t, (int)v.size(), err.c_str());
        int i = 0, del = 0; for (auto& l : v) { bool x = RemoveLeftover(l, bd, i++, err); del += x; r += Fmt(L"   %s %s — %s\r\n", KN[l.kind], l.path.c_str(), x ? L"удалено" : err.c_str()); }
        ok = res == 1 && del == (int)v.size() && !Exists(loc) && !Exists(data) && Exists(other) && !RegKeyExists(U, soft) && RegKeyExists(U, soft + L"Other");
        std::wstring run; if (RegReadSz(U, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", N, run)) ok = false;
        // копия реестра восстанавливается
        int back = 0; for (auto& f : List(bd, false)) if (RunHidden(L"reg.exe import \"" + bd + L"\\" + f + L"\" /reg:64", nullptr, 30000) == 0) back++;
        std::wstring s; bool rs = RegReadSz(U, soft, L"Setting", s) && s == L"1" && RegReadSz(U, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", N, run) && run.find(L"app.exe\" -tray") != std::wstring::npos;
        r += Fmt(L"восстановление из копии: файлов %d, значения %s\r\n", back, rs ? L"совпали" : L"НЕ совпали"); ok = ok && rs;
        for (auto& f : List(bd, false)) DeleteFileW((bd + L"\\" + f).c_str()); RemoveDirectoryW(bd.c_str());
    }
    // уборка за тестом
    RegDeleteTreeW(U, key.c_str()); RegDeleteTreeW(U, soft.c_str()); RegDeleteTreeW(U, (soft + L"Other").c_str());
    RegDeleteKeyValueW(U, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", N.c_str());
    for (auto& d : { loc, data, other }) { DeleteFileW((d + L"\\file.txt").c_str()); RemoveDirectoryW(d.c_str()); }
    r += Fmt(L"полный цикл: %s\r\n", ok ? L"PASS" : L"FAIL");
    return ok && !bad;
}
