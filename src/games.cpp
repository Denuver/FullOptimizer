#include "app.h"
#include <commdlg.h>
#include <shlobj.h>
#include <fstream>
#include <sstream>
#include <map>
#include <set>
#include <cwctype>
#include <algorithm>

// ============================================================ помощники
static bool FileExists(const std::wstring& p) { DWORD a = GetFileAttributesW(p.c_str()); return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY); }
static bool DirExists(const std::wstring& p) { DWORD a = GetFileAttributesW(p.c_str()); return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY); }
static std::string ReadBytes(const std::wstring& path) {
    std::ifstream f(path, std::ios::binary); if (!f) return "";
    std::stringstream ss; ss << f.rdbuf(); return ss.str();
}
static bool HasBom8(const std::string& s) { return s.size() >= 3 && (BYTE)s[0] == 0xEF && (BYTE)s[1] == 0xBB && (BYTE)s[2] == 0xBF; }
static std::wstring ReadText(const std::wstring& path) {
    std::string s = ReadBytes(path);
    return FromUtf8(HasBom8(s) ? s.substr(3) : s);
}
static std::wstring Unescape(std::wstring s) {
    for (size_t k; (k = s.find(L"\\\\")) != std::wstring::npos;) s.replace(k, 2, L"\\");
    for (auto& c : s) if (c == L'/') c = L'\\';
    return s;
}
// значение "ключ" "значение" из VDF/ACF
static std::wstring VdfValue(const std::wstring& text, const std::wstring& key) {
    size_t p = text.find(L"\"" + key + L"\"");
    if (p == std::wstring::npos) return L"";
    size_t a = text.find(L'"', p + key.size() + 2); if (a == std::wstring::npos) return L"";
    size_t b = text.find(L'"', a + 1); if (b == std::wstring::npos) return L"";
    return text.substr(a + 1, b - a - 1);
}
static std::wstring JsonValue(const std::wstring& text, const std::wstring& key) {
    size_t p = text.find(L"\"" + key + L"\":"); if (p == std::wstring::npos) return L"";
    size_t a = text.find(L'"', p + key.size() + 3); if (a == std::wstring::npos) return L"";
    size_t b = text.find(L'"', a + 1); if (b == std::wstring::npos) return L"";
    return text.substr(a + 1, b - a - 1);
}
static std::wstring LowerS(std::wstring s) { for (auto& c : s) c = towlower(c); return s; }
static std::wstring NameOf(const std::wstring& p) { return p.substr(p.find_last_of(L'\\') + 1); }
static std::wstring DirOf(const std::wstring& p) { size_t k = p.find_last_of(L'\\'); return k == std::wstring::npos ? L"" : p.substr(0, k); }
static bool IsExe(const std::wstring& n) { return n.size() > 4 && IEq(n.substr(n.size() - 4), L".exe"); }

