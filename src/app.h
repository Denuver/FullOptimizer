#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <string>
#include <vector>
#include <functional>
#include <cstdint>
#include <map>
#include <atomic>
#include <set>

// ============================================================ о программе
#define APP_NAME    L"FullOptimizer"
#define APP_VERSION L"3.6"
#define APP_AUTHOR  L"Denuver"
#define APP_GITHUB  L"https://github.com/Denuver"

// ============================================================ общее
extern HWND g_mainHwnd;
#define WM_APP_TASKDONE (WM_APP + 1)
#define WM_APP_REDRAW   (WM_APP + 2)

void Log(const std::wstring& s);
std::vector<std::wstring> LogSnapshot();
std::wstring LastLog();

std::wstring Fmt(const wchar_t* f, ...);
std::wstring FormatSize(uint64_t bytes);
std::wstring ExpandEnv(const std::wstring& s);
std::wstring ExeDir();
std::string  ToUtf8(const std::wstring& s);
std::wstring FromUtf8(const std::string& s);
std::wstring GuidStr(const GUID& g);
bool         StrGuid(const std::wstring& s, GUID& g);
bool         IEq(const std::wstring& a, const std::wstring& b);

DWORD RunHidden(const std::wstring& cmd, std::wstring* out = nullptr, DWORD timeoutMs = 600000);
void  RunConsole(const std::wstring& cmd);
void  OpenTarget(const std::wstring& target, const std::wstring& args = L"");
bool  IsLaptop();
bool  IsAdmin();

// ============================================================ бэкап (backup.dat рядом с exe)
// Запись: kind + tweakId + поля. kind: R=реестр, S=служба, V=значение питания, P=схема питания, T=маркер твика
void BackupLoad();
void BackupSave();
bool BackupHas(const std::wstring& kind, const std::wstring& tweak);
bool BackupGet(const std::wstring& kind, const std::wstring& tweak, std::vector<std::wstring>& f);
void BackupPut(const std::wstring& kind, const std::wstring& tweak, const std::vector<std::wstring>& f);
void BackupErase(const std::wstring& kind, const std::wstring& tweak);
struct BackupRec { std::wstring kind, tweak; std::vector<std::wstring> f; };
std::vector<BackupRec>& BackupRecs();
std::wstring BackupFilePath();   // где лежит backup.dat (рядом с exe или в ProgramData)
bool InstallWinget(std::wstring& err);   // поставить winget официальным способом Microsoft (PowerShell-модуль WinGet.Client)

// ============================================================ твики
enum DefKind { DEF_DELETE, DEF_DWORD, DEF_SZ };
struct RegOp {
    HKEY root; std::wstring path, name;
    DWORD type; DWORD d; std::wstring s;           // целевое значение
    DefKind defKind; DWORD defD; std::wstring defS; // значение Windows по умолчанию (если нет бэкапа)
};
RegOp RD (HKEY root, const std::wstring& path, const std::wstring& name, DWORD v, DWORD def);
RegOp RDx(HKEY root, const std::wstring& path, const std::wstring& name, DWORD v);               // по умолчанию — значения нет
RegOp RS (HKEY root, const std::wstring& path, const std::wstring& name, const std::wstring& v, const std::wstring& def);
RegOp RSx(HKEY root, const std::wstring& path, const std::wstring& name, const std::wstring& v);

struct SvcOp { std::wstring name; DWORD start; DWORD defStart; bool defDelayed; };
struct PowOp { GUID sub, setting; DWORD value, def; };

enum Category { CAT_PERF, CAT_GAMES, CAT_GPU, CAT_NET, CAT_INPUT, CAT_MEM, CAT_UI, CAT_PRIVACY, CAT_SERVICES, CAT_APPS, CAT_EXPERT, CAT_POTATO, CAT_COUNT };
enum Risk { RISK_SAFE, RISK_MED, RISK_HIGH };

struct Tweak {
    std::wstring id, title, desc;
    int  cat = 0, risk = RISK_SAFE;
    bool rec = false, desktopOnly = false, reboot = false;
    bool manualRevert = false;                 // не откатывается массово (удалённые приложения)
    bool win11Only = false;                    // есть только в Windows 11 — на Windows 10 скрыт
    bool potato = false;                       // ещё и в разделе «Супер-картошка» (твик из другого раздела)
    std::vector<RegOp> reg;
    std::vector<SvcOp> svc;
    std::vector<PowOp> pow;
    std::function<std::vector<RegOp>()> dyn;   // операции, вычисляемые на лету (сетевые адаптеры и т.п.)
    std::function<bool()> check;               // собственная проверка
    std::function<void()> apply, revert;       // собственные действия
    std::function<void()> refresh;             // применить без перезахода (SystemParametersInfo и т.п.)
    // состояние
    bool available = true, applied = false;
};

