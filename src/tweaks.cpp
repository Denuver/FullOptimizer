#include "app.h"
#include <powrprof.h>
#include <mutex>
#include <atomic>
#include <cwctype>

#define HKLM HKEY_LOCAL_MACHINE
#define HKCU HKEY_CURRENT_USER

void AddProTweaks(std::vector<Tweak>& all);
static std::vector<Tweak> g_tweaks;
std::vector<Tweak>& Tweaks() { return g_tweaks; }

const wchar_t* CategoryName(int c) {
    static const wchar_t* n[] = { L"Производительность", L"Игры", L"Видеокарта", L"Сеть", L"Мышь и клавиатура",
                                  L"Память и диск", L"Интерфейс", L"Конфиденциальность", L"Службы", L"Приложения", L"Экспериментальные", L"Супер-картошка" };
    return n[c];
}
const wchar_t* CategoryDesc(int c) {
    static const wchar_t* d[] = {
        L"Процессор, электропитание и планировщик Windows",
        L"Игровой режим, Xbox Game Bar и приоритеты игр",
        L"Планирование GPU, оконные игры, стабильность драйвера",
        L"Пинг, сетевые адаптеры и фоновая раздача обновлений",
        L"Точный аим без ускорения и быстрый отклик клавиш",
        L"Файловая система, SSD, гибернация и ядро в памяти",
        L"Отзывчивость оболочки, меню, анимации и виджеты",
        L"Телеметрия, реклама и сбор данных",
        L"Фоновые службы, которые не нужны большинству игроков",
        L"Удаление предустановленных приложений Windows",
        L"bcdedit, VBS, Spectre, MSI-режим — твики из платных паков",
        L"Максимум из слабого железа: всё лишнее выключено, всё нужное — на полную",
    };
    return d[c];
}
const wchar_t* CategoryIcon(int c) {
    static const wchar_t* i[] = { L"\xEC4A", L"\xE7FC", L"\xE7F4", L"\xE774", L"\xE962", L"\xEDA2", L"\xE771", L"\xE72E", L"\xE912", L"\xE71D", L"\xE7BA", L"\xE945" };
    return i[c];
}

// ------------------------------------------------------------ помощники
static int SzInt(HKEY r, const std::wstring& p, const std::wstring& n, int def) {
    std::wstring s; return RegReadSz(r, p, n, s) ? _wtoi(s.c_str()) : def;
}
static void Broadcast() {
    SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, (LPARAM)L"ImmersiveColorSet", SMTO_ABORTIFHUNG, 200, nullptr);
    SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, 0, SMTO_ABORTIFHUNG, 200, nullptr);
}
static bool ReadMultiFirst(HKEY root, const std::wstring& path, const std::wstring& name, std::wstring& out) {
    DWORD size = 0;
    if (RegGetValueW(root, path.c_str(), name.c_str(), RRF_RT_REG_MULTI_SZ, nullptr, nullptr, &size) != ERROR_SUCCESS || size < 4) return false;
    std::vector<wchar_t> buf(size / 2 + 2);
    if (RegGetValueW(root, path.c_str(), name.c_str(), RRF_RT_REG_MULTI_SZ, nullptr, buf.data(), &size) != ERROR_SUCCESS) return false;
    out = buf.data(); return true;
}

static const std::wstring TCPIF = L"SYSTEM\\CurrentControlSet\\Services\\Tcpip\\Parameters\\Interfaces";
static std::vector<std::wstring> ActiveInterfaces() {
    std::vector<std::wstring> r;
    for (auto& k : RegSubkeys(HKLM, TCPIF)) {
        std::wstring p = TCPIF + L"\\" + k, ip;
        bool has = false;
        if (RegReadSz(HKLM, p, L"DhcpIPAddress", ip) && !ip.empty() && ip != L"0.0.0.0") has = true;
        if (!has && ReadMultiFirst(HKLM, p, L"IPAddress", ip) && !ip.empty() && ip != L"0.0.0.0") has = true;
        if (has) r.push_back(p);
    }
    return r;
}
static const std::wstring NETCLASS = L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e972-e325-11ce-bfc1-08002be10318}";

// схемы питания
static const GUID G_ULTIMATE = { 0xe9a42b02, 0xd5df, 0x448d, { 0xaa, 0x00, 0x03, 0xf1, 0x47, 0x49, 0xeb, 0x61 } };
static const GUID G_HIGH     = { 0x8c5e7fda, 0xe8bf, 0x4a96, { 0x9a, 0x85, 0xcf, 0x2e, 0x73, 0xab, 0x8f, 0x99 } };
static const GUID G_BALANCED = { 0x381b4222, 0xf694, 0x41f0, { 0x96, 0x85, 0xff, 0x5b, 0xb2, 0x60, 0xdf, 0x2e } };
static const GUID SUB_CPU    = { 0x54533251, 0x82be, 0x4824, { 0x96, 0xc1, 0x47, 0xb6, 0x0b, 0x74, 0x0d, 0x00 } };
static const GUID CPMINCORES = { 0x0cc5b647, 0xc1df, 0x4637, { 0x89, 0x1a, 0xde, 0xc3, 0x5c, 0x31, 0x85, 0x83 } };
static const GUID BOOSTMODE  = { 0xbe337238, 0x0d82, 0x4146, { 0xa9, 0x60, 0x4f, 0x37, 0x49, 0xd4, 0x70, 0xc7 } };
static const GUID SUB_USB    = { 0x2a737441, 0x1930, 0x4402, { 0x8d, 0x77, 0xb2, 0xbe, 0xbb, 0xa3, 0x08, 0xa3 } };
static const GUID USBSUSPEND = { 0x48e6b7a6, 0x50f5, 0x4782, { 0xa5, 0xd4, 0x53, 0xbb, 0x8f, 0x07, 0xe2, 0x26 } };
static const GUID SUB_PCIE   = { 0x501a4d13, 0x42af, 0x4429, { 0x9f, 0xd1, 0xa8, 0xae, 0x94, 0xcc, 0xc7, 0xb3 } };
static const GUID PCIEASPM   = { 0xee12f906, 0xd277, 0x404b, { 0xb6, 0xda, 0xe5, 0xfa, 0x1a, 0x57, 0x6d, 0xf5 } };
static const wchar_t* PLAN_NAME = L"FullOptimizer — Максимальная производительность";

// наша схема (старое и новое название программы)
static bool IsOurPlan(const GUID& g) { std::wstring n = SchemeName(g); return n.find(L"PC Optimizer") != std::wstring::npos || n.find(L"FullOptimizer") != std::wstring::npos; }
static bool PlanApplied() {
    GUID a = ActiveScheme();
    return IsEqualGUID(a, G_ULTIMATE) || IsEqualGUID(a, G_HIGH) || IsOurPlan(a);
}

// ------------------------------------------------------------ bcdedit
static std::mutex g_bcdMx;
static std::wstring g_bcd;
static ULONGLONG g_bcdTime = 0;
static void BcdInvalidate() { std::lock_guard<std::mutex> lk(g_bcdMx); g_bcd.clear(); g_bcdTime = 0; }
// значение элемента загрузочной записи {current} в нижнем регистре ("" — не задан)
static std::wstring BcdValue(const std::wstring& elem) {
    std::lock_guard<std::mutex> lk(g_bcdMx);
    if (g_bcd.empty() || GetTickCount64() - g_bcdTime > 2000) {
        g_bcd.clear(); RunHidden(L"bcdedit.exe /enum {current}", &g_bcd);
        for (auto& c : g_bcd) c = towlower(c);
        g_bcdTime = GetTickCount64();
    }
    size_t p = 0;
    while ((p = g_bcd.find(elem, p)) != std::wstring::npos) {
        bool lineStart = p == 0 || g_bcd[p - 1] == L'\n';
        size_t e = p + elem.size();
        if (lineStart && e < g_bcd.size() && (g_bcd[e] == L' ' || g_bcd[e] == L'\t')) {
            size_t a = g_bcd.find_first_not_of(L" \t", e), b = g_bcd.find_first_of(L"\r\n", e);
            return a == std::wstring::npos ? L"" : g_bcd.substr(a, b - a);
        }
        p = e;
    }
    return L"";
}