struct FileEnt { std::wstring name; bool dir; uint64_t size; };
static std::vector<FileEnt> ListDir(const std::wstring& dir) {
    std::vector<FileEnt> r; WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW((dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return r;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..") || (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        r.push_back({ fd.cFileName, (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0, ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow });
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return r;
}
static std::wstring RegSzView(HKEY root, const std::wstring& path, const wchar_t* name, REGSAM view) {
    HKEY k; if (RegOpenKeyExW(root, path.c_str(), 0, KEY_READ | view, &k) != ERROR_SUCCESS) return L"";
    wchar_t b[1024]{}; DWORD sz = sizeof b - 2, t = 0; LONG e = RegQueryValueExW(k, name, nullptr, &t, (BYTE*)b, &sz); RegCloseKey(k);
    return e == ERROR_SUCCESS && (t == REG_SZ || t == REG_EXPAND_SZ) ? b : L"";
}
static std::vector<std::wstring> SubkeysView(HKEY root, const std::wstring& path, REGSAM view) {
    std::vector<std::wstring> r; HKEY k; if (RegOpenKeyExW(root, path.c_str(), 0, KEY_READ | view, &k) != ERROR_SUCCESS) return r;
    wchar_t n[256];
    for (DWORD i = 0;; i++) { DWORD c = 256; if (RegEnumKeyExW(k, i, n, &c, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break; r.push_back(n); }
    RegCloseKey(k); return r;
}
static std::vector<std::wstring> FixedDrives() {
    std::vector<std::wstring> r; DWORD m = GetLogicalDrives();
    for (int i = 0; i < 26; i++) if (m & (1u << i)) { std::wstring d = { (wchar_t)(L'A' + i), L':' }; if (GetDriveTypeW((d + L"\\").c_str()) == DRIVE_FIXED) r.push_back(d); }
    return r;
}

std::wstring SteamPath() {
    std::wstring s;
    RegReadSz(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", s);
    return Unescape(s);
}
static std::vector<std::wstring> SteamLibraries();
std::vector<std::wstring> SteamLibraryPaths() { return SteamLibraries(); }
static std::vector<std::wstring> SteamLibraries() {
    std::vector<std::wstring> libs;
    std::wstring sp = SteamPath();
    if (sp.empty()) return libs;
    libs.push_back(sp);
    std::wstring vdf = ReadText(sp + L"\\steamapps\\libraryfolders.vdf");
    size_t p = 0;
    while ((p = vdf.find(L"\"path\"", p)) != std::wstring::npos) {
        size_t a = vdf.find(L'"', p + 6), b = a == std::wstring::npos ? a : vdf.find(L'"', a + 1);
        if (b == std::wstring::npos) break;
        std::wstring lib = Unescape(vdf.substr(a + 1, b - a - 1));
        bool dup = false; for (auto& l : libs) if (IEq(l, lib)) dup = true;
        if (!dup) libs.push_back(lib);
        p = b;
    }
    return libs;
}

// ============================================================ каталог Steam
// Номера игр сверены с магазином Steam. Если путь к exe не указан или не подошёл — найдём сами.
struct SteamGame { const wchar_t* appid; const wchar_t* exe; int cfg; };
static const SteamGame STEAM_GAMES[] = {
    // соревновательные и сетевые
    { L"730", L"game\\bin\\win64\\cs2.exe", GCFG_CS2 }, { L"570", L"game\\bin\\win64\\dota2.exe", 0 }, { L"1172470", L"r5apex_dx12.exe", GCFG_APEX },
    { L"578080", L"TslGame\\Binaries\\Win64\\TslGame.exe", 0 }, { L"2357570", L"Overwatch.exe", 0 }, { L"1422450", L"game\\bin\\win64\\project8.exe", 0 },
    { L"359550", L"RainbowSix.exe", 0 }, { L"2767030", L"", 0 }, { L"1938090", L"cod.exe", 0 }, { L"440", L"tf_win64.exe", 0 }, { L"1085660", L"destiny2.exe", 0 },
    { L"2073850", L"Discovery.exe", 0 }, { L"252950", L"Binaries\\Win64\\RocketLeague.exe", GCFG_ROCKET }, { L"1517290", L"BF2042.exe", 0 }, { L"2807960", L"bf6.exe", 0 },
    { L"2507950", L"", 0 }, { L"1808500", L"", 0 }, { L"2139460", L"", 0 }, { L"1203220", L"NarakaBladepoint.exe", 0 }, { L"236390", L"win64\\aces.exe", 0 },
    { L"1407200", L"", 0 }, { L"552990", L"", 0 }, { L"393380", L"", 0 }, { L"686810", L"", 0 }, { L"1144200", L"", 0 }, { L"107410", L"arma3_x64.exe", 0 },
    { L"1874880", L"", 0 }, { L"221100", L"DayZ_x64.exe", 0 }, { L"291550", L"", 0 }, { L"1778820", L"", 0 }, { L"1364780", L"StreetFighter6.exe", 0 },
    { L"2669320", L"FC25.exe", 0 }, { L"3405690", L"FC26.exe", 0 }, { L"381210", L"", 0 }, { L"700330", L"", 0 },
    // выживание и кооператив
    { L"252490", L"RustClient.exe", 0 }, { L"346110", L"", 0 }, { L"2399830", L"", 0 }, { L"892970", L"valheim.exe", 0 }, { L"1623730", L"", 0 }, { L"108600", L"ProjectZomboid64.exe", 0 },
    { L"251570", L"7DaysToDie.exe", 0 }, { L"648800", L"", 0 }, { L"1326470", L"", 0 }, { L"242760", L"", 0 }, { L"322330", L"bin64\\dontstarve_steam_x64.exe", 0 },
    { L"304930", L"", 0 }, { L"739630", L"", 0 }, { L"1966720", L"", 0 }, { L"2881650", L"", 0 }, { L"3241660", L"", 0 }, { L"3527290", L"", 0 }, { L"548430", L"", 0 },
    { L"553850", L"bin\\helldivers2.exe", 0 }, { L"1172620", L"", 0 }, { L"4000", L"gmod.exe", 0 }, { L"550", L"left4dead2.exe", 0 }, { L"218620", L"payday2_win32_release.exe", 0 },
    { L"1272080", L"", 0 }, { L"438100", L"VRChat.exe", 0 }, { L"1533390", L"", 0 }, { L"1426210", L"", 0 }, { L"2001120", L"", 0 },
    // ролевые и онлайн-миры
    { L"230410", L"Warframe.x64.exe", 0 }, { L"306130", L"", 0 }, { L"1063730", L"", 0 }, { L"1599340", L"", 0 }, { L"238960", L"PathOfExileSteam.exe", 0 }, { L"2694490", L"PathOfExileSteam.exe", 0 },
    { L"1086940", L"bin\\bg3.exe", 0 }, { L"1245620", L"Game\\eldenring.exe", 0 }, { L"374320", L"Game\\DarkSoulsIII.exe", 0 }, { L"814380", L"sekiro.exe", 0 },
    { L"582010", L"MonsterHunterWorld.exe", 0 }, { L"2246340", L"MonsterHunterWilds.exe", 0 }, { L"2358720", L"", 0 },
    // одиночные
    { L"271590", L"GTA5.exe", GCFG_GTA5 }, { L"3240220", L"GTA5_Enhanced.exe", GCFG_GTA5 }, { L"1174180", L"RDR2.exe", 0 }, { L"1091500", L"bin\\x64\\Cyberpunk2077.exe", 0 },
    { L"292030", L"bin\\x64_dx12\\witcher3.exe", 0 }, { L"990080", L"", 0 }, { L"1593500", L"GoW.exe", 0 }, { L"1817070", L"Spider-Man.exe", 0 }, { L"2050650", L"re4.exe", 0 },
    { L"489830", L"SkyrimSE.exe", 0 }, { L"377160", L"Fallout4.exe", 0 }, { L"1716740", L"Starfield.exe", 0 }, { L"1643320", L"", 0 }, { L"264710", L"", 0 }, { L"620", L"portal2.exe", 0 },
    { L"367520", L"", 0 }, { L"1030300", L"", 0 }, { L"1145350", L"", 0 }, { L"1145360", L"", 0 }, { L"1794680", L"", 0 }, { L"105600", L"Terraria.exe", 0 }, { L"413150", L"Stardew Valley.exe", 0 },
    // гонки, симуляторы, стройка
    { L"1551360", L"ForzaHorizon5.exe", 0 }, { L"284160", L"Bin64\\BeamNG.drive.x64.exe", 0 }, { L"244210", L"acs.exe", 0 }, { L"805550", L"", 0 },
    { L"227300", L"bin\\win_x64\\eurotrucks2.exe", 0 }, { L"270880", L"bin\\win_x64\\amtrucks.exe", 0 }, { L"526870", L"", 0 }, { L"427520", L"bin\\x64\\factorio.exe", 0 }, { L"294100", L"RimWorldWin64.exe", 0 },
};
int SteamCatalogCount() { return (int)(sizeof STEAM_GAMES / sizeof *STEAM_GAMES); }
// не игры: общие библиотеки, SteamVR, Wallpaper Engine, Blender, среды Linux/Proton
static const wchar_t* STEAM_SKIP[] = { L"228980", L"250820", L"431960", L"365670", L"1070560", L"1391110", L"1628350", L"1493710" };

// ============================================================ поиск exe игры
static bool IsHelperExe(const std::wstring& name) {   // лаунчеры, античиты, установщики — не сама игра
    std::wstring n = LowerS(name);
    for (auto w : { L"crash", L"unins", L"setup", L"install", L"redist", L"launcher", L"easyanticheat", L"battleye", L"beservice", L"_be.exe", L"_eac", L"dotnet", L"vc_",
                    L"dxwebsetup", L"start_protected", L"bootstrapper", L"report", L"helper", L"updater", L"cefprocess", L"webhelper", L"server", L"unrealeditor" })
        if (n.find(w) != std::wstring::npos) return true;
    return false;
}
// игра на Unity (Game.exe + Game_Data) или Unreal (<Проект>\Binaries\Win64\*-Shipping.exe)
static std::wstring FindEngineExe(const std::wstring& dir, int depth = 1) {
    auto ls = ListDir(dir);
    for (auto& f : ls) if (!f.dir && IsExe(f.name) && !IsHelperExe(f.name) && DirExists(dir + L"\\" + f.name.substr(0, f.name.size() - 4) + L"_Data")) return dir + L"\\" + f.name;
    for (auto& d : ls) {
        if (!d.dir || IEq(d.name, L"Engine")) continue;
        std::wstring b = dir + L"\\" + d.name + L"\\Binaries\\Win64";
        for (auto& f : ListDir(b)) if (!f.dir && IsExe(f.name) && !IsHelperExe(f.name) && LowerS(f.name).find(L"-shipping.exe") != std::wstring::npos) return b + L"\\" + f.name;
    }
    if (depth > 0) for (auto& d : ls) if (d.dir && !IEq(d.name, L"Engine")) { auto r = FindEngineExe(dir + L"\\" + d.name, depth - 1); if (!r.empty()) return r; }
    return L"";
}
static void BiggestExe(const std::wstring& dir, int depth, std::wstring& best, uint64_t& size) {
    if (size > (2u << 20)) return;   // крупный exe уже найден ближе к корню — глубже обычно утилиты
    auto ls = ListDir(dir);
    for (auto& f : ls) if (!f.dir && IsExe(f.name) && !IsHelperExe(f.name) && f.size > size) { size = f.size; best = dir + L"\\" + f.name; }
    for (auto& f : ls) {
        if (f.dir) { if (depth > 0) BiggestExe(dir + L"\\" + f.name, depth - 1, best, size); }
    }
}
static std::wstring FindExeNamed(const std::wstring& dir, const std::wstring& exe, int depth) {
    if (FileExists(dir + L"\\" + exe)) return dir + L"\\" + exe;
    if (depth > 0) for (auto& f : ListDir(dir)) if (f.dir) { auto r = FindExeNamed(dir + L"\\" + f.name, exe, depth - 1); if (!r.empty()) return r; }
    return L"";
}

// ============================================================ игры, добавленные вручную
// HKCU\Software\PCOptimizer\Games: имя значения — путь к exe, значение — название
static const wchar_t* CUSTOM_KEY = L"Software\\PCOptimizer\\Games";
std::wstring PickGameExe(HWND owner) {
    wchar_t file[1024] = L"";
    OPENFILENAMEW of{ sizeof of };
    of.hwndOwner = owner;
    of.lpstrTitle = L"Выберите exe-файл игры";
    of.lpstrFilter = L"Программа игры (*.exe)\0*.exe\0";
    of.lpstrFile = file; of.nMaxFile = 1024;
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    return GetOpenFileNameW(&of) ? file : L"";
}
bool AddCustomGame(const std::wstring& exe, std::wstring& err) {
    std::wstring win = LowerS(ExpandEnv(L"%WINDIR%\\")), low = LowerS(exe);
    if (!FileExists(exe) || !IsExe(exe)) { err = L"Нужен exe-файл игры"; return false; }
    if (low.compare(0, win.size(), win) == 0) { err = L"Системные программы Windows добавлять нельзя"; return false; }
    if (IEq(NameOf(exe), L"javaw.exe") || IEq(NameOf(exe), L"java.exe")) { err = L"Это общий процесс Java — он нужен не только игре"; return false; }
    std::wstring n = NameOf(exe); n = n.substr(0, n.size() - 4);
    size_t k = LowerS(n).find(L"-win64-shipping"); if (k != std::wstring::npos && k > 0) n = n.substr(0, k);
    if (!RegWriteSz(HKEY_CURRENT_USER, CUSTOM_KEY, exe, n)) { err = L"Не удалось сохранить игру"; return false; }
    return true;
}
void RemoveCustomGame(const std::wstring& exe) { RegDeleteKeyValueW(HKEY_CURRENT_USER, CUSTOM_KEY, exe.c_str()); }

// ============================================================ поиск игр
std::vector<GameInfo> DetectGames() {
    std::vector<GameInfo> out;
    std::set<std::wstring> seenExe, seenKey;
    auto add = [&](GameInfo g) {
        std::wstring k = LowerS(g.exe);
        if (seenKey.count(g.key) || (!k.empty() && seenExe.count(k)) || out.size() >= 1000) return;
        if (!k.empty()) seenExe.insert(k);
        seenKey.insert(g.key);
        // графика для Unreal Engine: папку настроек выводим из папки проекта
        size_t b = k.find(L"\\binaries\\win64\\");
        if (g.cfg == GCFG_NONE && b != std::wstring::npos && !IEq(NameOf(g.exe), L"VALORANT-Win64-Shipping.exe")) {
            std::wstring root = g.exe.substr(0, b);
            g.cfg = GCFG_UE; g.cfgDirs = { root + L"\\Saved\\Config", ExpandEnv(L"%LOCALAPPDATA%\\") + NameOf(root) + L"\\Saved\\Config" };
        }
        out.push_back(g);
    };
    // --- Steam: каталог + любые игры на Unity и Unreal Engine
    for (auto& lib : SteamLibraries())
        for (auto& f : ListDir(lib + L"\\steamapps")) {
            if (f.dir || f.name.size() < 17 || f.name.compare(0, 12, L"appmanifest_")) continue;
            std::wstring id = f.name.substr(12, f.name.size() - 16);
            bool skip = false; for (auto s : STEAM_SKIP) if (id == s) skip = true;
            if (skip) continue;
            std::wstring acf = ReadText(lib + L"\\steamapps\\" + f.name), name = VdfValue(acf, L"name"), idir = VdfValue(acf, L"installdir");
            if (name.empty() || idir.empty()) continue;
            std::wstring dir = lib + L"\\steamapps\\common\\" + idir, exe;
            if (!DirExists(dir)) continue;
            const SteamGame* sg = nullptr; for (auto& s : STEAM_GAMES) if (id == s.appid) sg = &s;
            if (sg && *sg->exe && FileExists(dir + L"\\" + sg->exe)) exe = dir + L"\\" + sg->exe;
            if (exe.empty()) exe = FindEngineExe(dir);
            if (exe.empty() && sg) { uint64_t sz = 0; BiggestExe(dir, 3, exe, sz); }
            if (exe.empty()) continue;
            add({ L"steam." + id, name, L"Steam", dir, exe, sg ? sg->cfg : 0 });
        }
    // --- Epic Games
    std::wstring man = ExpandEnv(L"%ProgramData%\\Epic\\EpicGamesLauncher\\Data\\Manifests");
    for (auto& f : ListDir(man)) {
        if (f.dir || f.name.size() < 6 || !IEq(f.name.substr(f.name.size() - 5), L".item")) continue;
        std::wstring j = ReadText(man + L"\\" + f.name);
        std::wstring name = JsonValue(j, L"DisplayName"), dir = Unescape(JsonValue(j, L"InstallLocation")), launch = Unescape(JsonValue(j, L"LaunchExecutable"));
        if (name.empty() || dir.empty()) continue;
        std::wstring exe = dir + L"\\" + launch;
        int cfg = 0;
        if (IEq(NameOf(exe), L"UnrealEditor.exe")) continue;
        if (IEq(name, L"Fortnite")) { exe = dir + L"\\FortniteGame\\Binaries\\Win64\\FortniteClient-Win64-Shipping.exe"; cfg = GCFG_FORTNITE; }
        else if (IEq(NameOf(exe), L"RocketLeague.exe")) cfg = GCFG_ROCKET;
        else if (FileExists(dir + L"\\GTA5.exe")) { exe = dir + L"\\GTA5.exe"; cfg = GCFG_GTA5; }                       // Epic запускает PlayGTAV.exe
        else if (FileExists(dir + L"\\GTA5_Enhanced.exe")) { exe = dir + L"\\GTA5_Enhanced.exe"; cfg = GCFG_GTA5; }
        else { std::wstring e = FindEngineExe(dir); if (!e.empty()) exe = e; }                                          // лаунчер-обёртка → настоящий exe
        if (!FileExists(exe)) continue;
        add({ L"epic." + JsonValue(j, L"AppName"), name, L"Epic Games", dir, exe, cfg });
    }
    // --- Fortnite без манифеста Epic: ищем папку на всех дисках
    bool haveFn = false; for (auto& g : out) if (g.cfg == GCFG_FORTNITE) haveFn = true;
    if (!haveFn) {
        std::wstring dir, exe;
        for (auto& d : FixedDrives()) for (auto sub : { L"\\Fortnite", L"\\Epic Games\\Fortnite", L"\\EpicGames\\Fortnite", L"\\Epic\\Fortnite", L"\\Games\\Fortnite", L"\\Games\\Epic Games\\Fortnite",
                                                        L"\\Program Files\\Epic Games\\Fortnite", L"\\Program Files (x86)\\Epic Games\\Fortnite" }) {
            std::wstring e = d + sub + L"\\FortniteGame\\Binaries\\Win64\\FortniteClient-Win64-Shipping.exe";
            if (exe.empty() && FileExists(e)) { dir = d + sub; exe = e; }
        }
        if (!exe.empty() || FileExists(ExpandEnv(L"%LOCALAPPDATA%\\FortniteGame\\Saved\\Config\\WindowsClient\\GameUserSettings.ini")))
            add({ L"fortnite", L"Fortnite", L"Epic Games", dir, exe, GCFG_FORTNITE });
    }
    // --- Riot Games
    for (auto& drive : FixedDrives()) for (auto sub : { L"\\Riot Games", L"\\Games\\Riot Games" }) {
        std::wstring base = drive + sub;
        if (!DirExists(base)) continue;
        std::wstring v = base + L"\\VALORANT\\live\\ShooterGame\\Binaries\\Win64\\VALORANT-Win64-Shipping.exe";
        if (FileExists(v)) add({ L"riot.valorant", L"VALORANT", L"Riot Games", base + L"\\VALORANT", v, GCFG_VALORANT });
        std::wstring l = base + L"\\League of Legends\\Game\\League of Legends.exe";
        if (FileExists(l)) add({ L"riot.lol", L"League of Legends", L"Riot Games", base + L"\\League of Legends", l, GCFG_LOL });
    }
    // --- GOG
    const std::wstring GOG = L"SOFTWARE\\GOG.com\\Games";
    for (auto& k : SubkeysView(HKEY_LOCAL_MACHINE, GOG, KEY_WOW64_32KEY)) {
        std::wstring p = GOG + L"\\" + k, exe = RegSzView(HKEY_LOCAL_MACHINE, p, L"exe", KEY_WOW64_32KEY), name = RegSzView(HKEY_LOCAL_MACHINE, p, L"gameName", KEY_WOW64_32KEY);
        if (!name.empty() && FileExists(exe)) add({ L"gog." + k, name, L"GOG", RegSzView(HKEY_LOCAL_MACHINE, p, L"path", KEY_WOW64_32KEY), exe, 0 });
    }
    // --- HoYoverse
    struct Hoyo { const wchar_t* key; const wchar_t* name; const wchar_t* exe; };
    static const Hoyo HOYO[] = { { L"hk4e_global", L"Genshin Impact", L"GenshinImpact.exe" }, { L"hkrpg_global", L"Honkai: Star Rail", L"StarRail.exe" }, { L"nap_global", L"Zenless Zone Zero", L"ZenlessZoneZero.exe" } };
    for (auto& h : HOYO) {
        std::wstring dir = RegSzView(HKEY_CURRENT_USER, std::wstring(L"Software\\Cognosphere\\HYP\\1_0\\") + h.key, L"GameInstallPath", 0);
        if (!dir.empty() && FileExists(dir + L"\\" + h.exe)) add({ std::wstring(L"hoyo.") + h.key, h.name, L"HoYoPlay", dir, dir + L"\\" + h.exe, 0 });
    }
    // --- Battle.net, EA, Ubisoft и отдельные лаунчеры — по списку установленных программ
    struct Un { const wchar_t* title; const wchar_t* exe; const wchar_t* src; };
    static const Un UNI[] = {
        { L"Overwatch", L"Overwatch.exe", L"Battle.net" }, { L"Call of Duty", L"cod.exe", L"Battle.net" }, { L"Diablo IV", L"Diablo IV.exe", L"Battle.net" },
        { L"Diablo III", L"Diablo III64.exe", L"Battle.net" }, { L"World of Warcraft", L"Wow.exe", L"Battle.net" }, { L"Hearthstone", L"Hearthstone.exe", L"Battle.net" },
        { L"StarCraft II", L"SC2_x64.exe", L"Battle.net" }, { L"Apex Legends", L"r5apex_dx12.exe", L"EA app" }, { L"Battlefield 6", L"bf6.exe", L"EA app" },
        { L"Battlefield 2042", L"BF2042.exe", L"EA app" }, { L"Battlefield V", L"bfv.exe", L"EA app" }, { L"Battlefield 1", L"bf1.exe", L"EA app" }, { L"The Sims 4", L"TS4_x64.exe", L"EA app" },
        { L"Tom Clancy's Rainbow Six Siege", L"RainbowSix.exe", L"Ubisoft" }, { L"Escape from Tarkov", L"EscapeFromTarkov.exe", L"Battlestate" },
        { L"World of Tanks", L"WorldOfTanks.exe", L"Wargaming" }, { L"World of Warships", L"WorldOfWarships64.exe", L"Wargaming" }, { L"War Thunder", L"aces.exe", L"Gaijin" },
        { L"Wuthering Waves", L"Client-Win64-Shipping.exe", L"Kuro Games" }, { L"osu!", L"osu!.exe", L"osu!" },
    };
    struct RV { HKEY r; REGSAM v; };
    const std::wstring U = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall";
    const RV views[] = { { HKEY_LOCAL_MACHINE, KEY_WOW64_64KEY }, { HKEY_LOCAL_MACHINE, KEY_WOW64_32KEY }, { HKEY_CURRENT_USER, 0 } };
    for (auto& rv : views)
        for (auto& k : SubkeysView(rv.r, U, rv.v)) {
            if (k.compare(0, 9, L"Steam App") == 0) continue;   // игры Steam уже найдены выше
            std::wstring name = RegSzView(rv.r, U + L"\\" + k, L"DisplayName", rv.v); if (name.empty()) continue;
            std::wstring plain; for (wchar_t c : name) if (c != L'\x2122' && c != L'\xAE') plain += c;
            for (auto& u : UNI) {
                // «World of Tanks EU» → «World of Tanks»: сравниваем начало, решает наличие exe
                if (_wcsnicmp(plain.c_str(), u.title, wcslen(u.title))) continue;
                if (seenKey.count(L"app." + LowerS(u.title))) break;
                std::wstring dir = RegSzView(rv.r, U + L"\\" + k, L"InstallLocation", rv.v);
                if (!dir.empty() && dir[0] == L'"') dir.erase(0, 1);
                while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'"')) dir.pop_back();
                if (dir.size() < 4) continue;
                std::wstring exe = FindExeNamed(dir, u.exe, 3);
                if (!exe.empty()) { add({ L"app." + LowerS(u.title), u.title, u.src, dir, exe, IEq(u.title, L"Apex Legends") ? GCFG_APEX : 0 }); break; }
            }
        }
    // --- Roblox: папка версии меняется при каждом обновлении
    const std::wstring rbx = ExpandEnv(L"%LOCALAPPDATA%\\Roblox\\Versions\\");
    for (auto& d : ListDir(rbx.substr(0, rbx.size() - 1))) {
        std::wstring exe = rbx + d.name + L"\\RobloxPlayerBeta.exe";
        if (d.dir && FileExists(exe)) { add({ L"roblox", L"Roblox", L"Roblox", rbx + d.name, exe, 0 }); break; }
    }
    // --- Minecraft (Java) — только графический профиль, у Java общий javaw.exe
    if (FileExists(ExpandEnv(L"%APPDATA%\\.minecraft\\options.txt")))
        add({ L"minecraft", L"Minecraft (Java)", L"Mojang", ExpandEnv(L"%APPDATA%\\.minecraft"), L"", GCFG_MINECRAFT });
    // --- добавленные вручную
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, CUSTOM_KEY, 0, KEY_READ, &k) == ERROR_SUCCESS) {
        for (DWORD i = 0;; i++) {
            wchar_t n[1024], v[512]{}; DWORD nc = 1024, vc = sizeof v - 2, t = 0;
            if (RegEnumValueW(k, i, n, &nc, nullptr, &t, (BYTE*)v, &vc) != ERROR_SUCCESS) break;
            if (t != REG_SZ || !FileExists(n)) continue;
            GameInfo g{ L"custom." + LowerS(n), v, L"Добавлено вами", DirOf(n), n, IEq(NameOf(n), L"FortniteClient-Win64-Shipping.exe") ? GCFG_FORTNITE : IEq(NameOf(n), L"VALORANT-Win64-Shipping.exe") ? GCFG_VALORANT : 0 };
            g.custom = true; add(g);
        }
        RegCloseKey(k);
    }
    // Fortnite указали вручную — запись без exe больше не нужна
    int fn = 0; for (auto& g : out) if (g.cfg == GCFG_FORTNITE && !g.exe.empty()) fn++;
    if (fn) for (size_t i = out.size(); i-- > 0;) if (out[i].cfg == GCFG_FORTNITE && out[i].exe.empty()) out.erase(out.begin() + i);
    // сначала Fortnite, затем игры с графическим профилем, затем остальные
    auto rank = [](const GameInfo& g) { return g.cfg == GCFG_FORTNITE ? 0 : g.cfg != GCFG_NONE && g.cfg != GCFG_UE ? 1 : 2; };
    std::stable_sort(out.begin(), out.end(), [&](const GameInfo& a, const GameInfo& b) { return rank(a) < rank(b); });
    return out;
}

// ============================================================ буст для отдельной игры
static std::vector<Tweak> g_gameTweaks;
std::vector<Tweak>& GameTweaks() { return g_gameTweaks; }

static std::vector<RegOp> BoostOps(const GameInfo& g) {
    std::vector<RegOp> r;
    std::vector<std::wstring> exes = { g.exe };
    // игры с двумя exe (DirectX 11 и 12): ускоряем оба — запуститься может любой
    static const wchar_t* PAIRS[][2] = { { L"r5apex.exe", L"r5apex_dx12.exe" }, { L"bg3.exe", L"bg3_dx11.exe" }, { L"gmod.exe", L"gmod_win64.exe" } };
    for (auto& p : PAIRS) for (int i = 0; i < 2; i++)
        if (IEq(NameOf(g.exe), p[i]) && FileExists(DirOf(g.exe) + L"\\" + p[1 - i])) exes.push_back(DirOf(g.exe) + L"\\" + p[1 - i]);
    for (auto& e : exes) {
        // высокий приоритет процессора для процесса игры
        r.push_back(RDx(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Image File Execution Options\\" + NameOf(e) + L"\\PerfOptions", L"CpuPriorityClass", 3));
        // «Высокая производительность» в Параметры → Дисплей → Графика (важно для ноутбуков с двумя видеокартами)
        r.push_back(RSx(HKEY_CURRENT_USER, L"Software\\Microsoft\\DirectX\\UserGpuPreferences", e, L"GpuPreference=2;"));
    }
    return r;
}
Tweak& GameBoostTweak(const GameInfo& g) {
    if (g_gameTweaks.capacity() < 2048) g_gameTweaks.reserve(2048);   // ссылки на элементы не должны «уезжать»
    for (auto& t : g_gameTweaks) if (t.id == L"game." + g.key) {
        if (t.reg.size() > 1 && !IEq(t.reg[1].name, g.exe)) t.reg = BoostOps(g);   // игра переехала или обновилась (Roblox)
        return t;
    }
    Tweak t;
    t.id = L"game." + g.key; t.title = L"Игровой буст: " + g.name; t.cat = CAT_GAMES;
    t.reg = BoostOps(g);
    g_gameTweaks.push_back(t);
    return g_gameTweaks.back();
}

// ============================================================ графические профили «Максимум FPS»
static std::wstring DocsDir() {
    PWSTR p = nullptr; std::wstring r;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &p))) r = p;
    if (p) CoTaskMemFree(p);
    return r;
}
static int CountSg(const std::wstring& t) {   // группы качества Unreal, кроме разрешения рендера
    int n = 0;
    for (size_t p = 0; (p = t.find(L"\nsg.", p)) != std::wstring::npos; p += 4) if (t.compare(p, 14, L"\nsg.Resolution")) n++;
    return n;
}
static std::vector<std::wstring> CfgFiles(const GameInfo& g) {
    std::vector<std::wstring> r;
    switch (g.cfg) {
    case GCFG_MINECRAFT: r.push_back(ExpandEnv(L"%APPDATA%\\.minecraft\\options.txt")); break;
    case GCFG_APEX: r.push_back(ExpandEnv(L"%USERPROFILE%\\Saved Games\\Respawn\\Apex\\local\\videoconfig.txt")); break;
    case GCFG_GTA5: r.push_back(DocsDir() + (IEq(NameOf(g.exe), L"GTA5_Enhanced.exe") ? L"\\Rockstar Games\\GTAV Enhanced\\settings.xml" : L"\\Rockstar Games\\GTA V\\settings.xml")); break;
    case GCFG_ROCKET: r.push_back(DocsDir() + L"\\My Games\\Rocket League\\TAGame\\Config\\TASystemSettings.ini"); break;
    case GCFG_LOL: r.push_back(g.dir + L"\\Config\\game.cfg"); break;
    case GCFG_CS2:
        for (auto& d : ListDir(SteamPath() + L"\\userdata")) if (d.dir) r.push_back(SteamPath() + L"\\userdata\\" + d.name + L"\\730\\local\\cfg\\cs2_video.txt");
        break;
    case GCFG_UE:
        for (auto& b : g.cfgDirs) {
            for (auto s : { L"Windows", L"WindowsNoEditor", L"WindowsClient" }) {
                std::wstring f = b + L"\\" + s + L"\\GameUserSettings.ini";
                if (FileExists(f) && CountSg(ReadText(f)) >= 3) r.push_back(f);   // есть стандартные группы качества
            }
            if (!r.empty()) break;
        }
        break;
    }
    std::vector<std::wstring> ok; for (auto& f : r) if (FileExists(f)) ok.push_back(f);
    return ok;
}

