// VALORANT: жёсткий графический профиль и проверка того, что нужно античиту Vanguard.
// Меняются только текстовые настройки игры в %LOCALAPPDATA%\VALORANT\Saved\Config — те же, что в её меню.
// Сама игра, её процесс и Vanguard не затрагиваются.
//   <аккаунт>\Windows\RiotUserSettings.ini        — детали, материалы, текстуры… (а ещё прицел и чувствительность)
//   <аккаунт>\WindowsClient\GameUserSettings.ini  — группы качества Unreal, VSync, лимит FPS, режим экрана
#include "app.h"
#include "ini.h"

static const wchar_t* GAME_EXE = L"VALORANT-Win64-Shipping.exe";
static const wchar_t* RIOT_SEC = L"Settings";
static const wchar_t* GUS_SEC = L"/Script/ShooterGame.ShooterGameUserSettings";
static const wchar_t* SG_SEC = L"ScalabilityGroups";
static const wchar_t* BAK = L".pcoptimizer.bak";

static std::wstring g_base;   // для проверки на копии
void ValorantSetBase(const std::wstring& dir) { g_base = dir; }
static std::wstring Base() { return g_base.empty() ? ExpandEnv(L"%LOCALAPPDATA%\\VALORANT\\Saved\\Config") : g_base; }

// addMissing: игра не записывает параметр, пока он равен стандартному, — такой ключ добавляем сами
struct Key { const wchar_t* sec; const wchar_t* key; const wchar_t* val; bool addMissing; };
static const Key RIOT_KEYS[] = {
    { RIOT_SEC, L"EAresIntSettingName::DetailQuality", L"0", true },
    { RIOT_SEC, L"EAresIntSettingName::MaterialQuality", L"0", true },
    { RIOT_SEC, L"EAresIntSettingName::TextureQuality", L"0", true },
    { RIOT_SEC, L"EAresIntSettingName::AntiAliasing", L"0", true },
    { RIOT_SEC, L"EAresIntSettingName::AnisotropicFiltering", L"1", true },
    { RIOT_SEC, L"EAresBoolSettingName::ShadowsEnabled", L"False", true },
    { RIOT_SEC, L"EAresBoolSettingName::ImproveClarity", L"False", true },
};
static const Key GUS_KEYS[] = {
    { GUS_SEC, L"bUseVSync", L"False", false }, { GUS_SEC, L"bUseDynamicResolution", L"False", false }, { GUS_SEC, L"bUseHDRDisplayOutput", L"False", false },
    { GUS_SEC, L"FrameRateLimit", L"0.000000", false }, { GUS_SEC, L"PreferredFullscreenMode", L"0", false }, { GUS_SEC, L"LastConfirmedFullscreenMode", L"0", false },
    { SG_SEC, L"sg.ViewDistanceQuality", L"0", false }, { SG_SEC, L"sg.AntiAliasingQuality", L"0", false }, { SG_SEC, L"sg.ShadowQuality", L"0", false },
    { SG_SEC, L"sg.GlobalIlluminationQuality", L"0", false }, { SG_SEC, L"sg.ReflectionQuality", L"0", false }, { SG_SEC, L"sg.PostProcessQuality", L"0", false },
    { SG_SEC, L"sg.TextureQuality", L"0", false }, { SG_SEC, L"sg.EffectsQuality", L"0", false }, { SG_SEC, L"sg.FoliageQuality", L"0", false }, { SG_SEC, L"sg.ShadingQuality", L"0", false },
};

