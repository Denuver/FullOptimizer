#include "app.h"
#include <shellapi.h>

static std::vector<Cleaner> g_cleaners;
std::vector<Cleaner>& Cleaners() { return g_cleaners; }

static bool IsDir(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
static std::vector<std::wstring> SubDirs(const std::wstring& dir) {
    std::vector<std::wstring> r;
    WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return r;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
            wcscmp(fd.cFileName, L".") && wcscmp(fd.cFileName, L".."))
            r.push_back(dir + L"\\" + fd.cFileName);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return r;
}

// размер: ссылки (junction/symlink) не обходим
static uint64_t DirSize(const std::wstring& dir) {
    uint64_t sum = 0;
    WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileExW((dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) sum += DirSize(dir + L"\\" + fd.cFileName);
        else sum += ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return sum;
}
static uint64_t TargetSize(const std::wstring& t) {
    if (t.find(L'*') != std::wstring::npos) {
        uint64_t sum = 0; WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(t.c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return 0;
        do if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) sum += ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        while (FindNextFileW(h, &fd));
        FindClose(h); return sum;
    }
    DWORD a = GetFileAttributesW(t.c_str());
    if (a == INVALID_FILE_ATTRIBUTES) return 0;
    if (!(a & FILE_ATTRIBUTE_DIRECTORY)) {
        WIN32_FILE_ATTRIBUTE_DATA d; if (GetFileAttributesExW(t.c_str(), GetFileExInfoStandard, &d)) return ((uint64_t)d.nFileSizeHigh << 32) | d.nFileSizeLow;
        return 0;
    }
    return DirSize(t);
}

static void DeleteFileForce(const std::wstring& p) {
    SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL);
    DeleteFileW(p.c_str());   // занятые файлы просто пропускаются
}
// удаляет содержимое папки; сами ссылки удаляются, но внутрь них не заходим
static void ClearDir(const std::wstring& dir) {
    WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        std::wstring p = dir + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) ClearDir(p);
            SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL);
            RemoveDirectoryW(p.c_str());
        } else DeleteFileForce(p);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}
static void ClearTarget(const std::wstring& t) {
    if (t.find(L'*') != std::wstring::npos) {
        std::wstring dir = t.substr(0, t.find_last_of(L'\\'));
        WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(t.c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return;
        do if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) DeleteFileForce(dir + L"\\" + fd.cFileName);
        while (FindNextFileW(h, &fd));
        FindClose(h); return;
    }
    DWORD a = GetFileAttributesW(t.c_str());
    if (a == INVALID_FILE_ATTRIBUTES) return;
    if (a & FILE_ATTRIBUTE_DIRECTORY) ClearDir(t); else DeleteFileForce(t);
}

static void SetSvcRunning(const std::wstring& name, bool run) {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT); if (!scm) return;
    SC_HANDLE h = OpenServiceW(scm, name.c_str(), SERVICE_STOP | SERVICE_START | SERVICE_QUERY_STATUS);
    if (h) {
        if (run) StartServiceW(h, 0, nullptr);
        else {
            SERVICE_STATUS ss; ControlService(h, SERVICE_CONTROL_STOP, &ss);
            for (int i = 0; i < 30 && QueryServiceStatus(h, &ss) && ss.dwCurrentState != SERVICE_STOPPED; i++) Sleep(200);
        }
        CloseServiceHandle(h);
    }
    CloseServiceHandle(scm);
}

// «Очистка диска» Windows (cleanmgr): только безопасные разделы, без «Загрузок» и корзины
static const wchar_t* VC = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\VolumeCaches";
static const wchar_t* CLEANMGR_SETS[] = { L"Previous Installations", L"Update Cleanup", L"Windows Upgrade Log Files", L"Temporary Setup Files", L"Delivery Optimization Files",
    L"Device Driver Packages", L"Setup Log Files", L"System error memory dump files", L"System error minidump files", L"Windows Error Reporting Files",
    L"Old ChkDsk Files", L"D3D Shader Cache", L"Downloaded Program Files", L"Temporary Files", L"Windows Defender", L"Diagnostic Data Viewer database files" };