std::vector<Tweak>& Tweaks();
void InitTweaks();
const wchar_t* CategoryName(int c);
const wchar_t* CategoryDesc(int c);
const wchar_t* CategoryIcon(int c);
bool IsRecommended(const Tweak& t);
bool InFullOptimize(const Tweak& t);   // рекомендуемые, кроме удаления приложений
inline bool InCat(const Tweak& t, int c) { return t.cat == c || (c == CAT_POTATO && t.potato); }   // твик показан в этом разделе
const std::vector<std::pair<std::wstring, std::vector<std::wstring>>>& PotatoGroups();   // «Супер-картошка»: группы и порядок
bool PotatoAutoPick(const Tweak& t);   // попадает ли в «Выбрать для картошки»
bool TweakIsApplied(Tweak& t);
bool TweakIsAvailable(Tweak& t);
bool ApplyTweak(Tweak& t);
bool RevertTweak(Tweak& t);
void RefreshTweakStates();
int  RevertAllTweaks();
bool CreateRestorePoint();

// низкоуровневые помощники (для собственных твиков)
bool   RegWriteDword(HKEY root, const std::wstring& path, const std::wstring& name, DWORD v);
bool   RegWriteSz(HKEY root, const std::wstring& path, const std::wstring& name, const std::wstring& v);
bool   RegReadDword(HKEY root, const std::wstring& path, const std::wstring& name, DWORD& v);
bool   RegReadSz(HKEY root, const std::wstring& path, const std::wstring& name, std::wstring& v);
bool   RegKeyExists(HKEY root, const std::wstring& path);
std::vector<std::wstring> RegSubkeys(HKEY root, const std::wstring& path);
GUID   ActiveScheme();
std::wstring SchemeName(const GUID& g);

// ============================================================ очистка
struct Cleaner {
    std::wstring title, desc;
    bool sel = false;
    std::function<std::vector<std::wstring>()> targets;  // папки (очищается содержимое) или маски файлов
    int special = 0;                                      // 1 = корзина, 2 = DNS, 3 = «Очистка диска» Windows, 4 = DISM
    bool deep = false;                                    // раздел «Глубокая очистка»
    std::vector<std::wstring> stopSvc;
    int64_t size = -1;                                    // -1 = не измерено
};
std::vector<Cleaner>& Cleaners();
void     InitCleaners();
int64_t  MeasureCleaner(Cleaner& c);
uint64_t RunCleaner(Cleaner& c);

// ============================================================ автозагрузка
struct StartupItem {
    std::wstring name, command, source;
    HKEY approvedRoot; std::wstring approvedPath;
    bool enabled = true;
};
std::vector<StartupItem> EnumStartup();
bool SetStartupEnabled(StartupItem& it, bool on);

// ============================================================ установка программ (winget)
enum { PKG_CHECKING, PKG_ABSENT, PKG_INSTALLED, PKG_QUEUED, PKG_INSTALLING, PKG_FAILED, PKG_REMOVING, PKG_UPDATING };
struct Pkg { std::wstring id, name, desc; int group = 0; int state = PKG_CHECKING; bool sel = false, upgrade = false; };
std::vector<Pkg>& Packages();
const wchar_t* PkgGroupName(int g);
int  PkgGroupCount();
void InitPackages();
int  WingetDetect();                       // 1 — winget работает; заполняет состояния
bool WingetInstall(Pkg& p, std::wstring& err);
bool WingetUpgrade(Pkg& p, std::wstring& err);
bool WingetUninstall(Pkg& p, std::wstring& err);

// диагностика (diag.cpp)
struct PingResult { std::wstring name, host, ip; int ms = -1, loss = 0; };
std::vector<PingResult> PingTest(std::function<void(int)> progress);
struct BigFile { std::wstring path; uint64_t size = 0; };
std::vector<BigFile> FindBigFiles(uint64_t minSize, int maxCount, std::function<void(const std::wstring&)> progress);
std::wstring ExportTweakProfile();                      // путь к сохранённому файлу или ""
std::vector<std::wstring> ReadTweakProfile(const std::wstring& path);
std::wstring PickProfileFile(HWND owner);

