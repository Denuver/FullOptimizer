#include "app.h"
#include <fstream>
#include <sstream>
#include <map>
#include <set>
#include <cwctype>

// ============================================================ поиск игр
static bool FileExists(const std::wstring& p) { DWORD a = GetFileAttributesW(p.c_str()); return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY); }
static bool DirExists(const std::wstring& p) { DWORD a = GetFileAttributesW(p.c_str()); return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY); }
static std::wstring ReadText(const std::wstring& path) {
    std::ifstream f(path, std::ios::binary); if (!f) return L"";
    std::stringstream ss; ss << f.rdbuf(); std::string s = ss.str();
    if (s.size() >= 3 && (BYTE)s[0] == 0xEF && (BYTE)s[1] == 0xBB && (BYTE)s[2] == 0xBF) s = s.substr(3);
    return FromUtf8(s);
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

std::wstring SteamPath() {
    std::wstring s;
    RegReadSz(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", s);
    return Unescape(s);
}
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

struct SteamGame { const wchar_t* appid; const wchar_t* name; const wchar_t* exe; int cfg; };
static const SteamGame STEAM_GAMES[] = {
    { L"730", L"Counter-Strike 2", L"game\\bin\\win64\\cs2.exe", GCFG_CS2 },
    { L"570", L"Dota 2", L"game\\bin\\win64\\dota2.exe", 0 },
    { L"1172470", L"Apex Legends", L"r5apex.exe", GCFG_APEX },
    { L"271590", L"GTA V", L"GTA5.exe", 0 },
    { L"3240220", L"GTA V Enhanced", L"GTA5_Enhanced.exe", 0 },
    { L"252490", L"Rust", L"RustClient.exe", 0 },
    { L"578080", L"PUBG: Battlegrounds", L"TslGame\\Binaries\\Win64\\TslGame.exe", 0 },
    { L"2357570", L"Overwatch 2", L"Overwatch.exe", 0 },
    { L"1422450", L"Deadlock", L"game\\bin\\win64\\project8.exe", 0 },
    { L"359550", L"Rainbow Six Siege", L"RainbowSix.exe", 0 },
    { L"2767030", L"Marvel Rivals", L"MarvelGame\\Binaries\\Win64\\Marvel-Win64-Shipping.exe", 0 },
    { L"1938090", L"Call of Duty", L"cod.exe", 0 },
    { L"440", L"Team Fortress 2", L"tf_win64.exe", 0 },
    { L"1085660", L"Destiny 2", L"destiny2.exe", 0 },
    { L"381210", L"Dead by Daylight", L"DeadByDaylight\\Binaries\\Win64\\DeadByDaylight-Win64-Shipping.exe", 0 },
    { L"1086940", L"Baldur's Gate 3", L"bin\\bg3.exe", 0 },
    { L"1245620", L"Elden Ring", L"Game\\eldenring.exe", 0 },
    { L"230410", L"Warframe", L"Warframe.x64.exe", 0 },
    { L"252950", L"Rocket League", L"Binaries\\Win64\\RocketLeague.exe", 0 },
    { L"892970", L"Valheim", L"valheim.exe", 0 },
    { L"105600", L"Terraria", L"Terraria.exe", 0 },
    { L"1623730", L"Palworld", L"Palworld.exe", 0 },
    { L"553850", L"Helldivers 2", L"bin\\helldivers2.exe", 0 },
    { L"2073850", L"The Finals", L"Discovery.exe", 0 },
};

std::vector<GameInfo> DetectGames() {
    std::vector<GameInfo> out;
    std::set<std::wstring> seenExe;
    auto add = [&](GameInfo g) {
        std::wstring k = g.exe; for (auto& c : k) c = towlower(c);
        if (!g.exe.empty() && seenExe.count(k)) return;
        if (!g.exe.empty()) seenExe.insert(k);
        out.push_back(g);
    };
    // Steam
    for (auto& lib : SteamLibraries())
        for (auto& sg : STEAM_GAMES) {
            std::wstring acf = ReadText(lib + L"\\steamapps\\appmanifest_" + sg.appid + L".acf");
            if (acf.empty()) continue;
            std::wstring dir = lib + L"\\steamapps\\common\\" + VdfValue(acf, L"installdir");
            std::wstring exe = dir + L"\\" + sg.exe;
            if (!FileExists(exe)) continue;
            add({ std::wstring(L"steam.") + sg.appid, sg.name, L"Steam", dir, exe, sg.cfg });
        }
    // Epic Games
    std::wstring man = ExpandEnv(L"%ProgramData%\\Epic\\EpicGamesLauncher\\Data\\Manifests");
    WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW((man + L"\\*.item").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            std::wstring j = ReadText(man + L"\\" + fd.cFileName);
            std::wstring name = JsonValue(j, L"DisplayName"), dir = Unescape(JsonValue(j, L"InstallLocation")), launch = Unescape(JsonValue(j, L"LaunchExecutable"));
            if (name.empty() || dir.empty()) continue;
            std::wstring exe = dir + L"\\" + launch;
            int cfg = 0;
            if (IEq(name, L"Fortnite")) { exe = dir + L"\\FortniteGame\\Binaries\\Win64\\FortniteClient-Win64-Shipping.exe"; cfg = GCFG_FORTNITE; }
            if (!FileExists(exe)) continue;
            add({ L"epic." + JsonValue(j, L"AppName"), name, L"Epic Games", dir, exe, cfg });
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    // Fortnite без манифеста (найден по файлу настроек)
    bool haveFn = false; for (auto& g : out) if (g.cfg == GCFG_FORTNITE) haveFn = true;
    if (!haveFn && FileExists(ExpandEnv(L"%LOCALAPPDATA%\\FortniteGame\\Saved\\Config\\WindowsClient\\GameUserSettings.ini"))) {
        std::wstring dir, exe;   // ищем папку игры в стандартных местах Epic Games
        for (auto base : { L"C:\\Program Files\\Epic Games", L"D:\\Epic Games", L"E:\\Epic Games", L"D:\\Program Files\\Epic Games", L"C:\\Epic Games" }) {
            std::wstring e = std::wstring(base) + L"\\Fortnite\\FortniteGame\\Binaries\\Win64\\FortniteClient-Win64-Shipping.exe";
            if (FileExists(e)) { dir = std::wstring(base) + L"\\Fortnite"; exe = e; break; }
        }
        add({ L"fortnite", L"Fortnite", L"Epic Games", dir, exe, GCFG_FORTNITE });
    }
    // Riot Games
    for (auto drive : { L"C:", L"D:", L"E:" }) {
        std::wstring base = std::wstring(drive) + L"\\Riot Games";
        if (!DirExists(base)) continue;
        std::wstring v = base + L"\\VALORANT\\live\\ShooterGame\\Binaries\\Win64\\VALORANT-Win64-Shipping.exe";
        if (FileExists(v)) add({ L"riot.valorant", L"VALORANT", L"Riot Games", base + L"\\VALORANT", v, 0 });
        std::wstring l = base + L"\\League of Legends\\Game\\League of Legends.exe";
        if (FileExists(l)) add({ L"riot.lol", L"League of Legends", L"Riot Games", base + L"\\League of Legends", l, 0 });
    }
    // Minecraft (Java) — только графический профиль, у Java общий javaw.exe
    if (FileExists(ExpandEnv(L"%APPDATA%\\.minecraft\\options.txt")))
        add({ L"minecraft", L"Minecraft (Java)", L"Mojang", ExpandEnv(L"%APPDATA%\\.minecraft"), L"", GCFG_MINECRAFT });
    return out;
}

// ============================================================ буст для отдельной игры
static std::vector<Tweak> g_gameTweaks;
std::vector<Tweak>& GameTweaks() { return g_gameTweaks; }

Tweak& GameBoostTweak(const GameInfo& g) {
    if (g_gameTweaks.capacity() < 256) g_gameTweaks.reserve(256);   // ссылки на элементы не должны «уезжать»
    for (auto& t : g_gameTweaks) if (t.id == L"game." + g.key) return t;
    Tweak t;
    t.id = L"game." + g.key; t.title = L"Игровой буст: " + g.name; t.cat = CAT_GAMES;
    std::wstring exeName = g.exe.substr(g.exe.find_last_of(L'\\') + 1);
    t.reg = {
        // высокий приоритет процессора для процесса игры
        RDx(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Image File Execution Options\\" + exeName + L"\\PerfOptions", L"CpuPriorityClass", 3),
        // «Высокая производительность» в Параметры → Дисплей → Графика (важно для ноутбуков с двумя видеокартами)
        RSx(HKEY_CURRENT_USER, L"Software\\Microsoft\\DirectX\\UserGpuPreferences", g.exe, L"GpuPreference=2;"),
    };
    g_gameTweaks.push_back(t);
    return g_gameTweaks.back();
}

// ============================================================ графические профили «Максимум FPS»
static bool ProcRunning(std::initializer_list<const wchar_t*> exes) { for (auto e : exes) if (ProcessRunning(e)) return true; return false; }

static std::vector<std::wstring> CfgFiles(int cfg) {
    std::vector<std::wstring> r;
    if (cfg == GCFG_MINECRAFT) r.push_back(ExpandEnv(L"%APPDATA%\\.minecraft\\options.txt"));
    if (cfg == GCFG_APEX) r.push_back(ExpandEnv(L"%USERPROFILE%\\Saved Games\\Respawn\\Apex\\local\\videoconfig.txt"));
    if (cfg == GCFG_CS2) {
        std::wstring ud = SteamPath() + L"\\userdata";
        WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW((ud + L"\\*").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == L'.') continue;
                std::wstring f = ud + L"\\" + fd.cFileName + L"\\730\\local\\cfg\\cs2_video.txt";
                if (FileExists(f)) r.push_back(f);
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }
    std::vector<std::wstring> ok; for (auto& f : r) if (FileExists(f)) ok.push_back(f);
    return ok;
}

static bool WriteText(const std::wstring& path, const std::wstring& text) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc); if (!f) return false;
    std::string u = ToUtf8(text); f.write(u.data(), u.size()); return f.good();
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
            if (it != vals.end() && d != std::wstring::npos) {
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

bool GameCfgAvailable(int cfg) { return !CfgFiles(cfg).empty(); }
bool GameCfgApplied(int cfg) {
    auto f = CfgFiles(cfg); if (f.empty()) return false;
    for (auto& x : f) if (GetFileAttributesW((x + L".pcoptimizer.bak").c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    return true;
}
bool GameCfgApply(int cfg, std::wstring& err) {
    if (cfg == GCFG_CS2 && ProcRunning({ L"cs2.exe" })) { err = L"Закройте CS2 — игра перезапишет настройки при выходе"; return false; }
    if (cfg == GCFG_APEX && ProcRunning({ L"r5apex.exe", L"r5apex_dx12.exe" })) { err = L"Закройте Apex Legends"; return false; }
    if (cfg == GCFG_MINECRAFT && ProcRunning({ L"javaw.exe" })) { err = L"Закройте Minecraft"; return false; }
    auto files = CfgFiles(cfg);
    if (files.empty()) { err = L"Файл настроек не найден — запустите игру хотя бы раз"; return false; }
    int total = 0;
    for (auto& f : files) {
        CopyFileW(f.c_str(), (f + L".pcoptimizer.bak").c_str(), TRUE);   // исходный файл — один раз
        std::wstring t = ReadText(f);
        if (cfg == GCFG_MINECRAFT) total += EditMinecraft(t);
        else if (cfg == GCFG_CS2) total += EditVdf(t, {
            { L"setting.mat_vsync", L"0" }, { L"setting.shaderquality", L"0" }, { L"setting.r_texturefilteringquality", L"0" }, { L"setting.msaa_samples", L"0" },
            { L"setting.r_csgo_cmaa_enable", L"0" }, { L"setting.videocfg_shadow_quality", L"0" }, { L"setting.videocfg_texture_detail", L"0" },
            { L"setting.videocfg_particle_detail", L"0" }, { L"setting.videocfg_ao_detail", L"0" }, { L"setting.videocfg_fsr_detail", L"0" },
            { L"setting.videocfg_parallax_detail", L"0" }, { L"setting.r_low_latency", L"1" } });
        else if (cfg == GCFG_APEX) total += EditVdf(t, {
            { L"setting.mat_vsync_mode", L"0" }, { L"setting.mat_antialias_mode", L"0" }, { L"setting.csm_enabled", L"0" }, { L"setting.shadow_enable", L"0" },
            { L"setting.ssao_enabled", L"0" }, { L"setting.volumetric_lighting", L"0" }, { L"setting.r_particle_low_res_enable", L"1" },
            { L"setting.particle_cpu_level", L"0" }, { L"setting.cl_ragdoll_maxcount", L"0" }, { L"setting.mat_depthfeather_enable", L"0" } });
        if (!WriteText(f, t)) { err = L"Не удалось записать " + f; return false; }
    }
    return true;
}
bool GameCfgRestore(int cfg, std::wstring& err) {
    auto files = CfgFiles(cfg);
    int n = 0;
    for (auto& f : files) {
        std::wstring bak = f + L".pcoptimizer.bak";
        if (GetFileAttributesW(bak.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        if (CopyFileW(bak.c_str(), f.c_str(), FALSE)) { DeleteFileW(bak.c_str()); n++; }
    }
    if (!n) { err = L"Копии исходных настроек нет"; return false; }
    return true;
}
