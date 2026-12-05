#include "app.h"
#include <tlhelp32.h>
#include <fstream>
#include <sstream>
#include <cwctype>
#include <algorithm>

bool ProcessRunning(const wchar_t* exe) {
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (s == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe{ sizeof pe }; bool found = false;
    if (Process32FirstW(s, &pe)) do { if (!_wcsicmp(pe.szExeFile, exe)) { found = true; break; } } while (Process32NextW(s, &pe));
    CloseHandle(s);
    return found;
}

// ------------------------------------------------------------ INI с сохранением кодировки и порядка строк
struct Ini {
    std::vector<std::wstring> lines;
    bool utf16 = false, bom8 = false;

    bool Load(const std::wstring& path) {
        std::ifstream f(path, std::ios::binary);
        if (!f) return false;
        std::stringstream ss; ss << f.rdbuf(); std::string b = ss.str();
        std::wstring text;
        if (b.size() >= 2 && (BYTE)b[0] == 0xFF && (BYTE)b[1] == 0xFE) { utf16 = true; text.assign((const wchar_t*)(b.data() + 2), (b.size() - 2) / 2); }
        else if (b.size() >= 3 && (BYTE)b[0] == 0xEF && (BYTE)b[1] == 0xBB && (BYTE)b[2] == 0xBF) { bom8 = true; text = FromUtf8(b.substr(3)); }
        else text = FromUtf8(b);
        lines.clear();
        size_t p = 0;
        while (p <= text.size()) {
            size_t e = text.find(L'\n', p); if (e == std::wstring::npos) e = text.size();
            std::wstring l = text.substr(p, e - p);
            if (!l.empty() && l.back() == L'\r') l.pop_back();
            lines.push_back(l);
            p = e + 1;
        }
        while (!lines.empty() && lines.back().empty()) lines.pop_back();
        return true;
    }
    bool Save(const std::wstring& path) {
        std::wstring t;
        for (auto& l : lines) t += l + L"\r\n";
        std::string out;
        if (utf16) { out = "\xFF\xFE"; out.append((const char*)t.data(), t.size() * 2); }
        else { if (bom8) out = "\xEF\xBB\xBF"; out += ToUtf8(t); }
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f.write(out.data(), out.size());
        return f.good();
    }
    static bool IsHeader(const std::wstring& l) { return !l.empty() && l[0] == L'['; }
    static bool KeyIs(const std::wstring& l, const std::wstring& key) {
        return l.size() > key.size() && l[key.size()] == L'=' && !_wcsnicmp(l.c_str(), key.c_str(), key.size());
    }
    int Section(const std::wstring& sec) const {
        for (size_t i = 0; i < lines.size(); i++) if (IEq(lines[i], L"[" + sec + L"]")) return (int)i;
        return -1;
    }
    std::wstring Get(const std::wstring& sec, const std::wstring& key) const {
        int s = Section(sec); if (s < 0) return L"";
        for (size_t i = s + 1; i < lines.size() && !IsHeader(lines[i]); i++)
            if (KeyIs(lines[i], key)) return lines[i].substr(key.size() + 1);
        return L"";
    }
    void Set(const std::wstring& sec, const std::wstring& key, const std::wstring& val) {
        int s = Section(sec);
        if (s < 0) { lines.push_back(L"[" + sec + L"]"); lines.push_back(key + L"=" + val); return; }
        size_t i = s + 1, lastNonEmpty = s;
        for (; i < lines.size() && !IsHeader(lines[i]); i++) {
            if (KeyIs(lines[i], key)) { lines[i] = key + L"=" + val; return; }
            if (!lines[i].empty()) lastNonEmpty = i;
        }
        lines.insert(lines.begin() + lastNonEmpty + 1, key + L"=" + val);
    }
};

static const wchar_t* FGS = L"/Script/FortniteGame.FortGameUserSettings";
static const wchar_t* SG = L"ScalabilityGroups";
static const wchar_t* RHI = L"D3DRHIPreference";

static std::wstring IniPath() { return ExpandEnv(L"%LOCALAPPDATA%\\FortniteGame\\Saved\\Config\\WindowsClient\\GameUserSettings.ini"); }
static std::wstring BakPath() { return IniPath() + L".pcoptimizer.bak"; }
static std::wstring Lower(std::wstring s) { for (auto& c : s) c = towlower(c); return s; }
static int IntOr(const std::wstring& s, int d) { return s.empty() ? d : _wtoi(s.c_str()); }

static std::wstring FindInstallDir() {
    std::wstring dir = ExpandEnv(L"%ProgramData%\\Epic\\EpicGamesLauncher\\Data\\Manifests");
    WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW((dir + L"\\*.item").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return L"";
    std::wstring res;
    do {
        std::ifstream f(dir + L"\\" + fd.cFileName, std::ios::binary);
        std::stringstream ss; ss << f.rdbuf(); std::wstring j = FromUtf8(ss.str());
        if (j.find(L"\"DisplayName\": \"Fortnite\"") == std::wstring::npos) continue;
        size_t p = j.find(L"\"InstallLocation\": \"");
        if (p == std::wstring::npos) continue;
        p += 20; size_t e = j.find(L'"', p);
        res = j.substr(p, e - p);
        for (size_t k; (k = res.find(L"\\\\")) != std::wstring::npos;) res.replace(k, 2, L"\\");
        for (size_t k; (k = res.find(L"/")) != std::wstring::npos;) res.replace(k, 1, L"\\");
        break;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return res;
}

FortniteInfo FortniteScan() {
    FortniteInfo fi;
    fi.iniPath = IniPath();
    fi.installDir = FindInstallDir();
    fi.running = ProcessRunning(L"FortniteClient-Win64-Shipping.exe");
    fi.backup = GetFileAttributesW(BakPath().c_str()) != INVALID_FILE_ATTRIBUTES;
    Ini ini;
    fi.iniFound = ini.Load(fi.iniPath);
    if (!fi.iniFound) return fi;

    std::wstring rhi = Lower(ini.Get(RHI, L"PreferredRHI")), fl = Lower(ini.Get(RHI, L"PreferredFeatureLevel"));
    fi.perfMode = fl == L"es31";
    fi.mode = fi.perfMode ? L"Режим производительности" : rhi == L"dx11" ? L"DirectX 11" : L"DirectX 12";

    double fps = _wtof(ini.Get(FGS, L"FrameRateLimit").c_str());
    fi.fpsLimit = fps <= 0.5 ? L"без ограничения" : Fmt(L"%d", (int)(fps + 0.5));
    fi.fpsCapped = fps > 0.5;
    fi.vsync = IEq(ini.Get(FGS, L"bUseVSync"), L"True");
    int fs = IntOr(ini.Get(FGS, L"PreferredFullscreenMode"), 1);
    fi.window = fs == 0 ? L"Полный экран" : fs == 1 ? L"Оконный без рамки" : L"В окне";
    fi.fullscreen = fs == 0;
    fi.nanite = IEq(ini.Get(FGS, L"bUseNanite"), L"True");
    fi.rayTracing = IEq(ini.Get(FGS, L"bRayTracing"), L"True");
    fi.mouseAccel = !IEq(ini.Get(FGS, L"bDisableMouseAcceleration"), L"True");
    fi.resolution = ini.Get(FGS, L"ResolutionSizeX") + L"×" + ini.Get(FGS, L"ResolutionSizeY");

    fi.shadow = IntOr(ini.Get(SG, L"sg.ShadowQuality"), -1);
    fi.view = IntOr(ini.Get(SG, L"sg.ViewDistanceQuality"), -1);
    fi.lateGame = fi.perfMode && fi.view == 0 && fi.shadow == 0 && IntOr(ini.Get(SG, L"sg.TextureQuality"), -1) == 0 && IntOr(ini.Get(SG, L"sg.EffectsQuality"), -1) == 0;
    int sum = 0, n = 0;
    for (auto k : { L"sg.ViewDistanceQuality", L"sg.AntiAliasingQuality", L"sg.ShadowQuality", L"sg.GlobalIlluminationQuality", L"sg.ReflectionQuality",
                    L"sg.PostProcessQuality", L"sg.TextureQuality", L"sg.EffectsQuality", L"sg.FoliageQuality", L"sg.ShadingQuality" }) {
        std::wstring v = ini.Get(SG, k); if (v.empty()) continue; sum += _wtoi(v.c_str()); n++;
    }
    fi.qualityAvg = n ? (float)sum / n : -1.f;
    static const wchar_t* names[] = { L"Низкие", L"Средние", L"Высокие", L"Эпические", L"Ультра" };
    fi.quality = n ? names[std::min(4, std::max(0, (int)(fi.qualityAvg + 0.5f)))] : L"—";
    return fi;
}

// общая часть профилей; late — дополнительно для финальных зон
static void FillProfile(Ini& ini, bool late, int fpsCap) {
    // режим производительности = DX11 + уровень ES3.1
    ini.Set(RHI, L"PreferredRHI", L"dx11");
    ini.Set(RHI, L"PreferredFeatureLevel", L"es31");

    ini.Set(FGS, L"bUseVSync", L"False");
    ini.Set(FGS, L"bMotionBlur", L"False");
    ini.Set(FGS, L"bUseNanite", L"False");
    ini.Set(FGS, L"bRayTracing", L"False");
    ini.Set(FGS, L"bShowFPS", L"True");
    ini.Set(FGS, L"bDisableMouseAcceleration", L"True");
    ini.Set(FGS, L"FrameRateLimit", Fmt(L"%d.000000", fpsCap));
    ini.Set(FGS, L"PreferredFullscreenMode", L"0");
    ini.Set(FGS, L"LastConfirmedFullscreenMode", L"0");

    ini.Set(SG, L"sg.ResolutionQuality", L"100");
    ini.Set(SG, L"sg.ViewDistanceQuality", late ? L"0" : L"2");     // «Максимум FPS» оставляет дальность высокой
    ini.Set(SG, L"sg.AntiAliasingQuality", L"0");
    ini.Set(SG, L"sg.ShadowQuality", L"0");
    ini.Set(SG, L"sg.GlobalIlluminationQuality", L"0");
    ini.Set(SG, L"sg.ReflectionQuality", L"0");
    ini.Set(SG, L"sg.PostProcessQuality", L"0");
    ini.Set(SG, L"sg.TextureQuality", late ? L"0" : L"1");
    ini.Set(SG, L"sg.EffectsQuality", L"0");
    ini.Set(SG, L"sg.FoliageQuality", L"0");
    ini.Set(SG, L"sg.ShadingQuality", L"0");
    ini.Set(SG, L"sg.LandscapeQuality", L"0");
    if (late) {   // эти ключи есть не во всех версиях игры — меняем, только если игра сама их записала
        auto setIf = [&](const wchar_t* k, const wchar_t* v) { if (!ini.Get(FGS, k).empty()) ini.Set(FGS, k, v); };
        setIf(L"bShowGrass", L"False");
        setIf(L"DesiredGlobalIlluminationQuality", L"0");
        setIf(L"DesiredReflectionQuality", L"0");
    }
}
static bool ApplyProfile(bool late, int fpsCap, std::wstring& err) {
    if (ProcessRunning(L"FortniteClient-Win64-Shipping.exe")) { err = L"Закройте Fortnite — игра перезапишет настройки при выходе"; return false; }
    Ini ini;
    if (!ini.Load(IniPath())) { err = L"Файл настроек Fortnite не найден — запустите игру хотя бы раз"; return false; }
    CopyFileW(IniPath().c_str(), BakPath().c_str(), TRUE);   // копия ваших исходных настроек (создаётся один раз)
    if (GetFileAttributesW(BakPath().c_str()) == INVALID_FILE_ATTRIBUTES) { err = L"Не удалось сохранить копию настроек — файл не изменён"; return false; }
    FillProfile(ini, late, fpsCap);
    if (!ini.Save(IniPath())) { err = L"Не удалось записать файл настроек"; return false; }
    return true;
}
bool FortniteApplyMax(std::wstring& err) { return ApplyProfile(false, 0, err); }
bool FortniteApplyLate(int fpsCap, std::wstring& err) { return ApplyProfile(true, fpsCap, err); }

bool FortniteRestore(std::wstring& err) {
    if (ProcessRunning(L"FortniteClient-Win64-Shipping.exe")) { err = L"Закройте Fortnite"; return false; }
    if (GetFileAttributesW(BakPath().c_str()) == INVALID_FILE_ATTRIBUTES) { err = L"Копии исходных настроек нет"; return false; }
    if (!CopyFileW(BakPath().c_str(), IniPath().c_str(), FALSE)) { err = L"Не удалось восстановить файл"; return false; }
    DeleteFileW(BakPath().c_str());
    return true;
}

// для самотеста: применить профиль к копии файла
bool FortniteSelfTest(const std::wstring& copyPath, std::wstring& report) {
    Ini a; if (!a.Load(IniPath())) { report = L"ini not found"; return false; }
    a.Save(copyPath);
    Ini b; b.Load(copyPath);
    b.Set(RHI, L"PreferredRHI", L"dx11"); b.Set(RHI, L"PreferredFeatureLevel", L"es31");
    b.Set(SG, L"sg.ShadowQuality", L"0"); b.Set(L"NewSection", L"Key", L"1");
    b.Save(copyPath);
    Ini c; c.Load(copyPath);
    report = Fmt(L"lines %d→%d, RHI=%s FL=%s Shadow=%s New=%s FPS=%s",
                 (int)a.lines.size(), (int)c.lines.size(), c.Get(RHI, L"PreferredRHI").c_str(), c.Get(RHI, L"PreferredFeatureLevel").c_str(),
                 c.Get(SG, L"sg.ShadowQuality").c_str(), c.Get(L"NewSection", L"Key").c_str(), c.Get(FGS, L"FrameRateLimit").c_str());
    // профиль Late Game на копии: сколько строк изменилось, повторное применение ничего не меняет
    Ini l0; l0.Load(IniPath()); Ini l1 = l0; FillProfile(l1, true, 165); l1.Save(copyPath);
    Ini l2; l2.Load(copyPath); Ini l3 = l2; FillProfile(l3, true, 165);
    report += Fmt(L"\r\nlate game (на копии): строк %d→%d, FPS=%s View=%s Tex=%s Grass %s→%s GI %s→%s, повтор без изменений=%d, чтение=запись=%d",
                  (int)l0.lines.size(), (int)l1.lines.size(), l2.Get(FGS, L"FrameRateLimit").c_str(), l2.Get(SG, L"sg.ViewDistanceQuality").c_str(), l2.Get(SG, L"sg.TextureQuality").c_str(),
                  l0.Get(FGS, L"bShowGrass").c_str(), l2.Get(FGS, L"bShowGrass").c_str(), l0.Get(FGS, L"DesiredGlobalIlluminationQuality").c_str(), l2.Get(FGS, L"DesiredGlobalIlluminationQuality").c_str(),
                  l2.lines == l3.lines, l1.lines == l2.lines);
    return true;
}