// ============================================================ игровой буст (games.cpp)
enum { GCFG_NONE, GCFG_FORTNITE, GCFG_CS2, GCFG_APEX, GCFG_MINECRAFT, GCFG_GTA5, GCFG_ROCKET, GCFG_LOL, GCFG_UE, GCFG_VALORANT };
struct GameInfo {
    std::wstring key, name, source, dir, exe; int cfg = GCFG_NONE;
    std::vector<std::wstring> cfgDirs;   // где искать настройки игры на Unreal Engine
    bool custom = false;                 // добавлена вручную
};
int SteamCatalogCount();
std::vector<GameInfo> DetectGames();
std::vector<Tweak>& GameTweaks();
Tweak& GameBoostTweak(const GameInfo& g);   // приоритет CPU + мощная видеокарта для exe игры
bool GameCfgAvailable(const GameInfo& g);
bool GameCfgApplied(const GameInfo& g);
bool GameCfgApply(const GameInfo& g, std::wstring& err);
bool GameCfgRestore(const GameInfo& g, std::wstring& err);
std::wstring GameCfgDryRun(const GameInfo& g);   // что изменится, без записи
std::wstring PickGameExe(HWND owner);
bool AddCustomGame(const std::wstring& exe, std::wstring& err);
void RemoveCustomGame(const std::wstring& exe);
std::wstring SteamPath();
std::vector<std::wstring> SteamLibraryPaths();

// ============================================================ параметры запуска Steam (steamlaunch.cpp)
std::map<std::wstring, std::wstring> SteamLaunchAll();   // appid → параметры (аккаунт, который последним входил в Steam)
bool SteamLaunchSet(const std::wstring& appid, const std::wstring& opts, std::wstring& err);   // только при закрытом Steam
bool SteamLaunchEdit(std::string& vdf, const std::wstring& appid, const std::wstring& opts, std::wstring& err);   // правка текста файла
std::map<std::wstring, std::wstring> SteamLaunchParse(const std::string& vdf);
std::wstring SteamLocalConfig();
bool SteamRunning();
bool SteamShutdown(int timeoutMs);   // steam.exe -shutdown и ждать выхода
void SteamStartAsUser();             // запустить снова обычным пользователем (не от администратора)

// ============================================================ Fortnite
struct FortniteInfo {
    bool iniFound = false, running = false, backup = false;
    bool perfMode = false, fpsCapped = false, vsync = false, fullscreen = false, nanite = false, rayTracing = false, mouseAccel = false, lateGame = false;
    std::wstring iniPath, installDir, mode, fpsLimit, window, quality, resolution;
    int shadow = -1, view = -1;
    float qualityAvg = -1;
};
FortniteInfo FortniteScan();
bool FortniteApplyMax(std::wstring& err);
bool FortniteApplyLate(int fpsCap, std::wstring& err);   // профиль для финальных зон; fpsCap 0 — без лимита
bool FortniteRestore(std::wstring& err);
bool FortniteSelfTest(const std::wstring& copyPath, std::wstring& report);
bool ProcessRunning(const wchar_t* exe);

// ============================================================ замер FPS (fpsbench.cpp)
struct FpsRun {
    unsigned long long when = 0, boot = 0;      // когда и после какой загрузки Windows
    std::wstring exe, title; double sec = 0, avg = 0, low1 = 0, low01 = 0; int frames = 0, hz = 0;
    std::set<std::wstring> tweaks;              // какие твики были включены
    std::vector<float> series;                  // ход FPS для графика
};
struct FpsDelta { double before = 0, after = 0, pct = 0, noise = 0; int sign = 0; };   // sign: изменение больше погрешности — вверх или вниз
enum { FV_SAME, FV_BETTER, FV_WORSE, FV_MIXED };
struct FpsChange { std::wstring id; bool on = false, pending = false; };                // pending — ждёт перезагрузки
struct FpsCompare {
    bool have = false, pair = false, rough = false, capped = false; int verdict = FV_SAME, nBefore = 0, nAfter = 0, pending = 0;
    FpsRun before, after; FpsDelta avg, low1, low01; std::vector<FpsChange> changed;
};
struct FpsAuto { std::wstring id, title; unsigned long long when = 0; int verdict = FV_SAME; FpsDelta avg, low1; };   // before — твик выключен, after — включён
std::vector<FpsRun> FpsLoadRuns(); bool FpsSaveRuns(const std::vector<FpsRun>& v);
std::vector<FpsAuto> FpsLoadAuto(); void FpsSaveAuto(const std::vector<FpsAuto>& v);
std::set<std::wstring> FpsTweakSet(); unsigned long long FpsBootId();
FpsCompare FpsMakeCompare(const std::vector<FpsRun>& all, const std::wstring& exe);
bool FpsEngine(std::wstring& err); void FpsEngineStop(); double FpsNow(DWORD pid);
DWORD FpsForeground(std::wstring& exe, std::wstring& title);
bool FpsMeasure(DWORD pid, int sec, FpsRun& r, const std::atomic<bool>& stop, std::function<void(int)> tick, std::wstring& err, bool anyWindow);
std::vector<int> FpsAutoTweaks();
bool FpsAutoTest(int tweak, DWORD pid, FpsAuto& out, const std::atomic<bool>& stop, std::function<void(int)> tick, std::wstring& err, int pairs, int blockSec, bool anyWindow);
bool FpsAutoRecover();                          // вернуть питание, если автопроверку прервало выключение ПК
bool FpsSelfTest(std::wstring& report);
bool ProTweakTest(std::wstring& report);        // применить и вернуть каждый твик из tweaks_pro.cpp (нужны права администратора)

