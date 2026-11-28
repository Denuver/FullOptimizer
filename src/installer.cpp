#include "app.h"
#include <cwctype>

static std::vector<Pkg> g_pkgs;
std::vector<Pkg>& Packages() { return g_pkgs; }

const wchar_t* PkgGroupName(int g) {
    static const wchar_t* n[] = { L"ИГРОВЫЕ ЛАУНЧЕРЫ", L"БИБЛИОТЕКИ ДЛЯ ИГР — ИСПРАВЛЯЮТ ОШИБКИ «НЕ НАЙДЕН .DLL»", L"ОБЩЕНИЕ", L"БРАУЗЕРЫ",
                                  L"МОНИТОРИНГ И ЗАМЕР FPS", L"ЗАПИСЬ И МЕДИА", L"УТИЛИТЫ" };
    return n[g];
}
int PkgGroupCount() { return 7; }

void InitPackages() {
    g_pkgs.clear();
    auto P = [](const wchar_t* id, const wchar_t* name, const wchar_t* desc, int g) { Pkg p; p.id = id; p.name = name; p.desc = desc; p.group = g; g_pkgs.push_back(p); };
    P(L"Valve.Steam", L"Steam", L"Магазин и лаунчер игр Valve", 0);
    P(L"EpicGames.EpicGamesLauncher", L"Epic Games Launcher", L"Fortnite и бесплатные игры каждую неделю", 0);
    P(L"ElectronicArts.EADesktop", L"EA app", L"Battlefield, FC, Apex через EA", 0);
    P(L"Ubisoft.Connect", L"Ubisoft Connect", L"Игры Ubisoft: R6, Assassin's Creed", 0);
    P(L"GOG.Galaxy", L"GOG Galaxy", L"Игры без DRM от GOG", 0);
    P(L"Microsoft.VCRedist.2015+.x64", L"Visual C++ 2015–2022", L"Нужен почти всем играм (MSVCP140.dll)", 1);
    P(L"Microsoft.DirectX", L"DirectX Runtime", L"Старые DLL DirectX 9–11 (d3dx9_43.dll и др.)", 1);
    P(L"Microsoft.DotNet.DesktopRuntime.8", L".NET Desktop Runtime 8", L"Для лаунчеров и программ на .NET", 1);
    P(L"Discord.Discord", L"Discord", L"Голосовой чат для игр", 2);
    P(L"Telegram.TelegramDesktop", L"Telegram", L"Мессенджер", 2);
    P(L"Zoom.Zoom", L"Zoom", L"Видеозвонки и конференции", 2);
    P(L"Google.Chrome", L"Google Chrome", L"Браузер Google", 3);
    P(L"Mozilla.Firefox", L"Firefox", L"Быстрый браузер с защитой от слежки", 3);
    P(L"Brave.Brave", L"Brave", L"Браузер со встроенной блокировкой рекламы", 3);
    P(L"Opera.OperaGX", L"Opera GX", L"Игровой браузер с ограничением RAM и CPU", 3);
    P(L"Yandex.Browser", L"Яндекс Браузер", L"Браузер Яндекса", 3);
    P(L"Guru3D.Afterburner", L"MSI Afterburner", L"FPS и температуры поверх игры, разгон GPU", 4);
    P(L"CXWorld.CapFrameX", L"CapFrameX", L"Точный замер FPS и 1% low до и после оптимизации", 4);
    P(L"REALiX.HWiNFO", L"HWiNFO", L"Все датчики: температуры, частоты, троттлинг", 4);
    P(L"CPUID.CPU-Z", L"CPU-Z", L"Процессор и частота памяти (проверка XMP)", 4);
    P(L"TechPowerUp.GPU-Z", L"GPU-Z", L"Подробно о видеокарте и шине PCIe", 4);
    P(L"CrystalDewWorld.CrystalDiskInfo", L"CrystalDiskInfo", L"Здоровье SSD и HDD", 4);
    P(L"Nvidia.NVIDIAApp", L"NVIDIA App", L"Драйверы NVIDIA, оверлей, запись", 4);
    P(L"OBSProject.OBSStudio", L"OBS Studio", L"Стримы и запись экрана", 5);
    P(L"VideoLAN.VLC", L"VLC", L"Плеер, открывающий любые видео", 5);
    P(L"AIMP.AIMP", L"AIMP", L"Музыкальный плеер", 5);
    P(L"ShareX.ShareX", L"ShareX", L"Скриншоты и запись GIF", 5);
    P(L"7zip.7zip", L"7-Zip", L"Архиватор: zip, rar, 7z", 6);
    P(L"Notepad++.Notepad++", L"Notepad++", L"Продвинутый блокнот", 6);
    P(L"voidtools.Everything", L"Everything", L"Мгновенный поиск файлов по всему ПК", 6);
    P(L"Microsoft.PowerToys", L"PowerToys", L"Полезные утилиты от Microsoft", 6);
    P(L"qBittorrent.qBittorrent", L"qBittorrent", L"Торрент-клиент без рекламы", 6);
}

static std::wstring Lower(std::wstring s) { for (auto& c : s) c = towlower(c); return s; }

// ищем Id как отдельное слово в таблице `winget list`
static bool ListHas(const std::wstring& out, const std::wstring& id) {
    size_t p = 0;
    while ((p = out.find(id, p)) != std::wstring::npos) {
        bool l = p == 0 || iswspace(out[p - 1]);
        size_t e = p + id.size();
        bool r = e >= out.size() || iswspace(out[e]);
        if (l && r) return true;
        p = e;
    }
    return false;
}

int WingetDetect() {
    for (auto& p : g_pkgs) p.state = PKG_CHECKING;
    std::wstring out;
    DWORD rc = RunHidden(L"winget list -s winget --disable-interactivity --accept-source-agreements", &out, 120000);
    if (rc == (DWORD)-1 || out.find(L"Id") == std::wstring::npos) {
        for (auto& p : g_pkgs) p.state = PKG_ABSENT;
        return 0;
    }
    std::wstring lo = Lower(out);
    for (auto& p : g_pkgs) p.state = ListHas(lo, Lower(p.id)) ? PKG_INSTALLED : PKG_ABSENT;
    return 1;
}

bool WingetInstall(Pkg& p, std::wstring& err) {
    std::wstring out;
    DWORD rc = RunHidden(L"winget install --id " + p.id + L" -e -s winget --silent --accept-package-agreements --accept-source-agreements --disable-interactivity",
                         &out, 30 * 60 * 1000);
    // 0x8A15002B — «уже установлено, обновлений нет»
    if (rc == 0 || rc == 0x8A15002B) return true;
    err = Fmt(L"winget вернул код 0x%08X", rc);
    return false;
}