static uint64_t FreeOnSystemDrive() {
    ULARGE_INTEGER f{}; GetDiskFreeSpaceExW(ExpandEnv(L"%SystemDrive%\\").c_str(), &f, nullptr, nullptr); return f.QuadPart;
}
static void RunCleanMgr() {
    std::vector<std::wstring> set;
    for (auto h : CLEANMGR_SETS) if (RegKeyExists(HKEY_LOCAL_MACHINE, std::wstring(VC) + L"\\" + h)) { RegWriteDword(HKEY_LOCAL_MACHINE, std::wstring(VC) + L"\\" + h, L"StateFlags4242", 2); set.push_back(h); }
    RunHidden(L"cleanmgr.exe /sagerun:4242", nullptr, 45 * 60000);
    for (auto& h : set) RegDeleteKeyValueW(HKEY_LOCAL_MACHINE, (std::wstring(VC) + L"\\" + h).c_str(), L"StateFlags4242");
}

int64_t MeasureCleaner(Cleaner& c) {
    if (c.special == 2 || c.special == 4) return c.size = -1;
    if (c.special == 1) {
        SHQUERYRBINFO qi{ sizeof qi };
        return c.size = SUCCEEDED(SHQueryRecycleBinW(nullptr, &qi)) ? qi.i64Size : 0;
    }
    uint64_t sum = 0;
    for (auto& t : c.targets()) sum += TargetSize(t);
    return c.size = (int64_t)sum;
}

uint64_t RunCleaner(Cleaner& c) {
    if (c.special == 2) { RunHidden(L"ipconfig.exe /flushdns"); return 0; }
    if (c.special == 3 || c.special == 4) {   // результат считаем по свободному месту на диске C:
        uint64_t f0 = FreeOnSystemDrive();
        if (c.special == 3) RunCleanMgr();
        else RunHidden(L"Dism.exe /Online /Cleanup-Image /StartComponentCleanup", nullptr, 60 * 60000);
        uint64_t f1 = FreeOnSystemDrive();
        MeasureCleaner(c);
        return f1 > f0 ? f1 - f0 : 0;
    }
    int64_t before = MeasureCleaner(c);
    if (c.special == 1) SHEmptyRecycleBinW(nullptr, nullptr, SHERB_NOCONFIRMATION | SHERB_NOPROGRESSUI | SHERB_NOSOUND);
    else {
        for (auto& s : c.stopSvc) SetSvcRunning(s, false);
        for (auto& t : c.targets()) ClearTarget(t);
        for (auto& s : c.stopSvc) SetSvcRunning(s, true);
    }
    int64_t after = MeasureCleaner(c);
    return before > after ? (uint64_t)(before - after) : 0;
}

// ------------------------------------------------------------ список
static std::vector<std::wstring> E(std::initializer_list<const wchar_t*> l) {
    std::vector<std::wstring> r; for (auto s : l) r.push_back(ExpandEnv(s)); return r;
}
static void AddChromium(std::vector<std::wstring>& v, const std::wstring& userData) {
    if (!IsDir(userData)) return;
    v.push_back(userData + L"\\ShaderCache"); v.push_back(userData + L"\\GrShaderCache");
    for (auto& d : SubDirs(userData))
        for (auto s : { L"\\Cache", L"\\Code Cache", L"\\GPUCache", L"\\DawnGraphiteCache", L"\\DawnWebGPUCache" })
            if (IsDir(d + s)) v.push_back(d + s);
}

static Cleaner& AddC(const wchar_t* title, const wchar_t* desc, bool sel, std::function<std::vector<std::wstring>()> targets) {
    Cleaner c; c.title = title; c.desc = desc; c.sel = sel; c.targets = targets;
    g_cleaners.push_back(c); return g_cleaners.back();
}