// ============================================================ удаление программ (uninstall.cpp)
struct Program {
    std::wstring name, publisher, version, location, uninst, uninstDir, key, id, steam;   // uninstDir — где лежит деинсталлятор; steam — номер игры
    HKEY root = HKEY_LOCAL_MACHINE; uint64_t size = 0; int date = 0;                      // date — ГГГГММДД
    bool component = false, msi = false, broken = false;                                  // component — Visual C++, .NET, драйверы; broken — деинсталлятора нет
};
enum { LF_DIR, LF_FILE, LF_KEY, LF_VALUE, LF_SERVICE, LF_TASK };
struct Leftover { int kind = LF_DIR; HKEY root = nullptr; std::wstring path, value, note; uint64_t size = 0; bool sel = false, data = false; };   // data — настройки и сохранения
std::vector<Program> EnumPrograms();
bool ProgramInstalled(const Program& p);
uint64_t FolderSize(const std::wstring& dir, const std::atomic<bool>* stop);
int  RunUninstaller(const Program& p, const std::atomic<bool>& stop, std::wstring& err);   // 1 — удалена, 0 — осталась, −1 — не запустился
std::vector<Leftover> FindLeftovers(const Program& p);
bool RemoveLeftover(const Leftover& l, const std::wstring& backupDir, int index, std::wstring& err);   // файлы — в корзину, реестр — с копией .reg
std::wstring UninstallBackupDir();
bool UninstallSelfTest(std::wstring& report);

// ============================================================ VALORANT (valorant.cpp)
// уровни: −1 — в файле нет (стандартное значение игры), 0 — минимум
struct ValorantInfo {
    bool found = false, running = false, backup = false, minimal = false, vsync = false, fullscreen = true;
    int accounts = 0, detail = -1, material = -1, texture = -1, aa = -1, aniso = -1, reflex = -1, shadows = -1, fpsCap = 0;
    float quality = -1;
    std::wstring resolution;
};
struct VanguardInfo { bool installed = false, driverRunning = false, testSigning = false; int tpm2 = -1, secureBoot = -1, hvci = -1; };   // −1 — не удалось узнать
ValorantInfo ValorantScan();
VanguardInfo VanguardScan();
bool ValorantApply(int& changed, std::wstring& err);
bool ValorantRestore(std::wstring& err);          // возвращает только графику: прицел и чувствительность остаются
void ValorantSetBase(const std::wstring& dir);    // проверка на копии папки настроек

// ============================================================ информация о системе
struct Tip { int level; std::wstring text; };   // 0 = ок, 1 = совет, 2 = важно
struct SysInfo {
    std::wstring cpu, gpu, os, build, plan, ramType, monitor;
    int cores = 0, threads = 0;
    uint64_t vram = 0, ramTotal = 0, ramUsed = 0, diskTotal = 0, diskFree = 0;
    int ramSpeed = 0, ramModules = 0, monW = 0, monH = 0, monHz = 0, monMaxHz = 0;
    double cpuLoad = 0, ramLoad = 0;
    bool laptop = false, onBattery = false;
    int  sysDiskHdd = -1;   // системный диск: 1 — жёсткий диск (HDD), 0 — SSD, -1 — не удалось узнать
    std::vector<Tip> tips;
};
SysInfo& Sys();
void InitSysInfo();
void SampleSys();
void BuildTips();
std::wstring UptimeStr();