static bool WriteText(const std::wstring& path, const std::wstring& text, bool bom) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc); if (!f) return false;
    std::string u = (bom ? "\xEF\xBB\xBF" : "") + ToUtf8(text); f.write(u.data(), u.size()); f.close(); return !f.fail();
}

// значение меняется, только если ключ уже есть в файле; onlyLower — число можно только уменьшить
struct KV { const wchar_t* key; const wchar_t* val; bool onlyLower; };
static bool KeepOld(const std::wstring& old, const KV& kv) { return IEq(old, kv.val) || (kv.onlyLower && _wtof(old.c_str()) <= _wtof(kv.val)); }

// INI: «ключ=значение», при необходимости — только внутри секции
static int EditIni(std::wstring& text, const std::vector<KV>& vals, const std::wstring& section = L"") {
    int n = 0; size_t p = 0; std::wstring sec;
    while (p < text.size()) {
        size_t e = text.find(L'\n', p); if (e == std::wstring::npos) e = text.size();
        std::wstring line = text.substr(p, e - p); bool cr = !line.empty() && line.back() == L'\r'; if (cr) line.pop_back();
        if (!line.empty() && line[0] == L'[') sec = line;
        size_t q = line.find(L'=');
        if (q != std::wstring::npos && (section.empty() || IEq(sec, section)))
            for (auto& kv : vals) {
                if (!IEq(line.substr(0, q), kv.key)) continue;
                if (KeepOld(line.substr(q + 1), kv)) break;
                std::wstring nl = line.substr(0, q + 1) + kv.val + (cr ? L"\r" : L"");
                text.replace(p, e - p, nl); e = p + nl.size(); n++; break;
            }
        p = e + 1;
    }
    return n;
}
// GTA V: <Ключ value="…" />
static int EditGta(std::wstring& text, const std::vector<KV>& vals) {
    int n = 0;
    for (auto& kv : vals) {
        std::wstring tag = std::wstring(L"<") + kv.key + L" value=\"";
        size_t a = text.find(tag); if (a == std::wstring::npos) continue;
        a += tag.size(); size_t b = text.find(L'"', a); if (b == std::wstring::npos) continue;
        if (KeepOld(text.substr(a, b - a), kv)) continue;
        text.replace(a, b - a, kv.val); n++;
    }
    return n;
}
// VDF (CS2, Apex): меняем только уже существующие ключи — неизвестные игра не увидит
static int EditVdf(std::wstring& text, const std::map<std::wstring, std::wstring>& vals) {
    int n = 0; size_t p = 0;
    while (p < text.size()) {
        size_t e = text.find(L'\n', p); if (e == std::wstring::npos) e = text.size();
        std::wstring line = text.substr(p, e - p);
        size_t a = line.find(L'"'), b = a == std::wstring::npos ? a : line.find(L'"', a + 1);
        if (b != std::wstring::npos) {
            auto it = vals.find(line.substr(a + 1, b - a - 1));
            size_t c = line.find(L'"', b + 1), d = c == std::wstring::npos ? c : line.find(L'"', c + 1);
            if (it != vals.end() && d != std::wstring::npos && line.substr(c + 1, d - c - 1) != it->second) {
                line = line.substr(0, c + 1) + it->second + line.substr(d);
                text.replace(p, e - p, line); e = p + line.size(); n++;
            }
        }
        p = e + 1;
    }
    return n;
}
// options.txt Minecraft: «ключ:значение»
static int EditMinecraft(std::wstring& text) {
    std::map<std::wstring, std::wstring> v = {
        { L"graphicsMode", L"0" }, { L"particles", L"2" }, { L"enableVsync", L"false" }, { L"maxFps", L"260" }, { L"entityShadows", L"false" },
        { L"renderClouds", L"\"false\"" }, { L"ao", L"false" }, { L"biomeBlendRadius", L"0" }, { L"mipmapLevels", L"0" }, { L"entityDistanceScaling", L"0.5" },
    };
    int n = 0; size_t p = 0;
    while (p < text.size()) {
        size_t e = text.find(L'\n', p); if (e == std::wstring::npos) e = text.size();
        std::wstring line = text.substr(p, e - p);
        bool cr = !line.empty() && line.back() == L'\r'; if (cr) line.pop_back();
        size_t c = line.find(L':');
        if (c != std::wstring::npos) {
            std::wstring k = line.substr(0, c), val = line.substr(c + 1), nv;
            auto it = v.find(k);
            if (it != v.end()) nv = it->second;
            if ((k == L"renderDistance" && _wtoi(val.c_str()) > 8)) nv = L"8";          // дальность только уменьшаем
            if ((k == L"simulationDistance" && _wtoi(val.c_str()) > 6)) nv = L"6";
            if (!nv.empty() && nv != val) {
                std::wstring nl = k + L":" + nv + (cr ? L"\r" : L"");
                text.replace(p, e - p, nl); e = p + nl.size(); n++;
            }
        }
        p = e + 1;
    }
    return n;
}