void InitCleaners() {
    g_cleaners.clear(); g_cleaners.reserve(48);
    AddC(L"Временные файлы пользователя", L"%TEMP% — мусор от установщиков и программ", true,
        [] { return E({ L"%TEMP%" }); });
    AddC(L"Временные файлы Windows", L"C:\\Windows\\Temp", true,
        [] { return E({ L"%WINDIR%\\Temp" }); });
    AddC(L"Кэш Windows Update", L"Уже установленные загрузки обновлений", true,
        [] { return E({ L"%WINDIR%\\SoftwareDistribution\\Download" }); }).stopSvc = { L"wuauserv", L"bits" };
    AddC(L"Кэш оптимизации доставки", L"Обновления, сохранённые для раздачи другим ПК", true,
        [] { return E({ L"%WINDIR%\\ServiceProfiles\\NetworkService\\AppData\\Local\\Microsoft\\Windows\\DeliveryOptimization\\Cache" }); }).stopSvc = { L"DoSvc" };
    AddC(L"Дампы памяти и отчёты об ошибках", L"Minidump, MEMORY.DMP, LiveKernelReports, WER", true,
        [] { return E({ L"%LOCALAPPDATA%\\CrashDumps", L"%WINDIR%\\Minidump", L"%WINDIR%\\MEMORY.DMP", L"%WINDIR%\\LiveKernelReports",
                        L"%ProgramData%\\Microsoft\\Windows\\WER\\ReportArchive", L"%ProgramData%\\Microsoft\\Windows\\WER\\ReportQueue" }); });
    AddC(L"Кэш интернета Windows (INetCache)", L"Кэш встроенного движка WebView и старого IE", true,
        [] { return E({ L"%LOCALAPPDATA%\\Microsoft\\Windows\\INetCache" }); });
    AddC(L"Журналы Windows", L"Логи CBS, DISM и установки — нужны только для диагностики", false,
        [] { return E({ L"%WINDIR%\\Logs\\CBS\\*.log", L"%WINDIR%\\Logs\\CBS\\*.cab", L"%WINDIR%\\Logs\\DISM\\*.log", L"%WINDIR%\\Panther\\*.log" }); });
    AddC(L"Кэш шейдеров (DirectX, NVIDIA, AMD, Intel)", L"Чистить после обновления драйвера. Первые запуски игр будут подкомпилировать шейдеры", false,
        [] { return E({ L"%LOCALAPPDATA%\\D3DSCache", L"%LOCALAPPDATA%\\NVIDIA\\DXCache", L"%LOCALAPPDATA%\\NVIDIA\\GLCache",
                        L"%ProgramData%\\NVIDIA Corporation\\NV_Cache", L"%LOCALAPPDATA%\\AMD\\DxCache", L"%LOCALAPPDATA%\\AMD\\DxcCache",
                        L"%LOCALAPPDATA%\\AMD\\GLCache", L"%LOCALAPPDATA%\\AMD\\VkCache", L"%LOCALAPPDATA%\\Intel\\ShaderCache" }); });
    AddC(L"Кэш браузеров", L"Chrome, Edge, Яндекс, Brave, Opera, Firefox. Пароли, куки и история не трогаются. Закройте браузеры", false,
        [] {
            std::vector<std::wstring> v;
            for (auto p : { L"%LOCALAPPDATA%\\Google\\Chrome\\User Data", L"%LOCALAPPDATA%\\Microsoft\\Edge\\User Data",
                            L"%LOCALAPPDATA%\\Yandex\\YandexBrowser\\User Data", L"%LOCALAPPDATA%\\BraveSoftware\\Brave-Browser\\User Data" })
                AddChromium(v, ExpandEnv(p));
            for (auto p : { L"%LOCALAPPDATA%\\Opera Software\\Opera Stable\\Cache", L"%LOCALAPPDATA%\\Opera Software\\Opera GX Stable\\Cache" })
                v.push_back(ExpandEnv(p));
            for (auto& d : SubDirs(ExpandEnv(L"%LOCALAPPDATA%\\Mozilla\\Firefox\\Profiles"))) v.push_back(d + L"\\cache2");
            return v;
        });
    AddC(L"Кэш Discord и Steam", L"Кэш интерфейса Discord и встроенного браузера Steam", false,
        [] { return E({ L"%APPDATA%\\discord\\Cache", L"%APPDATA%\\discord\\Code Cache", L"%APPDATA%\\discord\\GPUCache",
                        L"%LOCALAPPDATA%\\Steam\\htmlcache" }); });
    AddC(L"Логи и краш-отчёты Fortnite", L"Журналы и отчёты о вылетах Fortnite и Epic CrashReporter", true,
        [] { return E({ L"%LOCALAPPDATA%\\FortniteGame\\Saved\\Logs", L"%LOCALAPPDATA%\\FortniteGame\\Saved\\Crashes", L"%LOCALAPPDATA%\\CrashReportClient" }); });
    AddC(L"Распакованные установщики драйверов", L"C:\\AMD, C:\\NVIDIA и загрузчик NVIDIA — остаются после установки драйвера", false,
        [] { return E({ L"%SystemDrive%\\AMD", L"%SystemDrive%\\NVIDIA", L"%ProgramData%\\NVIDIA Corporation\\Downloader" }); });
    AddC(L"Список недавних документов", L"Ярлыки недавно открытых файлов и списки переходов на панели задач (как в Hone)", false,
        [] { return E({ L"%APPDATA%\\Microsoft\\Windows\\Recent\\*.lnk", L"%APPDATA%\\Microsoft\\Windows\\Recent\\AutomaticDestinations",
                        L"%APPDATA%\\Microsoft\\Windows\\Recent\\CustomDestinations" }); });
    AddC(L"Кэш эскизов", L"Миниатюры картинок и видео в проводнике, пересоздаются автоматически", false,
        [] { return E({ L"%LOCALAPPDATA%\\Microsoft\\Windows\\Explorer\\thumbcache_*.db" }); });
    AddC(L"Кэш игровых лаунчеров", L"Веб-кэш и логи Epic Games, Battle.net, EA, Riot, Ubisoft. Игры и сохранения не трогаются", false,
        [] { return E({ L"%LOCALAPPDATA%\\EpicGamesLauncher\\Saved\\webcache", L"%LOCALAPPDATA%\\EpicGamesLauncher\\Saved\\webcache_4147",
                        L"%LOCALAPPDATA%\\EpicGamesLauncher\\Saved\\webcache_4430", L"%LOCALAPPDATA%\\EpicGamesLauncher\\Saved\\Logs",
                        L"%LOCALAPPDATA%\\Battle.net\\Cache", L"%LOCALAPPDATA%\\Blizzard Entertainment\\Battle.net\\Cache",
                        L"%LOCALAPPDATA%\\Electronic Arts\\EA Desktop\\Logs", L"%LOCALAPPDATA%\\Electronic Arts\\EA Desktop\\CEF\\BrowserCache",
                        L"%LOCALAPPDATA%\\Riot Games\\Riot Client\\Logs", L"%LOCALAPPDATA%\\Ubisoft Game Launcher\\logs",
                        L"%ProgramFiles(x86)%\\Steam\\logs", L"%ProgramFiles(x86)%\\Steam\\dumps" }); });
    AddC(L"Кэш Spotify, Teams и Telegram", L"Временные данные мессенджеров и музыки. Переписка и скачанные треки остаются", false,
        [] { return E({ L"%LOCALAPPDATA%\\Spotify\\Browser\\Cache", L"%LOCALAPPDATA%\\Spotify\\Data",
                        L"%APPDATA%\\Microsoft\\Teams\\Cache", L"%APPDATA%\\Microsoft\\Teams\\Code Cache", L"%APPDATA%\\Microsoft\\Teams\\GPUCache",
                        L"%APPDATA%\\Telegram Desktop\\tdata\\user_data\\cache", L"%APPDATA%\\Telegram Desktop\\tdata\\emoji\\cache" }); });
    AddC(L"Кэш Microsoft Store и приложений", L"Временные файлы магазина и UWP-приложений", false,
        [] {
            std::vector<std::wstring> v;
            for (auto& d : SubDirs(ExpandEnv(L"%LOCALAPPDATA%\\Packages"))) { if (IsDir(d + L"\\AC\\INetCache")) v.push_back(d + L"\\AC\\INetCache"); if (IsDir(d + L"\\TempState")) v.push_back(d + L"\\TempState"); }
            return v;
        });
    AddC(L"Кэш разработчика (npm, pip, VS Code)", L"Пакеты скачаются заново при следующей установке", false,
        [] { return E({ L"%LOCALAPPDATA%\\npm-cache", L"%APPDATA%\\npm-cache", L"%LOCALAPPDATA%\\pip\\cache", L"%LOCALAPPDATA%\\Yarn\\Cache",
                        L"%APPDATA%\\Code\\Cache", L"%APPDATA%\\Code\\CachedData", L"%APPDATA%\\Code\\CachedExtensionVSIXs", L"%LOCALAPPDATA%\\NuGet\\v3-cache" }); });
    AddC(L"Старые журналы установки и обновлений", L"Логи setupapi, Windows Update, MeasuredBoot и службы восстановления обновлений", false,
        [] { return E({ L"%WINDIR%\\inf\\setupapi.*.log", L"%WINDIR%\\SoftwareDistribution\\DataStore\\Logs", L"%WINDIR%\\Logs\\WindowsUpdate",
                        L"%WINDIR%\\Logs\\MeasuredBoot", L"%WINDIR%\\Logs\\SIH", L"%WINDIR%\\Logs\\waasmedic" }); });

    // ---------------- глубокая очистка: дольше, но освобождает гигабайты
    {
        auto& c = AddC(L"Старая Windows и остатки обновлений", L"Папка Windows.old, заменённые обновления, старые версии драйверов, журналы установки. Через «Очистку диска» Windows, 5–30 минут", false,
            [] { return E({ L"%SystemDrive%\\Windows.old", L"%SystemDrive%\\$Windows.~BT", L"%SystemDrive%\\$Windows.~WS" }); });
        c.special = 3; c.deep = true;
    }
    {
        auto& c = AddC(L"Хранилище компонентов WinSxS", L"Сжатие и удаление заменённых системных компонентов (DISM). Обновления по-прежнему можно удалить. 5–30 минут", false,
            [] { return std::vector<std::wstring>{}; });
        c.special = 4; c.deep = true;
    }
    AddC(L"Кэш шейдеров Steam", L"Папка shadercache во всех библиотеках Steam. Игры пересоберут шейдеры при первом запуске", false,
        [] { std::vector<std::wstring> v; for (auto& l : SteamLibraryPaths()) v.push_back(l + L"\\steamapps\\shadercache"); return v; }).deep = true;
    AddC(L"Логи и краш-отчёты игр на Unreal Engine", L"Папки Saved\\Logs и Saved\\Crashes игр в AppData (Fortnite, PUBG, Marvel Rivals и др.). Сохранения и настройки не трогаются", false,
        [] {
            std::vector<std::wstring> v;
            for (auto& d : SubDirs(ExpandEnv(L"%LOCALAPPDATA%"))) for (auto s : { L"\\Saved\\Logs", L"\\Saved\\Crashes" }) if (IsDir(d + s)) v.push_back(d + s);
            return v;
        }).deep = true;
    AddC(L"Кэш обновлений установщиков ($PatchCache$)", L"Копии файлов, которые Windows Installer хранит для исправлений программ. Microsoft разрешает удалять эту папку", false,
        [] { return E({ L"%WINDIR%\\Installer\\$PatchCache$" }); }).deep = true;
    AddC(L"Временные файлы других пользователей", L"Папки Temp в профилях остальных учётных записей этого ПК", false,
        [] {
            std::vector<std::wstring> v; std::wstring me = ExpandEnv(L"%USERPROFILE%");
            for (auto& d : SubDirs(ExpandEnv(L"%SystemDrive%\\Users"))) if (!IEq(d, me) && IsDir(d + L"\\AppData\\Local\\Temp")) v.push_back(d + L"\\AppData\\Local\\Temp");
            return v;
        }).deep = true;
    AddC(L"Журналы OneDrive, Office и Windows Defender", L"Логи синхронизации и история проверок — только для диагностики", false,
        [] { return E({ L"%LOCALAPPDATA%\\Microsoft\\OneDrive\\logs", L"%LOCALAPPDATA%\\Microsoft\\Office\\OTele", L"%TEMP%\\Diagnostics",
                        L"%ProgramData%\\Microsoft\\Windows Defender\\Scans\\History\\Service\\DetectionHistory" }); }).deep = true;

    AddC(L"Корзина", L"Файлы будут удалены безвозвратно", false, [] { return std::vector<std::wstring>{}; }).special = 1;
    AddC(L"Сбросить DNS-кэш", L"Помогает, если какой-то сайт или сервер «не находится»", true, [] { return std::vector<std::wstring>{}; }).special = 2;
}