// ============================================================ монитор (monitor.cpp)
// gpu и disk = -1 — счётчик недоступен в этой Windows; down/up — байт в секунду
struct MonSample { float cpu = 0, ram = 0, gpu = -1, disk = -1; double down = 0, up = 0; };
// процессы одной программы вместе (chrome.exe ×25 → «Google Chrome»)
struct ProcGroup { std::wstring exe, title, path; int count = 0; double cpu = 0; uint64_t ram = 0; bool protect = false, self = false; std::vector<DWORD> pids; };
void MonitorKeepAlive(bool processes);          // страница с графиками открыта — собирать данные ещё 2.5 с
std::vector<MonSample> MonitorHistory();        // до 120 последних секунд
int  MonitorVersion();                          // растёт с каждым замером — чтобы не пересчитывать данные каждый кадр
std::vector<ProcGroup> MonitorProcesses();
bool IsProtectedProcess(const std::wstring& exe);   // системные — завершать нельзя
int  KillProcessGroup(const ProcGroup& g, std::wstring& err);

// ============================================================ здоровье дисков (diskhealth.cpp)
// health: 0 — исправен, 1 — предупреждение, 2 — неисправен (оценка Windows); -1 — нет данных
struct DiskHealth { std::wstring id, name; int media = 0, bus = 0, health = -1, temp = -1, tempMax = -1, wear = -1; uint64_t size = 0; int64_t hours = -1, readErr = -1, writeErr = -1; bool reliability = false; };
std::vector<DiskHealth> ReadDiskHealth();       // WMI, 1–3 с — только из фонового потока
std::wstring DiskKindName(const DiskHealth& d); // «NVMe SSD», «SATA SSD», «USB SSD», «HDD»…

// ============================================================ доп. инструменты (tools.cpp)
std::wstring DesktopPath();
bool     MemListInfo(uint64_t& freeB, uint64_t& standbyB);
uint64_t PurgeStandbyMemory(bool lowOnly, std::wstring& msg);
bool AutoRamEnabled(); int AutoRamRuns(); void SetAutoRam(bool on);
// «Режим матча»: пока запущена игра, фоновые браузеры и лаунчеры работают с пониженным приоритетом
void SetMatchGames(const std::vector<GameInfo>& games);
bool MatchModeOn(); void SetMatchMode(bool on);   // off — сразу вернуть приоритеты
std::wstring MatchGame(); int MatchLowered();     // запущенная игра и сколько процессов понижено
int MatchSelfTest(DWORD pid, bool restore);       // для самотеста: понизить или вернуть один процесс
std::wstring MatchDetect(int& background);        // какая игра запущена и сколько фоновых процессов (ничего не меняет)
bool  TimerResHeld(); float TimerResCurrentMs(); bool SetTimerResHold(bool on);
std::vector<std::wstring> RunningBackgroundApps();
int  KillBackgroundApps();
void RestartGpuDriver();
bool RestartAudio();
const wchar_t* DnsPresetName(int i);
int  DnsPresetCount();
bool SetDnsPreset(int i, std::wstring& err);
std::wstring CurrentDns();
int  DnsPresetMatch(const std::wstring& cur);
std::vector<int> DnsLatency();
std::wstring ExportWifiPasswords(int& count);
std::wstring ExportInstalledApps(int& count);
std::wstring ExportSystemReport();
bool CreateGodMode();
bool CreateDesktopShortcut();
void RebuildIconCache();
bool ScheduleShutdown(int minutes, bool reboot);   // minutes <= 0 — отменить
int  ShutdownSecondsLeft(bool* reboot = nullptr);
// интернет (tools.cpp)
struct NetConn { std::wstring name, alias; bool wifi = false, ethernet = false, virt = false; uint64_t speed = 0; };
std::vector<NetConn> ActiveConnections();         // подключения со шлюзом, сначала настоящие адаптеры
struct SpeedResult { double mbps = 0, mb = 0; int ping = -1, jitter = -1, loss = 0; std::wstring err; };
SpeedResult SpeedTest(std::function<void(double mbps, int pct)> progress);   // загрузка с speed.cloudflare.com
int  FastestDns(const std::vector<int>& lat);     // номер пресета DNS с наименьшей задержкой или -1

// ============================================================ возможные проблемы (problems.cpp)
enum { FIX_NONE, FIX_TASK, FIX_PAGE, FIX_OPEN };
struct Problem {
    std::wstring id, title, desc, fixLabel, target;   // target: страница (clean, startup, fortnite, net) или что открыть («программа|аргументы»)
    int level = 1, kind = FIX_NONE;                    // level: 2 — важно, 1 — желательно
    bool confirm = false, reboot = false;
    std::function<bool(std::wstring& err)> fix;        // для FIX_TASK, выполняется в фоне
};
std::vector<Problem> DetectProblems();
bool SetMaxRefreshRate(std::wstring& err);
int  ResetInputDefaults();   // стандартные настройки клавиатуры и мыши, возвращает число изменённых параметров

// совместимость с разными версиями Windows (подключать после windows.h)
#include "compat.h"