// правка текста настроек; возвращает число изменённых параметров
static int EditCfg(int cfg, std::wstring& t) {
    switch (cfg) {
    case GCFG_MINECRAFT: return EditMinecraft(t);
    case GCFG_CS2: return EditVdf(t, {
        { L"setting.mat_vsync", L"0" }, { L"setting.shaderquality", L"0" }, { L"setting.r_texturefilteringquality", L"0" }, { L"setting.msaa_samples", L"0" },
        { L"setting.r_csgo_cmaa_enable", L"0" }, { L"setting.videocfg_shadow_quality", L"0" }, { L"setting.videocfg_texture_detail", L"0" },
        { L"setting.videocfg_particle_detail", L"0" }, { L"setting.videocfg_ao_detail", L"0" }, { L"setting.videocfg_fsr_detail", L"0" },
        { L"setting.videocfg_parallax_detail", L"0" }, { L"setting.r_low_latency", L"1" } });
    case GCFG_APEX: return EditVdf(t, {
        { L"setting.mat_vsync_mode", L"0" }, { L"setting.mat_antialias_mode", L"0" }, { L"setting.csm_enabled", L"0" }, { L"setting.shadow_enable", L"0" },
        { L"setting.ssao_enabled", L"0" }, { L"setting.volumetric_lighting", L"0" }, { L"setting.r_particle_low_res_enable", L"1" },
        { L"setting.particle_cpu_level", L"0" }, { L"setting.cl_ragdoll_maxcount", L"0" }, { L"setting.mat_depthfeather_enable", L"0" } });
    case GCFG_GTA5: return EditGta(t, {
        { L"Tessellation", L"0", true }, { L"ShadowQuality", L"1", true }, { L"ReflectionQuality", L"0", true }, { L"ReflectionMSAA", L"0", true }, { L"SSAO", L"0", true },
        { L"MSAA", L"0", true }, { L"ParticleQuality", L"0", true }, { L"WaterQuality", L"0", true }, { L"GrassQuality", L"0", true }, { L"ShaderQuality", L"0", true },
        { L"Shadow_SoftShadows", L"0", true }, { L"UltraShadows_Enabled", L"false" }, { L"Shadow_ParticleShadows", L"false" }, { L"Shadow_LongShadows", L"false" },
        { L"TXAA_Enabled", L"false" }, { L"PostFX", L"0", true }, { L"DoF", L"false" }, { L"HdStreamingInFlight", L"false" }, { L"MaxLodScale", L"0.000000", true }, { L"VSync", L"0", true } });
    case GCFG_ROCKET: return EditIni(t, {
        { L"DynamicShadows", L"False" }, { L"AmbientOcclusion", L"False" }, { L"Bloom", L"False" }, { L"MotionBlur", L"False" }, { L"DepthOfField", L"False" }, { L"UseVsync", L"False" } }, L"[SystemSettings]");
    case GCFG_LOL: return EditIni(t, {
        { L"ShadowQuality", L"0", true }, { L"EffectsQuality", L"0", true }, { L"EnvironmentQuality", L"0", true }, { L"WaitForVerticalSync", L"0", true } }, L"[Performance]");
    case GCFG_UE: return EditIni(t, {   // те же уровни, что в меню игры; разрешение рендера не трогаем
        { L"sg.ViewDistanceQuality", L"1", true }, { L"sg.AntiAliasingQuality", L"0", true }, { L"sg.ShadowQuality", L"0", true }, { L"sg.GlobalIlluminationQuality", L"0", true },
        { L"sg.ReflectionQuality", L"0", true }, { L"sg.PostProcessQuality", L"0", true }, { L"sg.TextureQuality", L"1", true }, { L"sg.EffectsQuality", L"0", true },
        { L"sg.FoliageQuality", L"0", true }, { L"sg.ShadingQuality", L"0", true }, { L"sg.LandscapeQuality", L"0", true },
        { L"bUseVSync", L"False" }, { L"bMotionBlur", L"False" }, { L"bMotionBlurEnabled", L"False" } });
    }
    return 0;
}
// Можно ли безопасно переписать файл: UTF-8 без потерь (иначе русские буквы в ANSI/UTF-16 испортятся)
static bool SafeText(const std::wstring& path, std::wstring& text, bool& bom) {
    std::string raw = ReadBytes(path); bom = HasBom8(raw);
    std::string body = bom ? raw.substr(3) : raw;
    text = FromUtf8(body);
    return !body.empty() && body.find('\0') == std::string::npos && ToUtf8(text) == body;
}
std::wstring GameCfgDryRun(const GameInfo& g) {   // для самотеста: ничего не записывает
    std::wstring r;
    for (auto& f : CfgFiles(g)) {
        std::wstring t; bool bom = false; bool safe = SafeText(f, t, bom);
        size_t was = t.size(); int n = EditCfg(g.cfg, t), again = EditCfg(g.cfg, t);
        r += Fmt(L" [%s: безопасно=%d, изменится %d, повторно %d, длина %d→%d]", NameOf(f).c_str(), safe, n, again, (int)was, (int)t.size());
    }
    return r;
}