// ------------------------------------------------------------ приложения Store
static bool AppInstalled(const std::wstring& name) {
    for (auto& k : RegSubkeys(HKCU, L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\Repository\\Packages"))
        if (k.size() > name.size() && !_wcsnicmp(k.c_str(), name.c_str(), name.size()) && k[name.size()] == L'_') return true;
    return false;
}

static Tweak& Add(const wchar_t* id, int cat, const wchar_t* title, const wchar_t* desc) {
    Tweak t; t.id = id; t.cat = cat; t.title = title; t.desc = desc;
    g_tweaks.push_back(t);
    return g_tweaks.back();
}

void InitTweaks() {
    g_tweaks.clear();
    g_tweaks.reserve(512);
    const std::wstring MM    = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Multimedia\\SystemProfile";
    const std::wstring GAMES = MM + L"\\Tasks\\Games";
    const std::wstring CDM   = L"Software\\Microsoft\\Windows\\CurrentVersion\\ContentDeliveryManager";
    const std::wstring ADV   = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced";
    const std::wstring FS    = L"SYSTEM\\CurrentControlSet\\Control\\FileSystem";
    const std::wstring GD    = L"SYSTEM\\CurrentControlSet\\Control\\GraphicsDrivers";
    const std::wstring GCS   = L"System\\GameConfigStore";
    const std::wstring GBAR  = L"Software\\Microsoft\\GameBar";
    const std::wstring MOUSE = L"Control Panel\\Mouse";
    const std::wstring DESK  = L"Control Panel\\Desktop";

    // ==================================================== ПРОИЗВОДИТЕЛЬНОСТЬ
    {
        Tweak& t = Add(L"perf.plan", CAT_PERF, L"Схема питания «Максимальная производительность»",
            L"Создаёт и включает скрытую схему Ultimate Performance: процессор не сбрасывает частоты и не «засыпает» между кадрами. Меньше микрофризов. На ноутбуке от батареи сильнее расход.");
        t.rec = true; t.desktopOnly = true;
        t.check = PlanApplied;
        t.apply = [] {
            if (PlanApplied()) return;
            GUID prev = ActiveScheme();
            GUID* created = nullptr;
            if (PowerDuplicateScheme(nullptr, &G_ULTIMATE, &created) == ERROR_SUCCESS && created) {
                PowerWriteFriendlyName(nullptr, created, nullptr, nullptr, (UCHAR*)PLAN_NAME, (DWORD)((wcslen(PLAN_NAME) + 1) * 2));
                PowerSetActiveScheme(nullptr, created);
                BackupPut(L"P", L"perf.plan", { GuidStr(prev), GuidStr(*created) });
                LocalFree(created);
            } else if (PowerSetActiveScheme(nullptr, &G_HIGH) == ERROR_SUCCESS) {
                BackupPut(L"P", L"perf.plan", { GuidStr(prev), L"" });
            } else Log(L"   ✗ не удалось включить схему питания");
        };
        t.revert = [] {
            std::vector<std::wstring> f;
            GUID act = ActiveScheme();
            if (BackupGet(L"P", L"perf.plan", f) && f.size() >= 2) {
                GUID prev, cr;
                if (StrGuid(f[0], prev)) PowerSetActiveScheme(nullptr, &prev); else PowerSetActiveScheme(nullptr, &G_BALANCED);
                if (!f[1].empty() && StrGuid(f[1], cr)) PowerDeleteScheme(nullptr, &cr);
                BackupErase(L"P", L"perf.plan");
            } else {
                PowerSetActiveScheme(nullptr, &G_BALANCED);
                if (IsOurPlan(act)) PowerDeleteScheme(nullptr, &act);
            }
        };
    }
    {
        Tweak& t = Add(L"perf.throttle", CAT_PERF, L"Отключить Power Throttling",
            L"Windows перестаёт урезать частоту процессора для фоновых программ (OBS, Discord, стрим). На ноутбуке — больше нагрев.");
        t.rec = true; t.desktopOnly = true;
        t.reg = { RDx(HKLM, L"SYSTEM\\CurrentControlSet\\Control\\Power\\PowerThrottling", L"PowerThrottlingOff", 1) };
    }
    {
        Tweak& t = Add(L"perf.parking", CAT_PERF, L"Отключить парковку ядер процессора",
            L"Все ядра всегда готовы к работе, без задержки на «пробуждение». Применяется к активной схеме питания.");
        t.rec = true; t.desktopOnly = true;
        t.pow = { { SUB_CPU, CPMINCORES, 100, 10 } };
    }
    {
        Tweak& t = Add(L"perf.boost", CAT_PERF, L"Агрессивный турбо-буст процессора",
            L"Процессор быстрее поднимает частоту под нагрузкой. Немного выше температура и энергопотребление.");
        t.risk = RISK_MED;
        t.pow = { { SUB_CPU, BOOSTMODE, 2, 1 } };
    }
    {
        Tweak& t = Add(L"perf.usb", CAT_PERF, L"Отключить энергосбережение USB",
            L"USB-порты не засыпают: убирает «отваливание» мыши, клавиатуры и гарнитуры и задержку при их пробуждении.");
        t.rec = true;
        t.pow = { { SUB_USB, USBSUSPEND, 0, 1 } };
    }
    {
        Tweak& t = Add(L"perf.aspm", CAT_PERF, L"Отключить энергосбережение PCI Express",
            L"Видеокарта и NVMe-диск не переходят в режим экономии на шине PCIe — меньше задержек при резком росте нагрузки.");
        t.rec = true; t.desktopOnly = true;
        t.pow = { { SUB_PCIE, PCIEASPM, 0, 1 } };
    }
    {
        Tweak& t = Add(L"perf.bgapps", CAT_PERF, L"Запретить фоновую работу UWP-приложений",
            L"Приложения из Microsoft Store не работают в фоне. Обычные программы (Steam, Discord) не затрагиваются.");
        t.rec = true;
        t.reg = { RDx(HKCU, L"Software\\Microsoft\\Windows\\CurrentVersion\\BackgroundAccessApplications", L"GlobalUserDisabled", 1),
                  RDx(HKCU, L"Software\\Microsoft\\Windows\\CurrentVersion\\Search", L"BackgroundAppGlobalToggle", 0) };
    }
    {
        Tweak& t = Add(L"perf.priosep", CAT_PERF, L"Приоритет активного окна (Win32PrioritySeparation)",
            L"Короткие кванты времени с бустом для программы на переднем плане (значение 0x26). Игра в фокусе получает процессор чаще фоновых задач.");
        t.risk = RISK_MED;
        t.reg = { RD(HKLM, L"SYSTEM\\CurrentControlSet\\Control\\PriorityControl", L"Win32PrioritySeparation", 0x26, 2) };
    }
    {
        Tweak& t = Add(L"perf.timer", CAT_PERF, L"Глобальный высокоточный таймер",
            L"Возвращает поведение таймера Windows 10: запрос точного таймера от одной программы действует на всю систему. Может снизить задержку в части игр, увеличивает энергопотребление.");
        t.risk = RISK_MED; t.reboot = true;
        t.reg = { RDx(HKLM, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\kernel", L"GlobalTimerResolutionRequests", 1) };
    }
    {
        Tweak& t = Add(L"perf.faststart", CAT_PERF, L"Отключить быстрый запуск",
            L"Выключение становится «настоящим»: драйверы и ядро загружаются начисто. Лечит странные баги после сна; загрузка чуть дольше.");
        t.reboot = true;
        t.reg = { RD(HKLM, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Power", L"HiberbootEnabled", 0, 1) };
    }

    // ==================================================== ИГРЫ
    {
        Tweak& t = Add(L"games.mode", CAT_GAMES, L"Игровой режим Windows",
            L"Windows отдаёт ресурсы игре и не устанавливает обновления и драйверы во время игры.");
        t.rec = true;
        t.reg = { RDx(HKCU, GBAR, L"AutoGameModeEnabled", 1), RDx(HKCU, GBAR, L"AllowAutoGameMode", 1) };
    }
    {
        Tweak& t = Add(L"games.dvr", CAT_GAMES, L"Отключить фоновую запись Xbox Game Bar (Game DVR)",
            L"Фоновая запись последних минут геймплея постоянно нагружает видеокарту. Один из твиков с реальным приростом FPS на слабых ПК. Запись через Game Bar перестанет работать.");
        t.rec = true;
        t.reg = { RD(HKCU, GCS, L"GameDVR_Enabled", 0, 1),
                  RDx(HKCU, L"Software\\Microsoft\\Windows\\CurrentVersion\\GameDVR", L"AppCaptureEnabled", 0),
                  RDx(HKLM, L"SOFTWARE\\Policies\\Microsoft\\Windows\\GameDVR", L"AllowGameDVR", 0) };
    }
    {
        Tweak& t = Add(L"games.mmcss", CAT_GAMES, L"Высокий приоритет игр в планировщике (MMCSS)",
            L"Меньше процессорного времени резервируется под фон, задачи категории «Игры» получают высокий приоритет CPU, GPU и диска.");
        t.rec = true;
        t.reg = { RD(HKLM, MM, L"SystemResponsiveness", 10, 20),
                  RD(HKLM, GAMES, L"GPU Priority", 8, 8),
                  RD(HKLM, GAMES, L"Priority", 6, 2),
                  RS(HKLM, GAMES, L"Scheduling Category", L"High", L"Medium"),
                  RS(HKLM, GAMES, L"SFIO Priority", L"High", L"Normal") };
    }
    {
        Tweak& t = Add(L"games.gamebar", CAT_GAMES, L"Game Bar не открывается кнопкой геймпада",
            L"Кнопка Xbox на геймпаде больше не вызывает оверлей посреди игры, и пропадают подсказки Game Bar при запуске игр.");
        t.reg = { RD(HKCU, GBAR, L"UseNexusForGameBarEnabled", 0, 1), RD(HKCU, GBAR, L"ShowStartupPanel", 0, 1) };
    }
    {
        Tweak& t = Add(L"games.fso", CAT_GAMES, L"Отключить оптимизацию во весь экран (FSO)",
            L"Возвращает классический эксклюзивный полноэкранный режим. В старых играх на DX9/DX11 иногда снижает задержку; в Windows 11 чаще не нужно — проверяйте замером.");
        t.risk = RISK_HIGH;
        t.reg = { RD(HKCU, GCS, L"GameDVR_FSEBehaviorMode", 2, 0), RD(HKCU, GCS, L"GameDVR_HonorUserFSEBehaviorMode", 1, 0),
                  RDx(HKCU, GCS, L"GameDVR_FSEBehavior", 2), RD(HKCU, GCS, L"GameDVR_DXGIHonorFSEWindowsCompatible", 1, 0) };
    }

    // ==================================================== ВИДЕОКАРТА
    {
        Tweak& t = Add(L"gpu.windowed", CAT_GPU, L"Оптимизация оконных игр (Flip Model + VRR)",
            L"Игры в окне без рамки получают современную модель вывода: задержка как в полноэкранном режиме, работает G-Sync/FreeSync. Функция Windows 11.");
        t.rec = true;
        t.reg = { RSx(HKCU, L"Software\\Microsoft\\DirectX\\UserGpuPreferences", L"DirectXUserGlobalSettings", L"SwapEffectUpgradeEnable=1;VRROptimizeEnable=1;") };
    }
    {
        Tweak& t = Add(L"gpu.hags", CAT_GPU, L"Аппаратное планирование GPU (HAGS)",
            L"Видеокарта сама управляет своей памятью и очередью. Нужно для DLSS Frame Generation. На старых картах и драйверах иногда даёт статтеры.");
        t.risk = RISK_MED; t.reboot = true;
        t.reg = { RD(HKLM, GD, L"HwSchMode", 2, 1) };
    }
    {
        Tweak& t = Add(L"gpu.mpo", CAT_GPU, L"Отключить Multi-Plane Overlay (MPO)",
            L"Рекомендация NVIDIA и AMD при мерцании экрана, чёрных вспышках и статтерах в браузере/оверлеях. Включайте, только если есть такие проблемы.");
        t.risk = RISK_MED; t.reboot = true;
        t.reg = { RDx(HKLM, L"SOFTWARE\\Microsoft\\Windows\\Dwm", L"OverlayTestMode", 5) };
    }
    {
        Tweak& t = Add(L"gpu.tdr", CAT_GPU, L"Увеличить таймаут драйвера (TDR) до 8 секунд",
            L"Меньше вылетов «видеодрайвер перестал отвечать» в тяжёлых сценах и при рендеринге. Если драйвер реально завис, экран восстановится позже.");
        t.risk = RISK_MED; t.reboot = true;
        t.reg = { RDx(HKLM, GD, L"TdrDelay", 8) };
    }
    {
        Tweak& t = Add(L"gpu.wudrivers", CAT_GPU, L"Запретить Windows Update менять драйверы",
            L"Windows не будет «откатывать» ваш драйвер NVIDIA/AMD на старую версию. Драйверы всех устройств придётся обновлять вручную.");
        t.risk = RISK_MED;
        t.reg = { RDx(HKLM, L"SOFTWARE\\Policies\\Microsoft\\Windows\\WindowsUpdate", L"ExcludeWUDriversInQualityUpdate", 1) };
    }

    // ==================================================== СЕТЬ
    {
        Tweak& t = Add(L"net.throttle", CAT_NET, L"Отключить ограничение сетевых пакетов (NetworkThrottlingIndex)",
            L"Есть почти в каждом платном паке. Windows перестаёт ограничивать обработку сетевого трафика, пока играет звук или видео. Независимые замеры снижения задержки не показали, в части случаев она растёт — поэтому твик больше не рекомендуется. Проверяйте замером.");
        t.risk = RISK_MED;
        t.reg = { RD(HKLM, MM, L"NetworkThrottlingIndex", 0xFFFFFFFF, 10) };
    }
    {
        Tweak& t = Add(L"net.dop2p", CAT_NET, L"Отключить раздачу обновлений другим ПК",
            L"Delivery Optimization не отдаёт обновления Windows через ваш интернет другим компьютерам — канал не забивается в фоне.");
        t.rec = true;
        t.reg = { RDx(HKLM, L"SOFTWARE\\Policies\\Microsoft\\Windows\\DeliveryOptimization", L"DODownloadMode", 0) };
    }
    {
        Tweak& t = Add(L"net.bgdl", CAT_NET, L"Ограничить фоновую загрузку обновлений (10% канала)",
            L"Windows Update и Microsoft Store качают обновления в фоне не быстрее 10% скорости интернета — меньше лагов и пинга, если обновление началось во время игры. Когда вы сами нажимаете «Проверить обновления», скорость не ограничена.");
        t.rec = true;
        t.reg = { RDx(HKLM, L"SOFTWARE\\Policies\\Microsoft\\Windows\\DeliveryOptimization", L"DOPercentageMaxBackgroundBandwidth", 10) };
    }
    {
        Tweak& t = Add(L"net.nagle", CAT_NET, L"Отключить алгоритм Нейгла (TCP)",
            L"Пакеты отправляются сразу, без накопления. Снижает пинг в онлайн-играх на TCP (WoW, LoL, MMO). Шутеры на UDP не затрагивает.");
        t.risk = RISK_MED;
        t.dyn = [] {
            std::vector<RegOp> ops;
            for (auto& p : ActiveInterfaces()) { ops.push_back(RDx(HKLM, p, L"TcpAckFrequency", 1)); ops.push_back(RDx(HKLM, p, L"TCPNoDelay", 1)); }
            return ops;
        };
    }
    {
        Tweak& t = Add(L"net.nicpower", CAT_NET, L"Отключить энергосбережение сетевой карты",
            L"Выключает Energy Efficient Ethernet, Green Ethernet и отключение адаптера для экономии. Меньше скачков пинга и обрывов.");
        t.risk = RISK_MED; t.reboot = true;
        t.dyn = [] {
            std::vector<RegOp> ops;
            static const wchar_t* kw[] = { L"*EEE", L"EEELinkAdvertisement", L"AdvancedEEE", L"EnableGreenEthernet", L"GigaLite", L"PowerSavingMode", L"*SelectiveSuspend" };
            for (auto& k : RegSubkeys(HKLM, NETCLASS)) {
                if (k.size() != 4) continue;
                std::wstring p = NETCLASS + L"\\" + k, dev, v;
                if (!RegReadSz(HKLM, p, L"DeviceInstanceID", dev) || _wcsnicmp(dev.c_str(), L"PCI\\", 4) != 0) continue;
                ops.push_back(RDx(HKLM, p, L"PnPCapabilities", 24));
                for (auto w : kw) if (RegReadSz(HKLM, p, w, v)) ops.push_back(RS(HKLM, p, w, L"0", L"1"));
            }
            return ops;
        };
    }
    {
        Tweak& t = Add(L"net.dns", CAT_NET, L"DNS Cloudflare 1.1.1.1",
            L"Быстрые DNS-серверы вместо серверов провайдера: сайты и лаунчеры быстрее находят адреса. На пинг в игре не влияет.");
        t.risk = RISK_MED; t.reboot = true;
        t.dyn = [] {
            std::vector<RegOp> ops;
            for (auto& p : ActiveInterfaces()) ops.push_back(RS(HKLM, p, L"NameServer", L"1.1.1.1,1.0.0.1", L""));
            return ops;
        };
        t.refresh = [] { RunHidden(L"ipconfig.exe /flushdns"); };
    }

    // ==================================================== ВВОД
    {
        Tweak& t = Add(L"input.accel", CAT_INPUT, L"Отключить ускорение мыши",
            L"Курсор двигается строго пропорционально движению руки: стабильная мышечная память и аим. Применяется сразу.");
        t.rec = true;
        t.reg = { RS(HKCU, MOUSE, L"MouseSpeed", L"0", L"1"), RS(HKCU, MOUSE, L"MouseThreshold1", L"0", L"6"), RS(HKCU, MOUSE, L"MouseThreshold2", L"0", L"10") };
        t.refresh = [MOUSE] {
            int m[3] = { SzInt(HKCU, MOUSE, L"MouseThreshold1", 6), SzInt(HKCU, MOUSE, L"MouseThreshold2", 10), SzInt(HKCU, MOUSE, L"MouseSpeed", 1) };
            SystemParametersInfoW(SPI_SETMOUSE, 0, m, SPIF_SENDCHANGE);
        };
    }
    {
        Tweak& t = Add(L"input.sticky", CAT_INPUT, L"Отключить залипание клавиш",
            L"Пятикратное нажатие Shift и удержание клавиш больше не выкидывает из игры окном «Залипание / Фильтрация клавиш».");
        t.rec = true;
        const std::wstring A = L"Control Panel\\Accessibility\\";
        t.reg = { RS(HKCU, A + L"StickyKeys", L"Flags", L"506", L"510"), RS(HKCU, A + L"ToggleKeys", L"Flags", L"58", L"62"),
                  RS(HKCU, A + L"Keyboard Response", L"Flags", L"122", L"126") };
        t.refresh = [A] {
            STICKYKEYS sk{ sizeof sk }; SystemParametersInfoW(SPI_GETSTICKYKEYS, sizeof sk, &sk, 0);
            sk.dwFlags = SzInt(HKCU, A + L"StickyKeys", L"Flags", 510); SystemParametersInfoW(SPI_SETSTICKYKEYS, sizeof sk, &sk, SPIF_SENDCHANGE);
            TOGGLEKEYS tk{ sizeof tk }; SystemParametersInfoW(SPI_GETTOGGLEKEYS, sizeof tk, &tk, 0);
            tk.dwFlags = SzInt(HKCU, A + L"ToggleKeys", L"Flags", 62); SystemParametersInfoW(SPI_SETTOGGLEKEYS, sizeof tk, &tk, SPIF_SENDCHANGE);
            FILTERKEYS fk{ sizeof fk }; SystemParametersInfoW(SPI_GETFILTERKEYS, sizeof fk, &fk, 0);
            fk.dwFlags = SzInt(HKCU, A + L"Keyboard Response", L"Flags", 126); SystemParametersInfoW(SPI_SETFILTERKEYS, sizeof fk, &fk, SPIF_SENDCHANGE);
        };
    }
    {
        Tweak& t = Add(L"input.kbd", CAT_INPUT, L"Минимальная задержка повтора клавиш",
            L"Повтор символа начинается через 0.25 с удержания вместо 0.5 с. Если при наборе появляются двойные буквы — не включайте или откатите.");
        t.risk = RISK_MED;
        t.reg = { RS(HKCU, L"Control Panel\\Keyboard", L"KeyboardDelay", L"0", L"1"), RS(HKCU, L"Control Panel\\Keyboard", L"KeyboardSpeed", L"31", L"31") };
        t.refresh = [] {
            SystemParametersInfoW(SPI_SETKEYBOARDDELAY, SzInt(HKCU, L"Control Panel\\Keyboard", L"KeyboardDelay", 1), nullptr, SPIF_SENDCHANGE);
            SystemParametersInfoW(SPI_SETKEYBOARDSPEED, SzInt(HKCU, L"Control Panel\\Keyboard", L"KeyboardSpeed", 31), nullptr, SPIF_SENDCHANGE);
        };
    }
    {
        Tweak& t = Add(L"input.sens", CAT_INPUT, L"Скорость указателя 6/11 (1:1)",
            L"Стандартная скорость курсора Windows: каждый отсчёт сенсора — ровно один пиксель, без пропусков. Чувствительность меняйте в DPI мыши и в игре.");
        t.reg = { RS(HKCU, MOUSE, L"MouseSensitivity", L"10", L"10") };
        t.refresh = [MOUSE] { SystemParametersInfoW(SPI_SETMOUSESPEED, 0, (PVOID)(INT_PTR)SzInt(HKCU, MOUSE, L"MouseSensitivity", 10), SPIF_SENDCHANGE); };
    }

    // ==================================================== ПАМЯТЬ И ДИСК
    {
        Tweak& t = Add(L"mem.trim", CAT_MEM, L"Включить TRIM для SSD",
            L"Windows сообщает SSD об удалённых данных — скорость записи не деградирует со временем. Обычно уже включено.");
        t.rec = true;
        t.reg = { RD(HKLM, FS, L"DisableDeleteNotification", 0, 0) };
    }
    {
        Tweak& t = Add(L"mem.lastaccess", CAT_MEM, L"Не обновлять время последнего доступа к файлам",
            L"NTFS не делает лишнюю запись на диск при каждом чтении файла. Ускоряет работу с тысячами мелких файлов игр.");
        t.rec = true;
        t.reg = { RD(HKLM, FS, L"NtfsDisableLastAccessUpdate", 0x80000001, 0x80000002) };
    }
    {
        Tweak& t = Add(L"mem.83", CAT_MEM, L"Отключить короткие имена файлов 8.3",
            L"NTFS не создаёт устаревшие имена вида PROGRA~1 для каждого нового файла — быстрее создание файлов в больших папках.");
        t.rec = true;
        t.reg = { RD(HKLM, FS, L"NtfsDisable8dot3NameCreation", 1, 2) };
    }
    {
        Tweak& t = Add(L"mem.hiber", CAT_MEM, L"Отключить гибернацию",
            L"Удаляет файл hiberfil.sys (освобождает гигабайты на системном диске) и вместе с ним быстрый запуск. Режим «Сон» продолжит работать.");
        t.desktopOnly = true;
        t.check = [] { DWORD v; return RegReadDword(HKLM, L"SYSTEM\\CurrentControlSet\\Control\\Power", L"HibernateEnabled", v) && v == 0; };
        t.apply = [] { RunHidden(L"powercfg.exe /hibernate off"); };
        t.revert = [] { RunHidden(L"powercfg.exe /hibernate on"); };
    }
    {
        Tweak& t = Add(L"mem.pagingexec", CAT_MEM, L"Держать ядро и драйверы в оперативной памяти",
            L"Код ядра Windows не выгружается в файл подкачки. Имеет смысл при 16 ГБ ОЗУ и больше.");
        t.risk = RISK_MED; t.reboot = true;
        t.reg = { RD(HKLM, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Memory Management", L"DisablePagingExecutive", 1, 0) };
    }

    // ==================================================== ИНТЕРФЕЙС
    {
        Tweak& t = Add(L"ui.menudelay", CAT_UI, L"Мгновенное открытие меню",
            L"Убирает задержку 400 мс перед раскрытием подменю.");
        t.rec = true;
        t.reg = { RS(HKCU, DESK, L"MenuShowDelay", L"0", L"400") };
        t.refresh = [DESK] { SystemParametersInfoW(SPI_SETMENUSHOWDELAY, SzInt(HKCU, DESK, L"MenuShowDelay", 400), nullptr, SPIF_SENDCHANGE); };
    }
    {
        Tweak& t = Add(L"ui.startdelay", CAT_UI, L"Убрать задержку автозагрузки",
            L"Программы из автозагрузки стартуют сразу после входа, без искусственной паузы в несколько секунд.");
        t.rec = true;
        t.reg = { RDx(HKCU, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Serialize", L"StartupDelayInMSec", 0) };
    }
    {
        Tweak& t = Add(L"ui.bing", CAT_UI, L"Убрать Bing и интернет-результаты из поиска «Пуск»",
            L"Поиск в меню «Пуск» ищет только на компьютере: работает быстрее и не открывает Edge.");
        t.rec = true;
        t.reg = { RDx(HKCU, L"Software\\Policies\\Microsoft\\Windows\\Explorer", L"DisableSearchBoxSuggestions", 1),
                  RDx(HKCU, L"Software\\Microsoft\\Windows\\CurrentVersion\\Search", L"BingSearchEnabled", 0) };
    }
    {
        Tweak& t = Add(L"ui.widgets", CAT_UI, L"Отключить виджеты (новости и погода)",
            L"Процесс виджетов на базе WebView постоянно висит в памяти и подгружает новости.");
        t.rec = true;
        t.reg = { RDx(HKLM, L"SOFTWARE\\Policies\\Microsoft\\Dsh", L"AllowNewsAndInterests", 0) };
    }
    {
        Tweak& t = Add(L"ui.transparency", CAT_UI, L"Отключить прозрачность",
            L"Панель задач и меню без эффекта акрила — чуть меньше нагрузка на GPU на слабых системах.");
        t.reg = { RD(HKCU, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"EnableTransparency", 0, 1) };
        t.refresh = Broadcast;
    }
    {
        Tweak& t = Add(L"ui.anim", CAT_UI, L"Отключить анимации окон и панели задач",
            L"Окна сворачиваются и разворачиваются мгновенно.");
        t.reg = { RS(HKCU, DESK + L"\\WindowMetrics", L"MinAnimate", L"0", L"1"), RD(HKCU, ADV, L"TaskbarAnimations", 0, 1) };
        t.refresh = [DESK] {
            ANIMATIONINFO ai{ sizeof ai, SzInt(HKCU, DESK + L"\\WindowMetrics", L"MinAnimate", 1) };
            SystemParametersInfoW(SPI_SETANIMATION, sizeof ai, &ai, SPIF_SENDCHANGE);
            Broadcast();
        };
    }
    {
        Tweak& t = Add(L"ui.visualfx", CAT_UI, L"Визуальные эффекты: наилучшее быстродействие",
            L"Отключает тени, сглаживание и анимации интерфейса. Windows станет заметно проще на вид; в играх почти ничего не даёт.");
        t.risk = RISK_MED;
        t.reg = { RD(HKCU, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\VisualEffects", L"VisualFXSetting", 2, 0) };
        t.refresh = Broadcast;
    }
    {
        Tweak& t = Add(L"ui.classicmenu", CAT_UI, L"Классическое контекстное меню (Windows 11)",
            L"Правый клик сразу показывает полное меню без пункта «Показать дополнительные параметры». Нужен перезапуск проводника (вкладка «Инструменты»).");
        t.win11Only = true;
        t.check = [] { return RegKeyExists(HKCU, L"Software\\Classes\\CLSID\\{86ca1aa0-34aa-4e8b-a509-50c905bae2a2}\\InprocServer32"); };
        t.apply = [] { RegWriteSz(HKCU, L"Software\\Classes\\CLSID\\{86ca1aa0-34aa-4e8b-a509-50c905bae2a2}\\InprocServer32", L"", L""); };
        t.revert = [] { RegDeleteTreeW(HKCU, L"Software\\Classes\\CLSID\\{86ca1aa0-34aa-4e8b-a509-50c905bae2a2}"); };
    }
    {
        Tweak& t = Add(L"ui.ext", CAT_UI, L"Показывать расширения файлов",
            L"Видно, что «фото.jpg.exe» — это программа, а не картинка. Полезно для безопасности.");
        t.reg = { RD(HKCU, ADV, L"HideFileExt", 0, 1) };
        t.refresh = Broadcast;
    }

    // ==================================================== КОНФИДЕНЦИАЛЬНОСТЬ
    {
        Tweak& t = Add(L"priv.telemetry", CAT_PRIVACY, L"Минимальная телеметрия",
            L"Политика сбора диагностических данных на минимальный уровень. Меньше фоновой активности и сетевого трафика.");
        t.rec = true;
        t.reg = { RDx(HKLM, L"SOFTWARE\\Policies\\Microsoft\\Windows\\DataCollection", L"AllowTelemetry", 0) };
    }
    {
        Tweak& t = Add(L"priv.adid", CAT_PRIVACY, L"Отключить рекламный идентификатор",
            L"Приложения не получают ваш ID для персональной рекламы.");
        t.rec = true;
        t.reg = { RD(HKCU, L"Software\\Microsoft\\Windows\\CurrentVersion\\AdvertisingInfo", L"Enabled", 0, 1) };
    }
    {
        Tweak& t = Add(L"priv.ads", CAT_PRIVACY, L"Убрать рекламу и автоустановку приложений",
            L"Нет «рекомендаций» в «Пуске», советов, рекламы OneDrive в проводнике и тихой установки Candy Crush и подобного.");
        t.rec = true;
        for (auto n : { L"SilentInstalledAppsEnabled", L"SystemPaneSuggestionsEnabled", L"SoftLandingEnabled", L"SubscribedContent-338388Enabled",
                        L"SubscribedContent-338389Enabled", L"SubscribedContent-353694Enabled", L"SubscribedContent-353696Enabled" })
            t.reg.push_back(RD(HKCU, CDM, n, 0, 1));
        t.reg.push_back(RD(HKCU, ADV, L"ShowSyncProviderNotifications", 0, 1));
    }
    {
        Tweak& t = Add(L"priv.tailored", CAT_PRIVACY, L"Отключить персонализацию по диагностическим данным",
            L"Microsoft не подбирает советы и предложения на основе собранной о вас диагностики.");
        t.rec = true;
        t.reg = { RD(HKCU, L"Software\\Microsoft\\Windows\\CurrentVersion\\Privacy", L"TailoredExperiencesWithDiagnosticDataEnabled", 0, 1) };
    }
    {
        Tweak& t = Add(L"priv.activity", CAT_PRIVACY, L"Отключить историю действий",
            L"Windows не записывает открытые файлы, сайты и программы в журнал активности и не отправляет его в облако.");
        t.rec = true;
        const std::wstring P = L"SOFTWARE\\Policies\\Microsoft\\Windows\\System";
        t.reg = { RDx(HKLM, P, L"PublishUserActivities", 0), RDx(HKLM, P, L"UploadUserActivities", 0), RDx(HKLM, P, L"EnableActivityFeed", 0) };
    }
    {
        Tweak& t = Add(L"priv.input", CAT_PRIVACY, L"Не собирать рукописный и клавиатурный ввод",
            L"Отключает «улучшение распознавания» — сбор того, что вы печатаете и пишете пером.");
        t.rec = true;
        t.reg = { RD(HKCU, L"Software\\Microsoft\\InputPersonalization", L"RestrictImplicitInkCollection", 1, 0),
                  RD(HKCU, L"Software\\Microsoft\\InputPersonalization", L"RestrictImplicitTextCollection", 1, 0),
                  RD(HKCU, L"Software\\Microsoft\\InputPersonalization\\TrainedDataStore", L"HarvestContacts", 0, 1) };
    }
    {
        Tweak& t = Add(L"priv.feedback", CAT_PRIVACY, L"Не спрашивать отзывы",
            L"Windows перестаёт показывать опросы «Оцените Windows».");
        t.rec = true;
        t.reg = { RDx(HKCU, L"Software\\Microsoft\\Siuf\\Rules", L"NumberOfSIUFInPeriod", 0) };
    }
    {
        Tweak& t = Add(L"priv.recall", CAT_PRIVACY, L"Отключить Recall (снимки экрана ИИ)",
            L"Запрещает функции Windows сохранять снимки экрана для ИИ-поиска по истории (Copilot+ PC).");
        t.win11Only = true;
        t.rec = true;
        t.reg = { RDx(HKCU, L"Software\\Policies\\Microsoft\\Windows\\WindowsAI", L"DisableAIDataAnalysis", 1) };
    }
    {
        Tweak& t = Add(L"priv.wer", CAT_PRIVACY, L"Отключить отчёты об ошибках",
            L"Вылеты программ не отправляются в Microsoft и не копятся на диске. Минус — сложнее диагностировать проблемы.");
        t.risk = RISK_MED;
        t.reg = { RDx(HKLM, L"SOFTWARE\\Microsoft\\Windows\\Windows Error Reporting", L"Disabled", 1) };
    }
    {
        Tweak& t = Add(L"priv.trackprogs", CAT_PRIVACY, L"Не отслеживать запуск программ",
            L"Windows не ведёт статистику запускаемых приложений. Пропадёт список «часто используемых» в «Пуске».");
        t.reg = { RD(HKCU, ADV, L"Start_TrackProgs", 0, 1) };
    }

    // ==================================================== СЛУЖБЫ
    auto S = [](const wchar_t* id, const wchar_t* title, const wchar_t* desc, std::vector<SvcOp> svcs, bool rec, int risk) {
        Tweak& t = Add(id, CAT_SERVICES, title, desc);
        t.svc = svcs; t.rec = rec; t.risk = risk;
    };
    const DWORD DIS = SERVICE_DISABLED, MAN = SERVICE_DEMAND_START, AUTO = SERVICE_AUTO_START;
    S(L"svc.diagtrack", L"Телеметрия: DiagTrack и dmwappushservice",
      L"Службы сбора и отправки диагностики. Постоянно работают в фоне и пишут на диск.",
      { { L"DiagTrack", DIS, AUTO, false }, { L"dmwappushservice", DIS, MAN, false } }, true, RISK_SAFE);
    S(L"svc.nvtelemetry", L"Телеметрия NVIDIA",
      L"Служба сбора данных NVIDIA (есть на старых драйверах). На работу видеокарты не влияет.",
      { { L"NvTelemetryContainer", DIS, AUTO, false } }, true, RISK_SAFE);
    S(L"svc.maps", L"Диспетчер скачанных карт",
      L"Обновляет офлайн-карты приложения «Карты», которым почти никто не пользуется.",
      { { L"MapsBroker", DIS, AUTO, true } }, true, RISK_SAFE);
    S(L"svc.retaildemo", L"Демонстрационный режим магазина",
      L"Служба для выставочных образцов в магазинах электроники.",
      { { L"RetailDemo", DIS, MAN, false } }, true, RISK_SAFE);
    S(L"svc.fax", L"Факс",
      L"Служба отправки факсов.",
      { { L"Fax", DIS, MAN, false } }, true, RISK_SAFE);
    S(L"svc.sysmain", L"SysMain (Superfetch)",
      L"Заранее подгружает часто используемые программы в память. На SSD пользы мало и бывают всплески нагрузки на диск; на HDD — лучше оставить.",
      { { L"SysMain", DIS, AUTO, false } }, false, RISK_MED);
    S(L"svc.search", L"Индексирование поиска Windows",
      L"Убирает фоновую индексацию файлов. Поиск по содержимому в проводнике и «Пуске» станет медленным.",
      { { L"WSearch", DIS, AUTO, true } }, false, RISK_MED);
    S(L"svc.pca", L"Помощник по совместимости программ",
      L"Следит за запуском старых программ и предлагает «исправить совместимость».",
      { { L"PcaSvc", DIS, AUTO, false } }, false, RISK_SAFE);
    S(L"svc.geo", L"Служба геолокации",
      L"Приложения не смогут определять местоположение (погода, карты, «Найти устройство»).",
      { { L"lfsvc", DIS, MAN, false } }, false, RISK_MED);
    S(L"svc.print", L"Диспетчер печати",
      L"Только если у вас нет принтера: после отключения печать (и «Печать в PDF») работать не будет.",
      { { L"Spooler", DIS, AUTO, false } }, false, RISK_MED);
    S(L"svc.xbox", L"Службы Xbox",
      L"Только если не играете через Xbox App / Game Pass и не используете аксессуары Xbox: иначе игры и сохранения перестанут работать.",
      { { L"XblAuthManager", DIS, MAN, false }, { L"XblGameSave", DIS, MAN, false }, { L"XboxNetApiSvc", DIS, MAN, false }, { L"XboxGipSvc", DIS, MAN, false } },
      false, RISK_HIGH);
    S(L"svc.diaghub", L"Сборщик диагностического концентратора",
      L"Собирает трассировки для инструментов разработчика Visual Studio. Обычному пользователю не нужен.",
      { { L"diagnosticshub.standardcollector.service", DIS, MAN, false } }, true, RISK_SAFE);
    S(L"svc.wmpnet", L"Общий доступ к библиотеке Windows Media",
      L"Раздаёт медиатеку Windows Media Player по локальной сети.",
      { { L"WMPNetworkSvc", DIS, MAN, false } }, true, RISK_SAFE);
    S(L"svc.insider", L"Программа предварительной оценки Windows",
      L"Нужна только участникам Windows Insider.",
      { { L"wisvc", DIS, MAN, false } }, true, RISK_SAFE);
    S(L"svc.trkwks", L"Клиент отслеживания изменившихся связей",
      L"Отслеживает перемещение файлов NTFS для обновления ярлыков в домене. Дома не нужен.",
      { { L"TrkWks", DIS, AUTO, false } }, false, RISK_SAFE);
    S(L"svc.wpc", L"Родительский контроль",
      L"Ограничения Microsoft Family для детских учётных записей.",
      { { L"WpcMonSvc", DIS, MAN, false } }, false, RISK_SAFE);
    S(L"svc.payments", L"Платежи и NFC",
      L"Служба платежей через NFC и кошелька. На ПК без NFC не используется.",
      { { L"SEMgrSvc", DIS, MAN, false } }, false, RISK_SAFE);
    S(L"svc.iphlp", L"Вспомогательная служба IP (IPv6-туннели)",
      L"Туннели Teredo и 6to4. Может понадобиться для голосового чата Xbox, некоторых VPN и P2P-игр.",
      { { L"iphlpsvc", DIS, AUTO, false } }, false, RISK_MED);
    S(L"svc.dps", L"Службы политики диагностики",
      L"Автоматическая диагностика проблем. После отключения не работают «Средства устранения неполадок».",
      { { L"DPS", DIS, AUTO, false }, { L"WdiServiceHost", DIS, MAN, false }, { L"WdiSystemHost", DIS, MAN, false } }, false, RISK_MED);

    // ==================================================== дополнительные: производительность и игры
    {
        Tweak& t = Add(L"perf.edge", CAT_PERF, L"Запретить Edge работать в фоне",
            L"Отключает «Ускорение запуска» и фоновый режим Microsoft Edge: его процессы больше не висят в памяти, когда браузер закрыт.");
        t.rec = true;
        t.reg = { RDx(HKLM, L"SOFTWARE\\Policies\\Microsoft\\Edge", L"StartupBoostEnabled", 0),
                  RDx(HKLM, L"SOFTWARE\\Policies\\Microsoft\\Edge", L"BackgroundModeEnabled", 0) };
    }
    {
        Tweak& t = Add(L"games.noreboot", CAT_GAMES, L"Без автоперезагрузки после обновлений",
            L"Windows не перезагрузит ПК посреди игры или ночной загрузки, пока вы в системе. Обновления по-прежнему ставятся.");
        t.rec = true;
        t.reg = { RDx(HKLM, L"SOFTWARE\\Policies\\Microsoft\\Windows\\WindowsUpdate\\AU", L"NoAutoRebootWithLoggedOnUsers", 1) };
    }
    {
        Tweak& t = Add(L"games.prio", CAT_GAMES, L"Высокий приоритет процессора для популярных игр",
            L"CS2, Dota 2, Fortnite, Apex, GTA V, Rust, PUBG, Overwatch 2, Deadlock, Roblox, Minecraft (Bedrock) запускаются с приоритетом «Высокий» — меньше просадок, когда в фоне что-то работает.");
        t.risk = RISK_MED;
        t.dyn = [] {
            std::vector<RegOp> ops;
            for (auto exe : { L"cs2.exe", L"dota2.exe", L"FortniteClient-Win64-Shipping.exe", L"r5apex.exe", L"r5apex_dx12.exe", L"GTA5.exe",
                              L"GTA5_Enhanced.exe", L"RustClient.exe", L"TslGame.exe", L"Overwatch.exe", L"project8.exe", L"RobloxPlayerBeta.exe", L"Minecraft.Windows.exe" })
                ops.push_back(RDx(HKLM, std::wstring(L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Image File Execution Options\\") + exe + L"\\PerfOptions", L"CpuPriorityClass", 3));
            return ops;
        };
    }

    // ==================================================== ПРИЛОЖЕНИЯ
    struct App { const wchar_t* pkg; const wchar_t* title; const wchar_t* desc; const wchar_t* search; bool rec; };
    static const App apps[] = {
        { L"Microsoft.BingNews", L"Новости (Microsoft News)", L"Лента новостей MSN.", L"Microsoft News", true },
        { L"Microsoft.BingWeather", L"Погода (MSN Погода)", L"Приложение погоды MSN.", L"MSN Weather", false },
        { L"Microsoft.BingSearch", L"Поиск Bing", L"Отдельное приложение поиска Bing.", L"Bing", true },
        { L"Microsoft.MicrosoftSolitaireCollection", L"Microsoft Solitaire Collection", L"Пасьянсы с рекламой и подпиской.", L"Solitaire Collection", true },
        { L"Microsoft.GetHelp", L"Техническая поддержка", L"Приложение «Получить помощь».", L"Get Help", true },
        { L"Microsoft.Getstarted", L"Советы", L"Подсказки по Windows.", L"Microsoft Tips", true },
        { L"Microsoft.MicrosoftOfficeHub", L"Microsoft 365 (Office Hub)", L"Ярлык-реклама подписки Microsoft 365. Сам Office не затрагивается.", L"Microsoft 365", true },
        { L"Microsoft.WindowsFeedbackHub", L"Центр отзывов", L"Отправка отзывов в Microsoft.", L"Feedback Hub", true },
        { L"Clipchamp.Clipchamp", L"Clipchamp", L"Видеоредактор Microsoft.", L"Clipchamp", true },
        { L"Microsoft.PowerAutomateDesktop", L"Power Automate", L"Автоматизация рабочих процессов.", L"Power Automate", true },
        { L"Microsoft.WindowsMaps", L"Карты", L"Карты Windows.", L"Windows Maps", true },
        { L"Microsoft.549981C3F5F10", L"Cortana", L"Голосовой помощник, который Microsoft уже закрыла.", L"Cortana", true },
        { L"Microsoft.People", L"Люди", L"Устаревшее приложение контактов.", L"Microsoft People", true },
        { L"Microsoft.Windows.DevHome", L"Dev Home", L"Панель для разработчиков.", L"Dev Home", true },
        { L"Microsoft.MixedReality.Portal", L"Портал смешанной реальности", L"Нужен только для VR-шлемов Windows Mixed Reality.", L"Mixed Reality Portal", true },
        { L"Microsoft.SkypeApp", L"Skype", L"Сервис закрыт Microsoft в 2025 году.", L"Skype", true },
        { L"MSTeams", L"Microsoft Teams (личный)", L"Teams для дома, автозапускается вместе с Windows.", L"Microsoft Teams", false },
        { L"Microsoft.OutlookForWindows", L"Новый Outlook", L"Почтовый клиент Outlook (новый).", L"Outlook", false },
        { L"Microsoft.Copilot", L"Copilot", L"ИИ-помощник Microsoft.", L"Copilot", false },
        { L"Microsoft.Todos", L"Microsoft To Do", L"Списки задач.", L"Microsoft To Do", false },
        { L"Microsoft.YourPhone", L"Связь с телефоном", L"Синхронизация с Android/iPhone.", L"Phone Link", false },
        { L"Microsoft.ZuneVideo", L"Кино и ТВ", L"Старый видеоплеер.", L"Movies TV", false },
    };
    for (auto& a : apps) {
        Tweak& t = Add((std::wstring(L"app.") + a.pkg).c_str(), CAT_APPS, (std::wstring(L"Удалить: ") + a.title).c_str(), a.desc);
        t.rec = a.rec; t.manualRevert = true;
        std::wstring pkg = a.pkg, search = a.search;
        t.check = [pkg] { return !AppInstalled(pkg); };
        t.apply = [pkg] {
            if (!AppInstalled(pkg)) return;
            RunHidden(L"powershell.exe -NoProfile -ExecutionPolicy Bypass -Command \"Get-AppxPackage -Name '" + pkg +
                      L"' | Remove-AppxPackage -ErrorAction SilentlyContinue; Get-AppxProvisionedPackage -Online | Where-Object DisplayName -eq '" + pkg +
                      L"' | Remove-AppxProvisionedPackage -Online -ErrorAction SilentlyContinue | Out-Null\"", nullptr, 180000);
            if (AppInstalled(pkg)) Log(L"   ✗ не удалось удалить " + pkg);
        };
        t.revert = [search] {
            std::wstring q = search; for (auto& c : q) if (c == L' ') c = L'+';
            OpenTarget(L"ms-windows-store://search/?query=" + q);
        };
    }

    // ==================================================== ЭКСПЕРИМЕНТАЛЬНЫЕ
    auto Bcd = [](const wchar_t* id, const wchar_t* title, const wchar_t* desc, const wchar_t* elem, const wchar_t* value, int risk) {
        Tweak& t = Add(id, CAT_EXPERT, title, desc);
        t.risk = risk; t.reboot = true;
        std::wstring e = elem, v = value, tid = id;
        t.check = [e, v] {
            std::wstring cur = BcdValue(e);
            if (v == L"yes") return !cur.empty() && cur != L"no" && cur != L"нет";
            return cur == v;
        };
        t.apply = [e, v, tid] {
            if (!BackupHas(L"B", tid)) BackupPut(L"B", tid, { BcdValue(e) });
            DWORD rc = RunHidden(L"bcdedit.exe /set {current} " + e + L" " + v);
            if (rc != 0) Log(L"   ✗ bcdedit не принял " + e);
            BcdInvalidate();
        };
        t.revert = [e, tid] {
            std::vector<std::wstring> f;
            std::wstring prev = BackupGet(L"B", tid, f) && !f.empty() ? f[0] : L"";
            if (prev.empty()) RunHidden(L"bcdedit.exe /deletevalue {current} " + e);
            else RunHidden(L"bcdedit.exe /set {current} " + e + L" " + prev);
            BackupErase(L"B", tid);
            BcdInvalidate();
        };
    };
    Bcd(L"exp.dyntick", L"Отключить динамический тик ядра (disabledynamictick)",
        L"Таймер ядра тикает постоянно, а не по требованию. Главный твик всех «паков» против задержки; на современных CPU эффект обычно в пределах погрешности, немного выше энергопотребление.",
        L"disabledynamictick", L"yes", RISK_MED);
    Bcd(L"exp.platformtick", L"Платформенный источник тика (useplatformtick)",
        L"Тик ядра берётся от аппаратного таймера платформы вместо синтетического. На одних системах стабильнее frametime, на других — хуже. Проверяйте замером.",
        L"useplatformtick", L"yes", RISK_MED);
    Bcd(L"exp.tsc", L"Улучшенная синхронизация TSC (tscsyncpolicy)",
        L"Более строгая синхронизация счётчика тактов между ядрами процессора.",
        L"tscsyncpolicy", L"enhanced", RISK_MED);
    {
        Tweak& t = Add(L"exp.hpet", CAT_EXPERT, L"Не использовать HPET принудительно (useplatformclock)",
            L"Убирает принудительное использование медленного таймера HPET, если его включил какой-то твикер. По умолчанию в Windows он и так не форсируется.");
        t.risk = RISK_MED; t.reboot = true;
        t.check = [] { return BcdValue(L"useplatformclock").empty(); };
        t.apply = [] {
            std::wstring cur = BcdValue(L"useplatformclock");
            if (cur.empty()) return;
            BackupPut(L"B", L"exp.hpet", { cur });
            RunHidden(L"bcdedit.exe /deletevalue {current} useplatformclock"); BcdInvalidate();
        };
        t.revert = [] {
            std::vector<std::wstring> f;
            if (BackupGet(L"B", L"exp.hpet", f) && !f.empty()) RunHidden(L"bcdedit.exe /set {current} useplatformclock " + f[0]);
            BackupErase(L"B", L"exp.hpet"); BcdInvalidate();
        };
    }
    Bcd(L"exp.hyperv", L"Отключить гипервизор Hyper-V",
        L"Windows загружается без гипервизора: +FPS на системах, где он активен. Перестанут работать WSL2, Docker, Windows Sandbox, эмуляторы Android на Hyper-V и защита VBS. VALORANT и League of Legends могут не запуститься: на части ПК античит Vanguard требует VBS.",
        L"hypervisorlaunchtype", L"off", RISK_HIGH);
    {
        Tweak& t = Add(L"exp.vbs", CAT_EXPERT, L"Отключить VBS и целостность памяти (HVCI)",
            L"Виртуализационная защита ядра стоит до 5–10% FPS — Microsoft сама советует отключать её для игр. Минус: ниже защита от вредоносных драйверов. Если VBS закреплён в UEFI, твик не сработает. VALORANT и League of Legends могут не запуститься: на части ПК античит Vanguard требует эту защиту.");
        t.risk = RISK_HIGH; t.reboot = true;
        t.reg = { RDx(HKLM, L"SYSTEM\\CurrentControlSet\\Control\\DeviceGuard", L"EnableVirtualizationBasedSecurity", 0),
                  RDx(HKLM, L"SYSTEM\\CurrentControlSet\\Control\\DeviceGuard\\Scenarios\\HypervisorEnforcedCodeIntegrity", L"Enabled", 0) };
    }
    {
        Tweak& t = Add(L"exp.spectre", CAT_EXPERT, L"Отключить защиту от Spectre и Meltdown",
            L"Заметный прирост на старых Intel (до 8-го поколения), на Ryzen и новых CPU — почти ноль. Делает систему уязвимой к атакам через процессор, в т.ч. из браузера. Не рекомендуется.");
        t.risk = RISK_HIGH; t.reboot = true;
        const std::wstring MMK = L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Memory Management";
        t.reg = { RDx(HKLM, MMK, L"FeatureSettingsOverride", 3), RDx(HKLM, MMK, L"FeatureSettingsOverrideMask", 3) };
    }
    {
        Tweak& t = Add(L"exp.msi", CAT_EXPERT, L"MSI-режим прерываний для видеокарты",
            L"Видеокарта сообщает о событиях через Message Signaled Interrupts вместо общих линий IRQ. Современные драйверы NVIDIA/AMD обычно уже включают его сами.");
        t.risk = RISK_MED; t.reboot = true;
        t.dyn = [] {
            std::vector<RegOp> ops;
            const std::wstring EP = L"SYSTEM\\CurrentControlSet\\Enum\\PCI";
            for (auto& dev : RegSubkeys(HKLM, EP))
                for (auto& inst : RegSubkeys(HKLM, EP + L"\\" + dev)) {
                    std::wstring p = EP + L"\\" + dev + L"\\" + inst, cls;
                    if (RegReadSz(HKLM, p, L"ClassGUID", cls) && IEq(cls, L"{4d36e968-e325-11ce-bfc1-08002be10318}"))
                        ops.push_back(RDx(HKLM, p + L"\\Device Parameters\\Interrupt Management\\MessageSignaledInterruptProperties", L"MSISupported", 1));
                }
            return ops;
        };
    }
    {
        Tweak& t = Add(L"exp.csrss", CAT_EXPERT, L"Высокий приоритет процесса csrss.exe",
            L"Системный процесс, через который проходит ввод с мыши и клавиатуры, получает высокий приоритет CPU и ввода-вывода. Популярно в паках, измеримый эффект — редкость.");
        t.risk = RISK_MED; t.reboot = true;
        const std::wstring P = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Image File Execution Options\\csrss.exe\\PerfOptions";
        t.reg = { RDx(HKLM, P, L"CpuPriorityClass", 4), RDx(HKLM, P, L"IoPriority", 3) };
    }
    {
        Tweak& t = Add(L"exp.queue", CAT_EXPERT, L"Уменьшить буфер мыши (MouseDataQueueSize 50)",
            L"Очередь событий мыши 50 вместо 100. Эффект на задержку не доказан. Если мышь с опросом 2000–8000 Гц начнёт «прыгать» — откатите. Клавиатура больше не трогается: маленький буфер клавиатуры давал пропуски и ложные нажатия.");
        t.risk = RISK_HIGH; t.reboot = true;
        t.reg = { RD(HKLM, L"SYSTEM\\CurrentControlSet\\Services\\mouclass\\Parameters", L"MouseDataQueueSize", 50, 100) };
        // старые версии ставили KeyboardDataQueueSize = 20 — это вызывало ложные нажатия; возвращаем стандарт
        static bool kbdFixed = false;
        if (!kbdFixed) {
            kbdFixed = true;
            const std::wstring KQ = L"SYSTEM\\CurrentControlSet\\Services\\kbdclass\\Parameters";
            DWORD v = 0;
            if (RegReadDword(HKLM, KQ, L"KeyboardDataQueueSize", v) && v < 50 && RegWriteDword(HKLM, KQ, L"KeyboardDataQueueSize", 100))
                Log(L"🛠 Буфер клавиатуры возвращён к стандартному (100) — после перезагрузки ложные нажатия пропадут");
        }
    }
    {
        Tweak& t = Add(L"exp.svchost", CAT_EXPERT, L"Объединить процессы svchost",
            L"Службы группируются в меньшее число процессов svchost.exe (порог = объём ОЗУ). Меньше процессов в диспетчере задач; минус — сбой одной службы может уронить соседние.");
        t.risk = RISK_MED; t.reboot = true;
        t.dyn = [] {
            MEMORYSTATUSEX m{ sizeof m }; GlobalMemoryStatusEx(&m);
            return std::vector<RegOp>{ RD(HKLM, L"SYSTEM\\CurrentControlSet\\Control", L"SvcHostSplitThresholdInKB", (DWORD)(m.ullTotalPhys / 1024), 0x380000) };
        };
    }

    // ==================================================== дополнительные реальные фиксы
    static const GUID SUB_DISK   = { 0x0012ee47, 0x9041, 0x4b5d, { 0x9b, 0x77, 0x53, 0x5f, 0xba, 0x8b, 0x14, 0x42 } };
    static const GUID DISKIDLE   = { 0x6738e2c4, 0xe8a5, 0x4a42, { 0xb1, 0x6a, 0xe0, 0x40, 0xe7, 0x69, 0x75, 0x6e } };
    static const GUID SUB_SLEEP  = { 0x238c9fa8, 0x0aad, 0x41ed, { 0x83, 0xf4, 0x97, 0xbe, 0x24, 0x2c, 0x8f, 0x20 } };
    static const GUID WAKETIMERS = { 0xbd3b718a, 0x0680, 0x4d9d, { 0x8a, 0xb2, 0xe1, 0xd2, 0xb4, 0xac, 0x80, 0x6d } };
    {
        Tweak& t = Add(L"perf.disksleep", CAT_PERF, L"Не отключать жёсткие диски",
            L"HDD не останавливается через 20 минут простоя. Убирает зависание на 2–5 секунд, когда игра или проводник обращается к «уснувшему» диску.");
        t.rec = true; t.desktopOnly = true;
        t.pow = { { SUB_DISK, DISKIDLE, 0, 1200 } };
    }
    {
        Tweak& t = Add(L"perf.waketimers", CAT_PERF, L"Отключить таймеры пробуждения",
            L"Компьютер не просыпается сам по ночам ради обслуживания и обновлений.");
        t.rec = true;
        t.pow = { { SUB_SLEEP, WAKETIMERS, 0, 1 } };
    }
    {
        Tweak& t = Add(L"perf.shutdown", CAT_PERF, L"Быстрое выключение и закрытие зависших программ",
            L"Windows ждёт зависшие программы и службы 2 секунды вместо 5–20. Выключение заметно быстрее; программы с несохранёнными данными получат меньше времени.");
        t.risk = RISK_MED;
        t.reg = { RS(HKLM, L"SYSTEM\\CurrentControlSet\\Control", L"WaitToKillServiceTimeout", L"2000", L"5000"),
                  RS(HKCU, DESK, L"HungAppTimeout", L"2000", L"5000"), RS(HKCU, DESK, L"WaitToKillAppTimeout", L"5000", L"20000") };
    }
    {
        Tweak& t = Add(L"ui.endtask", CAT_UI, L"Кнопка «Завершить задачу» на панели задач",
            L"Правый клик по зависшей игре на панели задач → «Завершить задачу». Не нужно открывать диспетчер задач. Windows 11.");
        t.win11Only = true;
        t.rec = true;
        t.reg = { RDx(HKCU, ADV + L"\\TaskbarDeveloperSettings", L"TaskbarEndTask", 1) };
        t.refresh = Broadcast;
    }
    {
        Tweak& t = Add(L"ui.startrec", CAT_UI, L"Убрать рекомендации из меню «Пуск»",
            L"Пропадает блок «Рекомендуем» с рекламой приложений и недавними файлами.");
        t.win11Only = true;
        t.rec = true;
        t.reg = { RD(HKCU, ADV, L"Start_IrisRecommendations", 0, 1) };
    }
    {
        Tweak& t = Add(L"ui.copilotbtn", CAT_UI, L"Убрать кнопки Copilot и «Чат» с панели задач",
            L"Меньше лишних значков и фоновых процессов WebView.");
        t.win11Only = true;
        t.rec = true;
        t.reg = { RD(HKCU, ADV, L"ShowCopilotButton", 0, 1), RD(HKCU, ADV, L"TaskbarMn", 0, 1) };
        t.refresh = Broadcast;
    }
    {
        Tweak& t = Add(L"ui.thispc", CAT_UI, L"Проводник открывается на «Этот компьютер»",
            L"Сразу видны диски, а не «Главная» с недавними файлами.");
        t.reg = { RD(HKCU, ADV, L"LaunchTo", 1, 2) };
    }
    {
        Tweak& t = Add(L"mem.storagesense", CAT_MEM, L"Контроль памяти: автоочистка раз в месяц",
            L"Windows сама удаляет временные файлы приложений, когда они не нужны. Корзину и «Загрузки» не трогает.");
        t.rec = true;
        const std::wstring SP = L"Software\\Microsoft\\Windows\\CurrentVersion\\StorageSense\\Parameters\\StoragePolicy";
        t.reg = { RDx(HKCU, SP, L"01", 1), RDx(HKCU, SP, L"04", 1), RDx(HKCU, SP, L"2048", 30) };
    }
    {
        Tweak& t = Add(L"priv.smb1", CAT_PRIVACY, L"Отключить устаревший протокол SMBv1",
            L"Через SMBv1 распространялись WannaCry и NotPetya. Современным сетевым папкам он не нужен.");
        t.rec = true; t.reboot = true;
        t.reg = { RDx(HKLM, L"SYSTEM\\CurrentControlSet\\Services\\LanmanServer\\Parameters", L"SMB1", 0) };
    }
    {
        Tweak& t = Add(L"priv.autoplay", CAT_PRIVACY, L"Отключить автозапуск с флешек и дисков",
            L"Вставленная флешка не запускает программы сама — защита от вирусов-автозапусков.");
        t.rec = true;
        t.reg = { RDx(HKCU, L"Software\\Microsoft\\Windows\\CurrentVersion\\Policies\\Explorer", L"NoDriveTypeAutoRun", 255) };
    }
    {
        Tweak& t = Add(L"priv.lockads", CAT_PRIVACY, L"Убрать рекламу и «факты» на экране блокировки",
            L"Никаких советов, игр и рекламы поверх обоев экрана блокировки.");
        t.rec = true;
        t.reg = { RD(HKCU, CDM, L"RotatingLockScreenOverlayEnabled", 0, 1), RD(HKCU, CDM, L"SubscribedContent-338387Enabled", 0, 1) };
    }
    {
        Tweak& t = Add(L"priv.recent", CAT_PRIVACY, L"Не показывать недавние файлы в проводнике",
            L"Проводник не собирает и не показывает список недавно открытых файлов и частых папок.");
        t.reg = { RD(HKCU, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer", L"ShowRecent", 0, 1),
                  RD(HKCU, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer", L"ShowFrequent", 0, 1) };
    }
    {
        Tweak& t = Add(L"priv.mapsupdate", CAT_PRIVACY, L"Не обновлять офлайн-карты автоматически",
            L"Windows не скачивает обновления карт в фоне.");
        t.rec = true;
        t.reg = { RD(HKLM, L"SYSTEM\\Maps", L"AutoUpdateEnabled", 0, 1) };
    }
    {
        Tweak& t = Add(L"priv.llmnr", CAT_PRIVACY, L"Отключить LLMNR",
            L"Устаревший способ поиска имён в локальной сети, через который перехватывают пароли в общественных Wi-Fi.");
        t.risk = RISK_MED;
        t.reg = { RDx(HKLM, L"SOFTWARE\\Policies\\Microsoft\\Windows NT\\DNSClient", L"EnableMulticast", 0) };
    }

    // ==================================================== пакет 3: ещё твики
    static const GUID PERFEPP     = { 0x36687f9e, 0xe3a5, 0x4dbf, { 0xb1, 0xdc, 0x15, 0xeb, 0x38, 0x1c, 0x68, 0x63 } };
    static const GUID IDLEDISABLE = { 0x5d76a2ca, 0xe8c0, 0x402f, { 0xa1, 0x33, 0x21, 0x58, 0x49, 0x2d, 0x58, 0xad } };
    const std::wstring PERS = L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";
    const std::wstring EDGEP = L"SOFTWARE\\Policies\\Microsoft\\Edge";

    // --- производительность
    {
        Tweak& t = Add(L"perf.epp", CAT_PERF, L"Приоритет производительности над энергосбережением (EPP 0)",
            L"Процессоры Ryzen и Intel 6-го поколения и новее сами управляют частотой; EPP 0 говорит им «всегда выбирай скорость». Быстрее реакция на нагрузку.");
        t.risk = RISK_MED; t.desktopOnly = true;
        t.pow = { { SUB_CPU, PERFEPP, 0, 25 } };
    }
    // --- видеокарта
    {
        Tweak& t = Add(L"gpu.ulps", CAT_GPU, L"AMD: отключить ULPS (сверхнизкое энергопотребление)",
            L"Видеокарта AMD не уходит в глубокий сон. Убирает чёрные экраны при пробуждении и задержки при старте игр. Только для видеокарт AMD.");
        t.risk = RISK_MED; t.reboot = true;
        t.dyn = [] {
            std::vector<RegOp> ops;
            const std::wstring DC = L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}";
            for (auto& k : RegSubkeys(HKLM, DC)) {
                if (k.size() != 4) continue;
                DWORD v; std::wstring p = DC + L"\\" + k;
                if (RegReadDword(HKLM, p, L"EnableUlps", v)) ops.push_back(RD(HKLM, p, L"EnableUlps", 0, 1));
            }
            return ops;
        };
    }
    // --- сеть (параметры физических сетевых карт)
    auto Nic = [](const wchar_t* id, const wchar_t* title, const wchar_t* desc, std::vector<std::wstring> kws, int risk) {
        Tweak& t = Add(id, CAT_NET, title, desc);
        t.risk = risk; t.reboot = true;
        t.dyn = [kws] {
            std::vector<RegOp> ops;
            for (auto& k : RegSubkeys(HKLM, NETCLASS)) {
                if (k.size() != 4) continue;
                std::wstring p = NETCLASS + L"\\" + k, dev, v;
                if (!RegReadSz(HKLM, p, L"DeviceInstanceID", dev) || _wcsnicmp(dev.c_str(), L"PCI\\", 4) != 0) continue;
                for (auto& w : kws) if (RegReadSz(HKLM, p, w, v)) ops.push_back(RS(HKLM, p, w, L"0", L"1"));
            }
            return ops;
        };
    };
    Nic(L"net.intmod", L"Отключить Interrupt Moderation",
        L"Сетевая карта сообщает о каждом пакете сразу, а не пачками. Меньше задержка и разброс пинга; чуть выше нагрузка на процессор.",
        { L"*InterruptModeration" }, RISK_MED);
    Nic(L"net.lso", L"Отключить Large Send Offload (LSO)",
        L"Помогает при скачках пинга и «рывках» в онлайн-играх на некоторых сетевых картах Realtek и Intel.",
        { L"*LsoV2IPv4", L"*LsoV2IPv6", L"*LsoV1IPv4" }, RISK_MED);
    Nic(L"net.uso", L"Отключить UDP Segmentation Offload (USO)",
        L"Сетевая карта не копит исходящие UDP-пакеты в пачки. Онлайн-шутеры общаются с сервером именно по UDP. Есть только у новых сетевых карт.",
        { L"*UsoIPv4", L"*UsoIPv6" }, RISK_MED);
    Nic(L"net.wifi", L"Wi-Fi без экономии энергии и склейки пакетов",
        L"Адаптер Wi-Fi не засыпает между пакетами и отдаёт каждый пакет сразу. Меньше скачков пинга по Wi-Fi; на ноутбуке чуть больше расход батареи.",
        { L"LowPowerEnable", L"uAPSDSupport", L"*PacketCoalescing", L"*WdiRscIPv4", L"*WdiRscIPv6" }, RISK_MED);
    Nic(L"net.wol", L"Отключить Wake-on-LAN",
        L"Компьютер не просыпается сам от сетевых пакетов (частая причина «ПК включился ночью»).",
        { L"*WakeOnMagicPacket", L"*WakeOnPattern", L"WakeOnLink", L"S5WakeOnLan" }, RISK_SAFE);

    // --- ввод
    {
        Tweak& t = Add(L"input.langhotkey", CAT_INPUT, L"Раскладка переключается только Win + Пробел",
            L"Alt+Shift и Ctrl+Shift больше не сбивают язык посреди игры. ВНИМАНИЕ: язык теперь меняется ТОЛЬКО через Win+Пробел — если привыкли к Alt+Shift, будете печатать не на той раскладке. Нужен перезаход в систему.");
        t.risk = RISK_MED; t.reboot = true;
        const std::wstring T = L"Keyboard Layout\\Toggle";
        t.reg = { RS(HKCU, T, L"Hotkey", L"3", L"1"), RS(HKCU, T, L"Language Hotkey", L"3", L"1"), RS(HKCU, T, L"Layout Hotkey", L"3", L"2") };
    }
    {
        Tweak& t = Add(L"input.numlock", CAT_INPUT, L"NumLock включён после входа",
            L"Цифровой блок клавиатуры работает сразу, без лишнего нажатия NumLock.");
        t.reg = { RS(HKCU, L"Control Panel\\Keyboard", L"InitialKeyboardIndicators", L"2", L"2147483648") };
    }

    // --- память и диск
    {
        Tweak& t = Add(L"mem.crashdump", CAT_MEM, L"Малый дамп памяти вместо полного",
            L"При «синем экране» сохраняется мини-дамп (сотни КБ) вместо MEMORY.DMP на гигабайты. Для диагностики мини-дампа хватает.");
        t.rec = true;
        t.reg = { RD(HKLM, L"SYSTEM\\CurrentControlSet\\Control\\CrashControl", L"CrashDumpEnabled", 3, 7) };
    }
    {
        Tweak& t = Add(L"mem.thumbsdb", CAT_MEM, L"Не создавать Thumbs.db в сетевых папках",
            L"Проводник не засоряет сетевые диски и флешки скрытыми файлами эскизов и не блокирует из-за них удаление папок.");
        t.reg = { RDx(HKCU, L"Software\\Policies\\Microsoft\\Windows\\Explorer", L"DisableThumbsDBOnNetworkFolders", 1) };
    }

    // --- интерфейс
    {
        Tweak& t = Add(L"ui.darkmode", CAT_UI, L"Тёмная тема Windows и приложений",
            L"Тёмное оформление системы, проводника и приложений Store.");
        t.reg = { RD(HKCU, PERS, L"AppsUseLightTheme", 0, 1), RD(HKCU, PERS, L"SystemUsesLightTheme", 0, 1) };
        t.refresh = Broadcast;
    }
    {
        Tweak& t = Add(L"ui.taskbarleft", CAT_UI, L"Кнопка «Пуск» слева",
            L"Значки панели задач выравниваются по левому краю, как в Windows 10.");
        t.win11Only = true;
        t.reg = { RD(HKCU, ADV, L"TaskbarAl", 0, 1) };
        t.refresh = Broadcast;
    }
    {
        Tweak& t = Add(L"ui.taskview", CAT_UI, L"Убрать кнопку «Представление задач»",
            L"Меньше лишних значков на панели задач. Win + Tab продолжит работать.");
        t.reg = { RD(HKCU, ADV, L"ShowTaskViewButton", 0, 1) };
        t.refresh = Broadcast;
    }
    {
        Tweak& t = Add(L"ui.searchicon", CAT_UI, L"Поиск на панели задач — только значок",
            L"Широкое поле поиска заменяется компактным значком, места для программ больше.");
        t.reg = { RD(HKCU, L"Software\\Microsoft\\Windows\\CurrentVersion\\Search", L"SearchboxTaskbarMode", 1, 2) };
        t.refresh = Broadcast;
    }
    {
        Tweak& t = Add(L"ui.seconds", CAT_UI, L"Секунды в часах на панели задач",
            L"Удобно засекать время. Минимальная дополнительная нагрузка.");
        t.reg = { RD(HKCU, ADV, L"ShowSecondsInSystemClock", 1, 0) };
        t.refresh = Broadcast;
    }
    {
        Tweak& t = Add(L"ui.gallery", CAT_UI, L"Убрать «Галерею» из проводника",
            L"Пункт «Галерея» пропадает из левой панели проводника Windows 11.");
        t.win11Only = true;
        t.reg = { RDx(HKCU, L"Software\\Classes\\CLSID\\{e88865ea-0e1c-4e20-9aa6-edcd0212c87c}", L"System.IsPinnedToNameSpaceTree", 0) };
    }
    {
        Tweak& t = Add(L"ui.shortcutname", CAT_UI, L"Без приписки «— ярлык» у новых ярлыков",
            L"Созданный ярлык называется как программа, без лишнего «— ярлык» в конце.");
        t.reg = { RSx(HKCU, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\NamingTemplates", L"ShortcutNameTemplate", L"\"%s.lnk\"") };
    }

    // --- конфиденциальность
    {
        Tweak& t = Add(L"priv.nags", CAT_PRIVACY, L"Убрать навязчивые экраны «Завершите настройку»",
            L"Никаких полноэкранных предложений OneDrive, Microsoft 365 и Game Pass после обновлений и рекламы в «Параметрах».");
        t.rec = true;
        t.reg = { RD(HKCU, CDM, L"SubscribedContent-310093Enabled", 0, 1), RD(HKCU, CDM, L"SubscribedContent-338393Enabled", 0, 1),
                  RDx(HKCU, L"Software\\Microsoft\\Windows\\CurrentVersion\\UserProfileEngagement", L"ScoobeSystemSettingEnabled", 0) };
    }
    {
        Tweak& t = Add(L"priv.searchhistory", CAT_PRIVACY, L"Без истории и «интересного» в поиске",
            L"Поиск Windows не хранит историю запросов и не показывает картинки дня и подборки в поле поиска.");
        t.rec = true;
        const std::wstring SS = L"Software\\Microsoft\\Windows\\CurrentVersion\\SearchSettings";
        t.reg = { RD(HKCU, SS, L"IsDeviceSearchHistoryEnabled", 0, 1), RD(HKCU, SS, L"IsDynamicSearchBoxEnabled", 0, 1) };
    }
    {
        Tweak& t = Add(L"priv.edge", CAT_PRIVACY, L"Edge: без телеметрии, рекомендаций и боковой панели",
            L"Политики Edge: не отправлять диагностику, не показывать рекомендации и панель Copilot. В Edge появится надпись «Управляется организацией» — это нормально.");
        t.rec = true;
        t.reg = { RDx(HKLM, EDGEP, L"DiagnosticData", 0), RDx(HKLM, EDGEP, L"PersonalizationReportingEnabled", 0),
                  RDx(HKLM, EDGEP, L"ShowRecommendationsEnabled", 0), RDx(HKLM, EDGEP, L"HubsSidebarEnabled", 0) };
    }
    {
        Tweak& t = Add(L"priv.office", CAT_PRIVACY, L"Отключить телеметрию Microsoft Office",
            L"Word, Excel и другие программы Office не отправляют данные об использовании. Если Office не установлен — ни на что не влияет.");
        t.rec = true;
        const std::wstring O = L"Software\\Policies\\Microsoft\\Office\\16.0\\Common\\ClientTelemetry";
        t.reg = { RDx(HKCU, O, L"DisableTelemetry", 1), RDx(HKCU, O, L"SendTelemetry", 3) };
    }
    {
        Tweak& t = Add(L"priv.ceip", CAT_PRIVACY, L"Отключить программу улучшения качества (CEIP)",
            L"Windows не отправляет статистику использования в рамках Customer Experience Improvement Program.");
        t.rec = true;
        t.reg = { RDx(HKLM, L"SOFTWARE\\Policies\\Microsoft\\SQMClient\\Windows", L"CEIPEnable", 0) };
    }
    {
        Tweak& t = Add(L"priv.appcompat", CAT_PRIVACY, L"Отключить сбор данных о совместимости программ",
            L"Отключает инвентаризацию установленных программ и телеметрию приложений (Application Telemetry, Inventory Collector).");
        t.rec = true;
        const std::wstring AC = L"SOFTWARE\\Policies\\Microsoft\\Windows\\AppCompat";
        t.reg = { RDx(HKLM, AC, L"AITEnable", 0), RDx(HKLM, AC, L"DisableInventory", 1), RDx(HKLM, AC, L"DisableUAR", 1) };
    }
    {
        Tweak& t = Add(L"priv.cortana", CAT_PRIVACY, L"Запретить Cortana политикой",
            L"Cortana не запустится и не будет участвовать в поиске.");
        t.rec = true;
        t.reg = { RDx(HKLM, L"SOFTWARE\\Policies\\Microsoft\\Windows\\Windows Search", L"AllowCortana", 0) };
    }
    {
        Tweak& t = Add(L"priv.speech", CAT_PRIVACY, L"Отключить онлайн-распознавание речи",
            L"Голос не отправляется на серверы Microsoft для распознавания.");
        t.rec = true;
        t.reg = { RDx(HKCU, L"Software\\Microsoft\\Speech_OneCore\\Settings\\OnlineSpeechPrivacy", L"HasAccepted", 0) };
    }
    {
        Tweak& t = Add(L"priv.typing", CAT_PRIVACY, L"Отключить «Аналитику ввода»",
            L"Windows не собирает статистику того, как вы печатаете (автоисправления, подсказки).");
        t.rec = true;
        t.reg = { RDx(HKCU, L"Software\\Microsoft\\input\\Settings", L"InsightsEnabled", 0) };
    }
    {
        Tweak& t = Add(L"priv.clipboard", CAT_PRIVACY, L"Не синхронизировать буфер обмена с облаком",
            L"Скопированный текст не отправляется на другие устройства через учётную запись Microsoft. Журнал Win + V продолжит работать.");
        t.reg = { RDx(HKLM, L"SOFTWARE\\Policies\\Microsoft\\Windows\\System", L"AllowCrossDeviceClipboard", 0) };
    }
    {
        Tweak& t = Add(L"priv.location", CAT_PRIVACY, L"Запретить приложениям доступ к местоположению",
            L"Ни одно приложение не узнает, где вы находитесь. Погода и карты перестанут определять город автоматически.");
        t.risk = RISK_MED;
        t.reg = { RS(HKLM, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\CapabilityAccessManager\\ConsentStore\\location", L"Value", L"Deny", L"Allow") };
    }

    // --- службы
    S(L"svc.browserupd", L"Службы обновления браузеров — вручную",
      L"Edge, Chrome и Brave не держат свои службы обновления запущенными с момента включения ПК. Браузеры всё равно обновятся при запуске.",
      { { L"edgeupdate", MAN, AUTO, true }, { L"edgeupdatem", MAN, MAN, false }, { L"gupdate", MAN, AUTO, true }, { L"gupdatem", MAN, MAN, false },
        { L"brave", MAN, AUTO, true }, { L"bravem", MAN, MAN, false } }, true, RISK_SAFE);
    S(L"svc.diagsvc", L"Служба выполнения диагностики",
      L"Запускает диагностические сценарии по запросу Microsoft. Обычному пользователю не нужна.",
      { { L"diagsvc", DIS, MAN, false } }, false, RISK_SAFE);
    S(L"svc.ssdp", L"Обнаружение SSDP и узел UPnP",
      L"Поиск DLNA-устройств в сети. После отключения телевизоры и медиасерверы перестанут находиться через «Сеть». На UPnP в роутере (открытие портов для игр) не влияет.",
      { { L"SSDPSRV", DIS, MAN, false }, { L"upnphost", DIS, MAN, false } }, false, RISK_MED);
    S(L"svc.hotspot", L"Мобильный хот-спот",
      L"Только если не раздаёте интернет с компьютера по Wi-Fi.",
      { { L"icssvc", DIS, MAN, false } }, false, RISK_MED);
    S(L"svc.sensors", L"Службы датчиков",
      L"Датчики освещённости, ориентации и движения. На настольном ПК их нет.",
      { { L"SensorService", DIS, MAN, false }, { L"SensrSvc", DIS, MAN, false }, { L"SensorDataService", DIS, MAN, false } }, false, RISK_MED);
    Tweaks().back().desktopOnly = true;
    S(L"svc.biometric", L"Биометрия (Windows Hello)",
      L"Только если не входите в систему по отпечатку пальца или лицу.",
      { { L"WbioSrvc", DIS, MAN, false } }, false, RISK_MED);
    S(L"svc.smartcard", L"Смарт-карты",
      L"Только если не используете смарт-карты и USB-токены (Рутокен, JaCarta для ЭЦП и Госуслуг) — иначе они перестанут работать.",
      { { L"SCardSvr", DIS, MAN, false }, { L"ScDeviceEnum", DIS, MAN, false }, { L"SCPolicySvc", DIS, MAN, false } }, false, RISK_MED);

    // --- экспериментальные
    {
        Tweak& t = Add(L"exp.idle", CAT_EXPERT, L"Запретить процессору простой (Idle Disable)",
            L"Ядра никогда не уходят в состояния сна C-state: минимальная задержка «пробуждения». Цена — 100% загрузки в диспетчере задач, сильный нагрев и шум. Только для коротких сессий и хорошего охлаждения.");
        t.risk = RISK_HIGH; t.desktopOnly = true;
        t.pow = { { SUB_CPU, IDLEDISABLE, 1, 0 } };
    }
    {
        Tweak& t = Add(L"exp.ntfsmem", CAT_EXPERT, L"Больше памяти под кэш NTFS (NtfsMemoryUsage 2)",
            L"Файловая система выделяет больше памяти под служебные структуры — помогает при работе с огромным числом файлов. При 8 ГБ ОЗУ и меньше не включайте.");
        t.risk = RISK_MED; t.reboot = true;
        t.reg = { RDx(HKLM, FS, L"NtfsMemoryUsage", 2) };
    }

    // ==================================================== пакет 4: твики из Hone, Risxn, Xilly, Lecctron, Melody
    // --- сеть (Hone: «Optimize Network Adapter Settings», «Disable Deprecated Network Features», «Optimize TCP», «DSCP»)
    Nic(L"net.rsc", L"Отключить Receive Segment Coalescing (RSC)",
        L"Сетевая карта не склеивает входящие пакеты в один большой — каждый пакет игры обрабатывается сразу. Меньше задержка, чуть выше нагрузка на CPU.",
        { L"*RscIPv4", L"*RscIPv6" }, RISK_MED);
    Nic(L"net.flow", L"Отключить Flow Control",
        L"Сетевая карта не просит роутер «притормозить» передачу при нагрузке. Убирает микропаузы в сети на некоторых роутерах.",
        { L"*FlowControl" }, RISK_MED);
    {
        Tweak& t = Add(L"net.netbios", CAT_NET, L"Отключить NetBIOS поверх TCP/IP",
            L"Устаревший протокол имён локальной сети: лишний широковещательный трафик и уязвимости. Старые сетевые папки по имени компьютера могут перестать открываться.");
        t.risk = RISK_MED; t.reboot = true;
        t.dyn = [] {
            std::vector<RegOp> ops;
            const std::wstring NBT = L"SYSTEM\\CurrentControlSet\\Services\\NetBT\\Parameters\\Interfaces";
            for (auto& k : RegSubkeys(HKLM, NBT)) if (k.rfind(L"Tcpip_", 0) == 0) ops.push_back(RD(HKLM, NBT + L"\\" + k, L"NetbiosOptions", 2, 0));
            return ops;
        };
    }
    {
        Tweak& t = Add(L"net.tunnels", CAT_NET, L"Отключить IPv6-туннели (Teredo, 6to4, ISATAP)",
            L"Виртуальные туннельные адаптеры, которые почти никому не нужны. Обычный IPv6 продолжит работать. Может понадобиться для голосового чата Xbox. Не сочетается с «Предпочитать IPv4»: действует тот, что включён последним.");
        t.risk = RISK_MED; t.reboot = true;
        t.reg = { RDx(HKLM, L"SYSTEM\\CurrentControlSet\\Services\\Tcpip6\\Parameters", L"DisabledComponents", 0x01) };
    }
    {
        Tweak& t = Add(L"net.mdns", CAT_NET, L"Отключить mDNS (многоадресный DNS)",
            L"Windows перестаёт рассылать по сети запросы обнаружения устройств. Chromecast и некоторые сетевые принтеры могут перестать находиться автоматически.");
        t.risk = RISK_MED;
        t.reg = { RDx(HKLM, L"SYSTEM\\CurrentControlSet\\Services\\Dnscache\\Parameters", L"EnableMDNS", 0) };
    }
    {
        Tweak& t = Add(L"net.ports", CAT_NET, L"Больше сетевых портов и быстрее их освобождение",
            L"Максимум исходящих портов TCP — 65534, закрытые соединения освобождаются за 30 секунд вместо 120. Помогает торрентам, лаунчерам и серверам с множеством соединений.");
        t.risk = RISK_MED; t.reboot = true;
        const std::wstring TP = L"SYSTEM\\CurrentControlSet\\Services\\Tcpip\\Parameters";
        t.reg = { RDx(HKLM, TP, L"MaxUserPort", 65534), RDx(HKLM, TP, L"TcpTimedWaitDelay", 30) };
    }
    {
        Tweak& t = Add(L"net.dscp", CAT_NET, L"Приоритет трафика игр (QoS DSCP 46)",
            L"Пакеты CS2, Dota 2, Fortnite, Apex, Valorant, Rust и других игр помечаются как срочные. Работает, только если роутер учитывает QoS — многие домашние роутеры эту метку игнорируют.");
        t.risk = RISK_MED; t.reboot = true;
        t.dyn = [] {
            std::vector<RegOp> ops;
            ops.push_back(RSx(HKLM, L"SYSTEM\\CurrentControlSet\\Services\\Tcpip\\QoS", L"Do not use NLA", L"1"));
            for (auto exe : { L"cs2.exe", L"dota2.exe", L"FortniteClient-Win64-Shipping.exe", L"r5apex.exe", L"r5apex_dx12.exe", L"VALORANT-Win64-Shipping.exe",
                              L"RustClient.exe", L"TslGame.exe", L"Overwatch.exe", L"GTA5.exe" }) {
                std::wstring k = std::wstring(L"SOFTWARE\\Policies\\Microsoft\\Windows\\QoS\\PCOptimizer ") + exe;
                ops.push_back(RSx(HKLM, k, L"Version", L"1.0"));
                ops.push_back(RSx(HKLM, k, L"Application Name", exe));
                ops.push_back(RSx(HKLM, k, L"Protocol", L"*"));
                ops.push_back(RSx(HKLM, k, L"Local Port", L"*"));
                ops.push_back(RSx(HKLM, k, L"Local IP", L"*"));
                ops.push_back(RSx(HKLM, k, L"Local IP Prefix Length", L"*"));
                ops.push_back(RSx(HKLM, k, L"Remote Port", L"*"));
                ops.push_back(RSx(HKLM, k, L"Remote IP", L"*"));
                ops.push_back(RSx(HKLM, k, L"Remote IP Prefix Length", L"*"));
                ops.push_back(RSx(HKLM, k, L"DSCP Value", L"46"));
                ops.push_back(RSx(HKLM, k, L"Throttle Rate", L"-1"));
            }
            return ops;
        };
    }

    // --- видеокарта (Hone: «General NVIDIA Optimizations»)
    {
        Tweak& t = Add(L"gpu.nvtelemetry", CAT_GPU, L"NVIDIA: отключить телеметрию драйвера",
            L"Драйвер и панель управления NVIDIA не отправляют данные об использовании. На работу видеокарты и игры не влияет.");
        t.rec = true;
        t.dyn = [] {
            std::vector<RegOp> ops;
            if (!RegKeyExists(HKLM, L"SOFTWARE\\NVIDIA Corporation")) return ops;
            ops.push_back(RDx(HKLM, L"SOFTWARE\\NVIDIA Corporation\\NvControlPanel2\\Client", L"OptInOrOutPreference", 0));
            for (auto n : { L"EnableRID44231", L"EnableRID64640", L"EnableRID66610" })
                ops.push_back(RDx(HKLM, L"SOFTWARE\\NVIDIA Corporation\\Global\\FTS", n, 0));
            ops.push_back(RDx(HKLM, L"SYSTEM\\CurrentControlSet\\Services\\nvlddmkm\\Global\\Startup", L"SendTelemetryData", 0));
            return ops;
        };
    }

    // --- ввод (энергосбережение отдельных USB-устройств — классика твик-паков)
    {
        Tweak& t = Add(L"input.usbdevpower", CAT_INPUT, L"Отключить энергосбережение у каждого USB-устройства",
            L"Мышь, клавиатура, гарнитура и другие USB-устройства не переходят в режим экономии сами по себе. Убирает «пропуски» первого движения и щелчки в звуке. Дополняет твик «Отключить энергосбережение USB».");
        t.risk = RISK_MED; t.reboot = true;
        t.dyn = [] {
            std::vector<RegOp> ops;
            const std::wstring EU = L"SYSTEM\\CurrentControlSet\\Enum\\USB";
            for (auto& dev : RegSubkeys(HKLM, EU))
                for (auto& inst : RegSubkeys(HKLM, EU + L"\\" + dev)) {
                    std::wstring p = EU + L"\\" + dev + L"\\" + inst + L"\\Device Parameters";
                    DWORD v;
                    for (auto n : { L"EnhancedPowerManagementEnabled", L"AllowIdleIrpInD3", L"SelectiveSuspendEnabled" })
                        if (RegReadDword(HKLM, p, n, v)) ops.push_back(RD(HKLM, p, n, 0, 1));
                }
            return ops;
        };
    }

    // --- игры
    {
        Tweak& t = Add(L"games.storeauto", CAT_GAMES, L"Не обновлять приложения Microsoft Store в фоне",
            L"Store не скачивает обновления приложений посреди игры. Обновить их можно вручную в Store → Библиотека. Игры Game Pass тоже будут обновляться вручную.");
        t.risk = RISK_MED;
        t.reg = { RDx(HKLM, L"SOFTWARE\\Policies\\Microsoft\\WindowsStore", L"AutoDownload", 2) };
    }
    {
        Tweak& t = Add(L"games.toasts", CAT_GAMES, L"Отключить всплывающие уведомления Windows",
            L"Никаких баннеров поверх игры. Уведомления остаются в центре уведомлений. Discord, Telegram и другие тоже перестанут показывать всплывающие окна Windows.");
        t.risk = RISK_MED;
        t.reg = { RD(HKCU, L"Software\\Microsoft\\Windows\\CurrentVersion\\PushNotifications", L"ToastEnabled", 0, 1) };
    }

    // --- интерфейс
    {
        Tweak& t = Add(L"ui.aeroshake", CAT_UI, L"Отключить «встряхивание» окон (Aero Shake)",
            L"Случайная тряска окна мышью больше не сворачивает все остальные окна.");
        t.reg = { RDx(HKCU, ADV, L"DisallowShaking", 1) };
    }

    // --- конфиденциальность
    {
        Tweak& t = Add(L"priv.cdp", CAT_PRIVACY, L"Отключить «Обмен с устройствами поблизости»",
            L"Windows не ищет телефоны и ПК рядом для передачи файлов и продолжения работы на другом устройстве.");
        t.rec = true;
        const std::wstring CDP = L"Software\\Microsoft\\Windows\\CurrentVersion\\CDP";
        t.reg = { RD(HKCU, CDP, L"RomeSdkChannelUserAuthzPolicy", 0, 1), RD(HKCU, CDP, L"CdpSessionUserAuthzPolicy", 0, 1) };
    }
    {
        Tweak& t = Add(L"priv.settingsync", CAT_PRIVACY, L"Не синхронизировать настройки с учётной записью Microsoft",
            L"Тема, пароли Wi-Fi и параметры Windows не загружаются в облако Microsoft и не переносятся на другие ПК.");
        t.reg = { RDx(HKLM, L"SOFTWARE\\Policies\\Microsoft\\Windows\\SettingSync", L"DisableSettingSync", 2),
                  RDx(HKLM, L"SOFTWARE\\Policies\\Microsoft\\Windows\\SettingSync", L"DisableSettingSyncUserOverride", 1) };
    }

    // --- службы
    S(L"svc.phone", L"Телефонная служба",
      L"Звонки через «Связь с телефоном». Если не звоните с компьютера через телефон — не нужна.",
      { { L"PhoneSvc", DIS, MAN, false } }, false, RISK_MED);
    S(L"svc.lmhosts", L"Модуль поддержки NetBIOS через TCP/IP",
      L"Нужен только для старых сетевых папок по имени компьютера. Включайте вместе с отключением NetBIOS.",
      { { L"lmhosts", DIS, MAN, false } }, false, RISK_MED);

    // --- экспериментальные (bcdedit и недокументированное из паков)
    Bcd(L"exp.x2apic", L"Режим x2APIC (x2apicpolicy enable)",
        L"Расширенный контроллер прерываний процессора. На современных CPU обычно уже включён — твик из паков Xilly/Lecctron, эффект чаще всего нулевой.",
        L"x2apicpolicy", L"enable", RISK_MED);
    Bcd(L"exp.legacyapic", L"Без устаревшего режима APIC (uselegacyapicmode no)",
        L"Запрещает Windows откатываться на старый режим прерываний. Пара к x2APIC; на большинстве систем ничего не меняет.",
        L"uselegacyapicmode", L"no", RISK_MED);
    {
        Tweak& t = Add(L"exp.nolazy", CAT_EXPERT, L"MMCSS без «ленивого» режима (NoLazyMode)",
            L"Недокументированный параметр планировщика мультимедиа: служба не переходит в экономный режим между задачами. Популярен в паках, эффект официально не подтверждён.");
        t.risk = RISK_MED; t.reboot = true;
        t.reg = { RDx(HKLM, MM, L"NoLazyMode", 1), RDx(HKLM, MM, L"AlwaysOn", 1) };
    }

    // ==================================================== пакет 5 (v2.4): ещё больше реальных оптимизаций
    static const GUID PROCMIN    = { 0x893dee8e, 0x2bef, 0x41e0, { 0x89, 0xc6, 0xb5, 0x5d, 0x09, 0x29, 0x96, 0x4c } };
    static const GUID AHCILPM    = { 0x0b2d69d7, 0xa2a1, 0x449c, { 0x96, 0x80, 0xf9, 0x1c, 0x70, 0x52, 0x1c, 0x60 } };
    static const GUID NVMENOPPME = { 0xfc7372b6, 0xab2d, 0x43ee, { 0x87, 0x97, 0x15, 0xe9, 0x84, 0x1f, 0x2c, 0xca } };
    static const GUID NVMEIDLE   = { 0xd639518a, 0xe56d, 0x4345, { 0x8a, 0xf2, 0xb9, 0xf3, 0x2f, 0xb2, 0x61, 0x09 } };
    const DWORD DIS5 = SERVICE_DISABLED, MAN5 = SERVICE_DEMAND_START, AUTO5 = SERVICE_AUTO_START;

    // --- производительность
    {
        Tweak& t = Add(L"perf.minstate", CAT_PERF, L"Минимальное состояние процессора 100%",
            L"Процессор не сбрасывает частоту до минимума между кадрами. Меньше «раскачки» частоты и микрофризов в играх. Чуть выше энергопотребление в простое.");
        t.rec = true; t.desktopOnly = true;
        t.pow = { { SUB_CPU, PROCMIN, 100, 5 } };
    }
    {
        Tweak& t = Add(L"perf.storagepower", CAT_PERF, L"Отключить энергосбережение SSD/NVMe и SATA",
            L"Отключает переходы накопителей в режимы сна (AHCI Link Power Management, NVMe APST). Убирает задержку первого обращения к диску при подгрузке уровней. Для ПК.");
        t.risk = RISK_MED; t.desktopOnly = true;
        t.pow = { { SUB_DISK, AHCILPM, 0, 3 }, { SUB_DISK, NVMENOPPME, 0, 1 }, { SUB_DISK, NVMEIDLE, 0, 200 } };
    }
    {
        Tweak& t = Add(L"perf.fth", CAT_PERF, L"Отключить Fault Tolerant Heap",
            L"Windows не замедляет программы, которые когда-то падали (FTH подменяет им менеджер памяти на более медленный). Полезно для игр, которые раньше вылетали.");
        t.reg = { RD(HKLM, L"SOFTWARE\\Microsoft\\FTH", L"Enabled", 0, 1) };
    }
    {
        Tweak& t = Add(L"perf.maintenance", CAT_PERF, L"Отключить автоматическое обслуживание",
            L"Windows не запускает дефрагментацию, проверки и сканирование в простое — они не начнутся посреди игры, если вы отошли на минуту. Обслуживание можно запускать вручную.");
        t.risk = RISK_MED;
        t.reg = { RDx(HKLM, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Schedule\\Maintenance", L"MaintenanceDisabled", 1) };
    }
    {
        Tweak& t = Add(L"perf.autoend", CAT_PERF, L"Автоматически закрывать зависшие программы",
            L"При выключении Windows не показывает экран «Эти программы мешают завершению работы», а закрывает их сама.");
        t.risk = RISK_MED;
        t.reg = { RS(HKCU, DESK, L"AutoEndTasks", L"1", L"0") };
    }

    // --- сеть
    {
        Tweak& t = Add(L"net.smbthrottle", CAT_NET, L"Без ограничения скорости сетевых папок",
            L"Отключает искусственное ограничение пропускной способности SMB-клиента. Быстрее копирование с NAS и других ПК по сети.");
        t.reg = { RDx(HKLM, L"SYSTEM\\CurrentControlSet\\Services\\LanmanWorkstation\\Parameters", L"DisableBandwidthThrottling", 1) };
    }
    {
        Tweak& t = Add(L"net.ipv4pref", CAT_NET, L"Предпочитать IPv4 вместо IPv6",
            L"Официальный способ Microsoft: IPv6 остаётся включённым, но соединения сначала идут по IPv4. Помогает, если у провайдера кривой IPv6 и в играх или лаунчерах долгое подключение. Не сочетается с «Отключить IPv6-туннели»: действует тот, что включён последним.");
        t.risk = RISK_MED; t.reboot = true;
        t.reg = { RDx(HKLM, L"SYSTEM\\CurrentControlSet\\Services\\Tcpip6\\Parameters", L"DisabledComponents", 0x20) };
    }
    Nic(L"net.arpoffload", L"Отключить ARP/NS Offload в режиме сна",
        L"Сетевая карта не отвечает на запросы сама, пока ПК спит. Убирает случайные пробуждения и редкие глюки драйвера после сна.",
        { L"*PMARPOffload", L"*PMNSOffload", L"*PMWiFiRekeyOffload", L"*DeviceSleepOnDisconnect" }, RISK_SAFE);

    // --- память
    {
        Tweak& t = Add(L"mem.mmagent", CAT_MEM, L"Отключить сжатие памяти (для 16 ГБ+)",
            L"Windows не тратит процессор на сжатие страниц ОЗУ и поиск одинаковых страниц. Имеет смысл при 16 ГБ памяти и больше; при 8 ГБ лучше не трогать.");
        t.risk = RISK_MED; t.reboot = true;
        // PowerShell медленный, поэтому состояние запоминаем и перечитываем только после изменения.
        // Без прав администратора Get-MMAgent выдаёт ошибку — это НЕ значит «уже отключено».
        static std::atomic<int> mma{ -1 };
        static auto query = [] {
            std::wstring o;
            RunHidden(L"powershell.exe -NoProfile -Command \"try{$m=Get-MMAgent -ErrorAction Stop; if($m.MemoryCompression -eq $false -and $m.PageCombining -eq $false){'MMA_OFF'}else{'MMA_ON'}}catch{'MMA_ERR'}\"", &o, 30000);
            mma = o.find(L"MMA_OFF") != std::wstring::npos ? 1 : 0;
        };
        t.check = [] { if (mma < 0) query(); return mma == 1; };
        t.apply = [] { RunHidden(L"powershell.exe -NoProfile -Command \"Disable-MMAgent -MemoryCompression; Disable-MMAgent -PageCombining\"", nullptr, 60000); query(); };
        t.revert = [] { RunHidden(L"powershell.exe -NoProfile -Command \"Enable-MMAgent -MemoryCompression; Enable-MMAgent -PageCombining\"", nullptr, 60000); query(); };
    }

    // --- интерфейс
    {
        Tweak& t = Add(L"ui.hover", CAT_UI, L"Мгновенные подсказки и превью окон",
            L"Подсказки и миниатюры окон на панели задач появляются сразу, без задержки 0.4 с.");
        t.rec = true;
        t.reg = { RS(HKCU, L"Control Panel\\Mouse", L"MouseHoverTime", L"10", L"400"), RDx(HKCU, ADV, L"ExtendedUIHoverTime", 10) };
    }
    {
        Tweak& t = Add(L"ui.lowdisk", CAT_UI, L"Отключить предупреждения о нехватке места",
            L"Проводник не проверяет постоянно свободное место и не показывает всплывающие предупреждения.");
        t.reg = { RDx(HKCU, L"Software\\Microsoft\\Windows\\CurrentVersion\\Policies\\Explorer", L"NoLowDiskSpaceChecks", 1) };
    }
    {
        Tweak& t = Add(L"ui.logonblur", CAT_UI, L"Без размытия на экране входа",
            L"Фон экрана входа не размывается — вход в систему отрисовывается чуть быстрее, особенно на слабой графике.");
        t.reg = { RDx(HKLM, L"SOFTWARE\\Policies\\Microsoft\\Windows\\System", L"DisableAcrylicBackgroundOnLogon", 1) };
    }
    {
        Tweak& t = Add(L"ui.startsound", CAT_UI, L"Отключить звук запуска Windows", L"Без мелодии при входе в систему.");
        t.reg = { RDx(HKLM, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Authentication\\LogonUI\\BootAnimation", L"DisableStartupSound", 1) };
    }
    {
        Tweak& t = Add(L"ui.hidden", CAT_UI, L"Показывать скрытые файлы",
            L"Проводник показывает скрытые папки вроде AppData — удобно для конфигов игр и ручной чистки.");
        t.reg = { RD(HKCU, ADV, L"Hidden", 1, 2) };
    }
    {
        Tweak& t = Add(L"ui.compact", CAT_UI, L"Компактный вид проводника",
            L"Меньше отступов между файлами в проводнике Windows 11 — больше файлов на экране.");
        t.win11Only = true;
        t.reg = { RDx(HKCU, ADV, L"UseCompactMode", 1) };
    }

    // --- конфиденциальность
    {
        Tweak& t = Add(L"priv.cloudsearch", CAT_PRIVACY, L"Отключить облачный поиск",
            L"Поиск Windows не ищет в OneDrive, Outlook и учётной записи Microsoft — только на этом ПК. Быстрее и без отправки запросов.");
        t.rec = true;
        t.reg = { RDx(HKLM, L"SOFTWARE\\Policies\\Microsoft\\Windows\\Windows Search", L"AllowCloudSearch", 0) };
    }
    {
        Tweak& t = Add(L"priv.devtelemetry", CAT_PRIVACY, L"Телеметрия PowerShell, .NET и Visual Studio",
            L"Переменные POWERSHELL_TELEMETRY_OPTOUT и DOTNET_CLI_TELEMETRY_OPTOUT, отказ от программы улучшения Visual Studio.");
        t.rec = true;
        const std::wstring ENV = L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment";
        t.reg = { RSx(HKLM, ENV, L"POWERSHELL_TELEMETRY_OPTOUT", L"1"), RSx(HKLM, ENV, L"DOTNET_CLI_TELEMETRY_OPTOUT", L"1"),
                  RDx(HKLM, L"SOFTWARE\\Policies\\Microsoft\\VisualStudio\\SQM", L"OptIn", 0) };
    }
    {
        Tweak& t = Add(L"priv.browsers", CAT_PRIVACY, L"Телеметрия Chrome и Firefox",
            L"Отключает отправку статистики через политики. Chrome начнёт писать «Управляется вашей организацией» — это нормально.");
        t.risk = RISK_MED;
        t.reg = { RDx(HKLM, L"SOFTWARE\\Policies\\Google\\Chrome", L"MetricsReportingEnabled", 0),
                  RDx(HKLM, L"SOFTWARE\\Policies\\Mozilla\\Firefox", L"DisableTelemetry", 1),
                  RDx(HKLM, L"SOFTWARE\\Policies\\Mozilla\\Firefox", L"DisableDefaultBrowserAgent", 1) };
    }
    {
        Tweak& t = Add(L"priv.kms", CAT_PRIVACY, L"Без онлайн-проверки лицензии KMS",
            L"Клиент защиты ПО не отправляет данные активации в Microsoft при каждой проверке.");
        t.reg = { RDx(HKLM, L"SOFTWARE\\Policies\\Microsoft\\Windows NT\\CurrentVersion\\Software Protection Platform", L"NoGenTicket", 1) };
    }
    {
        Tweak& t = Add(L"priv.messaging", CAT_PRIVACY, L"Не синхронизировать SMS в облако",
            L"Сообщения из «Связи с телефоном» не копируются в облако Microsoft.");
        t.reg = { RDx(HKLM, L"SOFTWARE\\Policies\\Microsoft\\Windows\\Messaging", L"AllowMessageSync", 0) };
    }
    {
        Tweak& t = Add(L"priv.handwriting", CAT_PRIVACY, L"Не отправлять данные рукописного ввода",
            L"Образцы почерка и ошибки распознавания не уходят в Microsoft.");
        t.rec = true;
        t.reg = { RDx(HKLM, L"SOFTWARE\\Policies\\Microsoft\\Windows\\HandwritingErrorReports", L"PreventHandwritingErrorReports", 1),
                  RDx(HKLM, L"SOFTWARE\\Policies\\Microsoft\\Windows\\TabletPC", L"PreventHandwritingDataSharing", 1) };
    }
    {
        Tweak& t = Add(L"priv.findmy", CAT_PRIVACY, L"Отключить «Поиск устройства»",
            L"ПК не сообщает своё местоположение в учётную запись Microsoft. Если ноутбук украдут — найти его через account.microsoft.com не получится.");
        t.risk = RISK_MED;
        t.reg = { RDx(HKLM, L"SOFTWARE\\Policies\\Microsoft\\FindMyDevice", L"AllowFindMyDevice", 0) };
    }

    // --- службы
    S(L"svc.ndu", L"Монитор использования сети (Ndu)",
      L"Драйвер учёта трафика по приложениям. Известен утечками памяти «невыгружаемого пула». После отключения в диспетчере задач не будет истории трафика приложений.",
      { { L"Ndu", DIS5, AUTO5, false } }, false, RISK_MED);
    S(L"svc.csc", L"Автономные файлы", L"Офлайн-копии сетевых папок для корпоративных сетей. Дома не используется.",
      { { L"CscService", DIS5, MAN5, false } }, true, RISK_SAFE);
    S(L"svc.wallet", L"Служба кошелька", L"Устаревший «Кошелёк» Windows для платёжных карт. Ничем не используется.",
      { { L"WalletService", DIS5, MAN5, false } }, true, RISK_SAFE);
    S(L"svc.mr", L"Смешанная реальность (Windows MR)", L"Службы Windows Mixed Reality. Не нужны, если нет шлема WMR (SteamVR с Quest или Index от них не зависит).",
      { { L"spectrum", DIS5, MAN5, false }, { L"perceptionsimulation", DIS5, MAN5, false }, { L"MixedRealityOpenXRSvc", DIS5, MAN5, false } }, true, RISK_SAFE);
    S(L"svc.alljoyn", L"Маршрутизатор AllJoyn", L"Протокол «умного дома» от Microsoft, практически не используется.",
      { { L"AJRouter", DIS5, MAN5, false } }, true, RISK_SAFE);
    S(L"svc.kiosk", L"Служба режима киоска", L"Нужна только для режима «назначенный доступ» на общественных терминалах.",
      { { L"AssignedAccessManagerSvc", DIS5, MAN5, false } }, true, RISK_SAFE);
    S(L"svc.wcn", L"Windows Connect Now", L"Настройка Wi-Fi через кнопку WPS. Не нужна, если подключаетесь по паролю.",
      { { L"wcncsvc", DIS5, MAN5, false } }, false, RISK_SAFE);
    S(L"svc.wer", L"Служба отчётов об ошибках", L"Сбор и отправка отчётов о вылетах программ в Microsoft. Вылетевшие программы будут просто закрываться без окна «Поиск решения».",
      { { L"WerSvc", DIS5, MAN5, false } }, false, RISK_MED);

    // --- экспериментальные
    {
        Tweak& t = Add(L"exp.distributetimers", CAT_EXPERT, L"Распределять таймеры по ядрам (DistributeTimers)",
            L"Ядро разносит срабатывание таймеров по разным процессорам, а не держит их на нулевом. Встречается в паках Xilly/Melody; эффект зависит от системы.");
        t.risk = RISK_MED; t.reboot = true;
        t.reg = { RDx(HKLM, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\kernel", L"DistributeTimers", 1) };
    }
    {
        Tweak& t = Add(L"exp.coalescing", CAT_EXPERT, L"Без объединения таймеров (CoalescingTimerInterval)",
            L"Windows не «склеивает» срабатывания таймеров ради экономии энергии. Теоретически ровнее тайминги, на практике разница обычно в пределах погрешности.");
        t.risk = RISK_MED; t.reboot = true;
        t.reg = { RDx(HKLM, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Power", L"CoalescingTimerInterval", 0),
                  RDx(HKLM, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\kernel", L"CoalescingTimerInterval", 0) };
    }

    // ==================================================== СУПЕР-КАРТОШКА: твики только для очень слабых ПК
    // (в разделе также собраны самые сильные твики из других разделов — см. PotatoGroups)
    {
        Tweak& t = Add(L"potato.thumbs", CAT_POTATO, L"Проводник без миниатюр — только значки",
            L"Папки с фото и видео открываются сразу: Проводнику не нужно читать каждый файл и строить превью. На жёстком диске и слабом процессоре разница видна сразу.");
        t.reg = { RD(HKCU, ADV, L"IconsOnly", 1, 0) };
        t.refresh = Broadcast;
    }
    {
        Tweak& t = Add(L"potato.wallpaper", CAT_POTATO, L"Однотонный фон вместо картинки рабочего стола",
            L"Картинка рабочего стола постоянно занимает память (на 4K — десятки мегабайт). При 2–4 ГБ ОЗУ это заметно. Откат вернёт вашу картинку.");
        t.reg = { RS(HKCU, DESK, L"WallPaper", L"", L"") };
        t.refresh = [] {   // применить сразу: Windows перечитывает фон только по SPI_SETDESKWALLPAPER
            std::wstring w; RegReadSz(HKCU, L"Control Panel\\Desktop", L"WallPaper", w);
            SystemParametersInfoW(SPI_SETDESKWALLPAPER, 0, (PVOID)w.c_str(), SPIF_SENDCHANGE);
        };
    }
    {
        Tweak& t = Add(L"potato.defender", CAT_POTATO, L"Антивирус: проверки не выше 20% процессора",
            L"Защитник Windows продолжает защищать, но плановые проверки идут с низким приоритетом и не забирают весь слабый процессор (обычно — до 50%).");
        t.reg = { RDx(HKLM, L"SOFTWARE\\Policies\\Microsoft\\Windows Defender\\Scan", L"AvgCPULoadFactor", 20),
                  RDx(HKLM, L"SOFTWARE\\Policies\\Microsoft\\Windows Defender\\Scan", L"LowCpuPriority", 1) };
    }
    {
        Tweak& t = Add(L"potato.browsers", CAT_POTATO, L"Браузеры не работают после закрытия",
            L"Chrome, Brave и Яндекс Браузер полностью выгружаются из памяти, когда закрыто последнее окно, и не держат сотни мегабайт ОЗУ в фоне. Для Edge — твик «Запретить Edge работать в фоне».");
        t.reg = { RDx(HKLM, L"SOFTWARE\\Policies\\Google\\Chrome", L"BackgroundModeEnabled", 0),
                  RDx(HKLM, L"SOFTWARE\\Policies\\BraveSoftware\\Brave", L"BackgroundModeEnabled", 0),
                  RDx(HKLM, L"SOFTWARE\\Policies\\YandexBrowser", L"BackgroundModeEnabled", 0) };
    }
    {
        Tweak& t = Add(L"potato.wunotify", CAT_POTATO, L"Обновления Windows — только по кнопке «Установить»",
            L"Windows сообщает о новых обновлениях, но не скачивает и не ставит их сама посреди игры или работы. Не забывайте обновляться раз в пару недель. В Windows «Домашняя» может не сработать.");
        t.risk = RISK_MED;
        t.reg = { RDx(HKLM, L"SOFTWARE\\Policies\\Microsoft\\Windows\\WindowsUpdate\\AU", L"NoAutoUpdate", 0),
                  RDx(HKLM, L"SOFTWARE\\Policies\\Microsoft\\Windows\\WindowsUpdate\\AU", L"AUOptions", 2) };
    }
    {
        Tweak& t = Add(L"potato.onedrive", CAT_POTATO, L"Отключить OneDrive",
            L"OneDrive не запускается и не синхронизирует файлы в фоне — меньше нагрузка на диск и сеть. Только если не храните файлы в OneDrive: файлы «только в облаке» будут недоступны до отката.");
        t.risk = RISK_MED;
        t.reg = { RDx(HKLM, L"SOFTWARE\\Policies\\Microsoft\\Windows\\OneDrive", L"DisableFileSyncNGSC", 1) };
    }

    AddProTweaks(g_tweaks);   // набор 3.5 (tweaks_pro.cpp)

    // самые сильные твики из других разделов тоже показываются в «Супер-картошке» (состояние и откат общие)
    for (auto& g : PotatoGroups())
        for (auto& id : g.second)
            for (auto& t : g_tweaks)
                if (t.id == id && t.cat != CAT_POTATO) t.potato = true;
}

// «Супер-картошка»: группы и порядок показа
const std::vector<std::pair<std::wstring, std::vector<std::wstring>>>& PotatoGroups() {
    static const std::vector<std::pair<std::wstring, std::vector<std::wstring>>> g = {
        { L"Процессор и питание — весь потенциал железа",
          { L"perf.plan", L"perf.throttle", L"perf.parking", L"perf.boost", L"perf.epp", L"perf.priosep", L"games.mode", L"games.mmcss", L"games.prio" } },
        { L"Фон и память — больше свободной ОЗУ",
          { L"exp.svchost", L"perf.bgapps", L"perf.edge", L"potato.browsers", L"potato.defender", L"svc.sysmain", L"svc.search", L"svc.diagtrack", L"games.dvr", L"potato.onedrive" } },
        { L"Диск — меньше фоновой записи и чтения",
          { L"mem.lastaccess", L"mem.83", L"mem.hiber", L"perf.maintenance", L"net.dop2p", L"net.bgdl", L"games.storeauto", L"potato.wunotify" } },
        { L"Интерфейс — легче для процессора и видеокарты",
          { L"ui.visualfx", L"ui.anim", L"ui.transparency", L"potato.wallpaper", L"potato.thumbs", L"ui.widgets", L"ui.copilotbtn", L"ui.startdelay", L"ui.menudelay" } },
        { L"Максимум ценой защиты — для старых процессоров",
          { L"exp.spectre", L"exp.vbs" } },
    };
    return g;
}
// «Выбрать для картошки»: безопасные твики раздела + объединение svchost (заметно экономит ОЗУ); без «осторожно» и того, что меняет привычки
bool PotatoAutoPick(const Tweak& t) {
    if (!t.available || (t.desktopOnly && Sys().laptop)) return false;
    if (t.id == L"exp.svchost") return true;
    return t.risk == RISK_SAFE;
}