static bool Exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }
struct Account { std::wstring riot, gus; FILETIME t{}; };
static std::vector<Account> Accounts() {   // последним игравший — первым
    std::vector<Account> r;
    WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW((Base() + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return r;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == L'.') continue;
        Account a; std::wstring d = Base() + L"\\" + fd.cFileName;
        a.riot = d + L"\\Windows\\RiotUserSettings.ini"; a.gus = d + L"\\WindowsClient\\GameUserSettings.ini";
        if (!Exists(a.riot)) a.riot.clear();
        if (!Exists(a.gus)) a.gus.clear();
        if (a.riot.empty()) continue;   // общие папки без аккаунта
        WIN32_FILE_ATTRIBUTE_DATA fa{};
        if (GetFileAttributesExW((a.gus.empty() ? a.riot : a.gus).c_str(), GetFileExInfoStandard, &fa)) a.t = fa.ftLastWriteTime;
        size_t pos = 0; while (pos < r.size() && CompareFileTime(&r[pos].t, &a.t) >= 0) pos++;
        r.insert(r.begin() + pos, a);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return r;
}

static bool SaveAtomic(Ini& ini, const std::wstring& path) {   // сбой записи не испортит настройки игры
    std::wstring tmp = path + L".tmp";
    if (!ini.Save(tmp) || !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) { DeleteFileW(tmp.c_str()); return false; }
    return true;
}
template <size_t N> static int Fill(Ini& ini, const Key (&keys)[N]) {
    int n = 0;
    for (auto& k : keys) {
        std::wstring old = ini.Get(k.sec, k.key);
        if (old.empty() && (!k.addMissing || ini.Section(k.sec) < 0)) continue;
        if (IEq(old, k.val)) continue;
        ini.Set(k.sec, k.key, k.val); n++;
    }
    return n;
}
// возвращаем только графику: прицел, чувствительность и клавиши, изменённые после оптимизации, остаются
template <size_t N> static void Unfill(Ini& cur, const Ini& bak, const Key (&keys)[N]) {
    for (auto& k : keys) {
        std::wstring v = bak.Get(k.sec, k.key);
        if (!v.empty()) cur.Set(k.sec, k.key, v); else cur.Remove(k.sec, k.key);
    }
}
template <size_t N> static bool ApplyFile(const std::wstring& path, const Key (&keys)[N], int& changed, std::wstring& err) {
    if (path.empty()) return true;
    Ini ini;
    if (!ini.Load(path)) { err = L"не удалось прочитать настройки игры"; return false; }
    int n = Fill(ini, keys);
    if (!n) return true;
    std::wstring bak = path + BAK;
    if (!Exists(bak) && !CopyFileW(path.c_str(), bak.c_str(), TRUE)) { err = L"не удалось сохранить копию настроек — файл не изменён"; return false; }
    if (!SaveAtomic(ini, path)) { err = L"не удалось записать настройки (возможно, файл «только для чтения»)"; return false; }
    changed += n;
    return true;
}

bool ValorantApply(int& changed, std::wstring& err) {
    changed = 0;
    if (ProcessRunning(GAME_EXE)) { err = L"закройте VALORANT — игра перезапишет настройки при выходе"; return false; }
    auto acc = Accounts();
    if (acc.empty()) { err = L"настройки VALORANT не найдены — запустите игру хотя бы раз"; return false; }
    for (auto& a : acc) if (!ApplyFile(a.riot, RIOT_KEYS, changed, err) || !ApplyFile(a.gus, GUS_KEYS, changed, err)) return false;
    return true;
}
template <size_t N> static bool RestoreFile(const std::wstring& path, const Key (&keys)[N], int& files, std::wstring& err) {
    std::wstring bak = path + BAK;
    if (path.empty() || !Exists(bak)) return true;
    Ini cur, old;
    if (!cur.Load(path) || !old.Load(bak)) { err = L"не удалось прочитать настройки игры"; return false; }
    Unfill(cur, old, keys);
    if (!SaveAtomic(cur, path)) { err = L"не удалось записать настройки"; return false; }
    DeleteFileW(bak.c_str()); files++;
    return true;
}
bool ValorantRestore(std::wstring& err) {
    if (ProcessRunning(GAME_EXE)) { err = L"закройте VALORANT"; return false; }
    int files = 0;
    for (auto& a : Accounts()) if (!RestoreFile(a.riot, RIOT_KEYS, files, err) || !RestoreFile(a.gus, GUS_KEYS, files, err)) return false;
    if (!files) { err = L"копии исходных настроек нет"; return false; }
    return true;
}

ValorantInfo ValorantScan() {
    ValorantInfo v;
    v.running = ProcessRunning(GAME_EXE);
    auto acc = Accounts();
    v.accounts = (int)acc.size();
    v.found = !acc.empty();
    if (!v.found) return v;
    for (auto& a : acc) if (Exists(a.riot + BAK) || (!a.gus.empty() && Exists(a.gus + BAK))) v.backup = true;
    Ini r, g;
    r.Load(acc[0].riot);
    if (!acc[0].gus.empty()) g.Load(acc[0].gus);
    auto num = [&](const wchar_t* k) { std::wstring s = r.Get(RIOT_SEC, std::wstring(L"EAresIntSettingName::") + k); return s.empty() ? -1 : _wtoi(s.c_str()); };
    v.detail = num(L"DetailQuality"); v.material = num(L"MaterialQuality"); v.texture = num(L"TextureQuality");
    v.aa = num(L"AntiAliasing"); v.aniso = num(L"AnisotropicFiltering"); v.reflex = num(L"NvidiaReflexLowLatencySetting");
    std::wstring sh = r.Get(RIOT_SEC, L"EAresBoolSettingName::ShadowsEnabled");
    v.shadows = sh.empty() ? -1 : IEq(sh, L"True") ? 1 : 0;
    v.vsync = IEq(g.Get(GUS_SEC, L"bUseVSync"), L"True");
    double cap = _wtof(g.Get(GUS_SEC, L"FrameRateLimit").c_str());
    v.fpsCap = cap > 0.5 ? (int)(cap + 0.5) : 0;
    std::wstring fs = g.Get(GUS_SEC, L"PreferredFullscreenMode");
    v.fullscreen = fs.empty() || fs == L"0";
    std::wstring rx = g.Get(GUS_SEC, L"ResolutionSizeX"), ry = g.Get(GUS_SEC, L"ResolutionSizeY");
    v.resolution = rx.empty() ? L"—" : rx + L"×" + ry;
    int sum = 0, n = 0;
    for (auto& k : GUS_KEYS) if (k.sec == SG_SEC) { std::wstring s = g.Get(k.sec, k.key); if (!s.empty()) { sum += _wtoi(s.c_str()); n++; } }
    v.quality = n ? (float)sum / n : -1.f;
    Ini r2 = r, g2 = g;
    v.minimal = Fill(r2, RIOT_KEYS) + Fill(g2, GUS_KEYS) == 0;
    return v;
}

// ============================================================ что нужно Vanguard
// Riot: TPM 2.0, Secure Boot, целостность памяти (HVCI/VBS) и IOMMU; без них игра может показать ошибку VAN
VanguardInfo VanguardScan() {
    VanguardInfo v;
    DWORD d = 0;
    v.secureBoot = RegReadDword(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\SecureBoot\\State", L"UEFISecureBootEnabled", d) ? (d ? 1 : 0) : -1;
    if (HMODULE m = LoadLibraryExW(L"tbs.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        struct Dev { UINT32 ver, tpm, iface, rev; } dev{};
        auto fn = (UINT32(WINAPI*)(UINT32, void*))GetProcAddress(m, "Tbsi_GetDeviceInfo");
        if (fn) v.tpm2 = fn(sizeof dev, &dev) == 0 && dev.tpm == 2 ? 1 : 0;
        FreeLibrary(m);
    }
    struct CodeIntegrity { ULONG size, options; } ci{ sizeof ci, 0 };   // SystemCodeIntegrityInformation
    auto nt = (LONG(WINAPI*)(int, void*, ULONG, ULONG*))GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation");
    ULONG got = 0;
    if (nt && nt(103, &ci, sizeof ci, &got) >= 0) { v.hvci = (ci.options & 0x400) ? 1 : 0; v.testSigning = (ci.options & 0x2) != 0; }
    if (SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT)) {
        if (SC_HANDLE s = OpenServiceW(scm, L"vgk", SERVICE_QUERY_STATUS)) {
            SERVICE_STATUS st{}; v.installed = true;
            v.driverRunning = QueryServiceStatus(s, &st) && st.dwCurrentState == SERVICE_RUNNING;
            CloseServiceHandle(s);
        }
        CloseServiceHandle(scm);
    }
    return v;
}