bool GameCfgAvailable(const GameInfo& g) { return !CfgFiles(g).empty(); }
bool GameCfgApplied(const GameInfo& g) {
    for (auto& x : CfgFiles(g)) if (FileExists(x + L".pcoptimizer.bak")) return true;
    return false;
}
static bool GameRunning(const GameInfo& g) {
    if (g.cfg == GCFG_MINECRAFT) return ProcessRunning(L"javaw.exe");
    if (g.cfg == GCFG_APEX) return ProcessRunning(L"r5apex.exe") || ProcessRunning(L"r5apex_dx12.exe");
    return !g.exe.empty() && ProcessRunning(NameOf(g.exe).c_str());
}
bool GameCfgApply(const GameInfo& g, std::wstring& err) {
    if (GameRunning(g)) { err = L"Закройте " + g.name + L" — игра перезапишет настройки при выходе"; return false; }
    auto files = CfgFiles(g);
    if (files.empty()) { err = L"Файл настроек не найден — запустите игру хотя бы раз"; return false; }
    int total = 0, unsafe = 0;
    for (auto& f : files) {
        std::wstring t; bool bom = false;
        if (!SafeText(f, t, bom)) { unsafe++; continue; }
        int n = EditCfg(g.cfg, t); if (!n) continue;
        std::wstring bak = f + L".pcoptimizer.bak";
        bool had = FileExists(bak);   // исходный файл сохраняем один раз
        if (!had && !CopyFileW(f.c_str(), bak.c_str(), TRUE)) { err = L"Не удалось сохранить копию настроек — файл не изменён"; return false; }
        if (!WriteText(f, t, bom)) {
            if (!had) { CopyFileW(bak.c_str(), f.c_str(), FALSE); DeleteFileW(bak.c_str()); }
            err = L"Не удалось записать " + NameOf(f) + L" (возможно, он «только для чтения»)"; return false;
        }
        total += n;
    }
    if (!total) { err = unsafe ? L"Файл настроек в незнакомой кодировке — не меняю" : L"Менять нечего: эти настройки уже минимальные"; return false; }
    return true;
}
bool GameCfgRestore(const GameInfo& g, std::wstring& err) {
    if (GameRunning(g)) { err = L"Закройте " + g.name; return false; }
    int n = 0;
    for (auto& f : CfgFiles(g)) {
        std::wstring bak = f + L".pcoptimizer.bak";
        if (FileExists(bak) && CopyFileW(bak.c_str(), f.c_str(), FALSE)) { DeleteFileW(bak.c_str()); n++; }
    }
    if (!n) { err = L"Копии исходных настроек нет"; return false; }
    return true;
}
