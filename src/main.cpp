#include "ui.h"
#include <windowsx.h>
#include <dwmapi.h>
#include "window.h"
#include <shellapi.h>
#include <wincodec.h>
#include <tlhelp32.h>
#include <thread>
#include <atomic>
#include <mutex>
#include <algorithm>
#include <fstream>
#include <set>
#include <map>

using namespace ui;

void SetBackupPath(const std::wstring& p);

// ============================================================ состояние
// размер окна в логических пикселях — меняется при растягивании и развёртывании
static const float BASE_W = 1260, BASE_H = 860, MIN_W = 1200, MIN_H = 720, SIDE_FULL = 272, SIDE_MINI = 76, TOPH = 54;
static float SIDEW = SIDE_FULL, X0 = SIDEW + 24;   // боковое меню сворачивается до значков — ширина меняется плавно
static const float Y0 = TOPH + 6;
static float W = BASE_W, H = BASE_H, X1 = W - 36, CW = X1 - X0, Y1 = H - 26;
static void SetLogicalSize(float w, float h) { W = w; H = h; X0 = SIDEW + 24; X1 = W - 36; CW = X1 - X0; Y1 = H - 26; }

enum Page { P_HOME, P_SCAN, P_GAMES, P_FORTNITE, P_CAT0, P_CLEAN = P_CAT0 + CAT_COUNT, P_STARTUP, P_INSTALL, P_TOOLS, P_DIAG, P_THEME, P_LOG, P_INFO, P_NET, P_PROBLEMS, P_MONITOR, P_VALORANT, P_UNINST, P_FPS, P_COUNT };
static std::atomic<int> g_winget{ -1 };   // -1 проверяем, 0 нет winget, 1 работает
static int g_page = P_SCAN;

// ---- сканирование
static const wchar_t* SCAN_STEPS[] = { L"Сведения о системе", L"Твики и настройки Windows", L"Службы и загрузчик", L"Предустановленные приложения",
                                       L"Автозагрузка", L"Мусор и временные файлы", L"Установленные игры", L"Рекомендации" };
static const int SCAN_N = 8;
static std::atomic<bool> g_scanning{ false };
static std::atomic<int> g_scanStep{ 0 };
struct ScanRes { bool done = false; std::wstring when; uint64_t junk = 0; std::vector<std::wstring> bloat; };
static ScanRes g_scan;
static FortniteInfo g_fn;
static std::mutex g_pendMx;
static bool g_pendReady = false;
static ScanRes g_pendScan;
static FortniteInfo g_pendFn;
static std::vector<StartupItem> g_pendStartup;

// ---- найденные игры для «Игрового буста»
static std::vector<GameInfo> g_games;
static std::vector<char> g_gameBoost, g_gameCfg;   // g_gameCfg: 0 — настроек нет, 1 — можно применить, 2 — применено
static std::vector<GameInfo> g_pendGames;          // результат фонового поиска
static std::vector<Problem> g_problems, g_pendProblems;   // «Возможные проблемы»
static bool g_pendProbReady = false, g_problemsChecked = false;
static void FindProblemsWork() {
    auto found = DetectProblems();
    std::lock_guard<std::mutex> lk(g_pendMx);
    g_pendProblems = found; g_pendProbReady = true;
}
static void TakeProblems() {
    std::lock_guard<std::mutex> lk(g_pendMx);
    if (g_pendProbReady) { g_problems = g_pendProblems; g_pendProbReady = false; g_problemsChecked = true; }
}
static bool g_pendGamesReady = false;
static void RefreshGames() {                       // папки игр обходит DetectGames() в фоне, здесь только состояние
    {
        std::lock_guard<std::mutex> lk(g_pendMx);
        if (g_pendGamesReady) { g_games = g_pendGames; g_pendGamesReady = false; SetMatchGames(g_games); }
    }
    g_gameBoost.assign(g_games.size(), 0); g_gameCfg.assign(g_games.size(), 0);
    for (size_t i = 0; i < g_games.size(); i++) {
        auto& g = g_games[i];
        if (!g.exe.empty()) g_gameBoost[i] = TweakIsApplied(GameBoostTweak(g)) ? 1 : 0;
        if (g.cfg != GCFG_NONE && g.cfg != GCFG_FORTNITE && GameCfgAvailable(g)) g_gameCfg[i] = GameCfgApplied(g) ? 2 : 1;
    }
}
static void FindGamesWork() {
    auto found = DetectGames();
    std::lock_guard<std::mutex> lk(g_pendMx);
    g_pendGames = found; g_pendGamesReady = true;
}

// ---- режим и онбординг
enum Onboard { OB_NONE, OB_CHOOSE, OB_QUIZ, OB_PLAN, OB_RUN, OB_DONE };
static int g_ob = OB_NONE;
static int g_mode = 0;   // 0 — не выбран, 1 — новичок, 2 — профи

static HWND g_hwnd = nullptr;
static ID2D1HwndRenderTarget* g_hrt = nullptr;
static float g_scale = 1.f;       // итоговый масштаб = DPI монитора × масштаб интерфейса
static float g_dpiScale = 1.f;

static std::atomic<bool> g_busy{ false }, g_needReboot{ false }, g_analyzing{ false };
static std::atomic<int> g_progCur{ 0 }, g_progTot{ 0 };
static std::mutex g_busyMx;
static std::wstring g_busyText;
static int g_pendingTweak = -1;
static std::vector<StartupItem> g_startup;
static std::wstring g_search;   // строка поиска (магазин, инструменты)

static void SetBusyText(const std::wstring& s) { std::lock_guard<std::mutex> lk(g_busyMx); g_busyText = s; if (g_hwnd) PostMessageW(g_hwnd, WM_APP_REDRAW, 0, 0); }
static std::wstring BusyText() { std::lock_guard<std::mutex> lk(g_busyMx); return g_busyText; }

static void StartTask(const std::wstring& text, std::function<void()> fn) {
    if (g_busy) return;
    g_busy = true; g_progCur = 0; g_progTot = 0;
    SetBusyText(text);
    std::thread([fn] {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        // ошибка в фоновой операции не должна закрывать всю программу
        try { fn(); }
        catch (const std::exception& e) { Log(L"✗ Операция прервана: " + FromUtf8(e.what())); }
        catch (...) { Log(L"✗ Операция прервана из-за неизвестной ошибки"); }
        CoUninitialize();
        if (g_hwnd) PostMessageW(g_hwnd, WM_APP_TASKDONE, 0, 0);
    }).detach();
}

struct Modal { bool open = false; std::wstring title, text, yes; bool danger = false; std::function<void()> onYes; };
static Modal g_modal;
static void ShowToast(const std::wstring& text, int kind = 0);

// ============================================================ выбор твиков: сначала отмечаем, потом «Применить» слева внизу
static std::map<int, bool> g_sel;          // твик → каким он должен стать после «Применить»
// 2.9: твик, найденный быстрым поиском, — страница прокручивается к нему и он ненадолго подсвечивается
static int g_focusTweak = -1;
static bool g_focusPending = false;
static ULONGLONG g_focusAt = 0;
static std::set<int> g_selRunning;         // что применяется прямо сейчас (для индикатора)
static bool SelTarget(int i) { auto it = g_sel.find(i); return it != g_sel.end() ? it->second : Tweaks()[i].applied; }
static void SelSet(int i, bool on) { if (Tweaks()[i].applied == on) g_sel.erase(i); else g_sel[i] = on; }
static int SelInCat(int cat) { int n = 0; for (auto& s : g_sel) if (InCat(Tweaks()[s.first], cat)) n++; return n; }
static void ApplySelection() {
    if (g_sel.empty() || g_busy) return;
    std::vector<std::pair<int, bool>> l(g_sel.begin(), g_sel.end());
    g_selRunning.clear(); for (auto& s : l) g_selRunning.insert(s.first);
    g_sel.clear();
    StartTask(L"Применяю выбранное…", [l] {
        g_progTot = (int)l.size(); int a = 0, r = 0;
        for (auto& s : l) {
            Tweak& tw = Tweaks()[s.first];
            SetBusyText((s.second ? L"Применяю: " : L"Откатываю: ") + tw.title);
            Log((s.second ? L"→ " : L"↺ ") + tw.title);
            if (s.second) { ApplyTweak(tw); if (tw.reboot) g_needReboot = true; a++; } else { RevertTweak(tw); r++; }
            g_progCur++;
        }
        Log(r ? Fmt(L"✔ Готово: включено %d, выключено %d", a, r) : Fmt(L"✔ Готово: применено твиков — %d", a));
    });
}
// выбрать список твиков; возвращает, сколько добавлено
static int SelectMany(const std::vector<int>& l) { int n = 0; for (int i : l) if (!SelTarget(i)) { SelSet(i, true); n++; } return n; }
static void SelectedToast(int n) {
    if (n) ShowToast(Fmt(L"Выбрано %d — нажмите «Применить» слева внизу", n), 1);
    else ShowToast(L"Рекомендуемые твики уже включены", 1);
}
static void Confirm(const std::wstring& title, const std::wstring& text, const std::wstring& yes, std::function<void()> fn, bool danger = false) {
    g_modal.open = true; g_modal.title = title; g_modal.text = text; g_modal.yes = yes; g_modal.onYes = fn; g_modal.danger = danger;
}

// 3.2: ровные карточки без бликов; при наведении светлеют фон и рамка
static void Card(R r, float hover = 0) {
    Fill(r, Mix(C(CARD), C(CARD2), hover), 16);
    Stroke(r, C(BORDER, 0.55f + 0.45f * hover), 16);
}
// крупные карточки-заголовки: ровный фон с лёгким оттенком темы
static void HeroCard(R r, float rad) { Fill(r, Mix(C(CARD), C(ACC1), 0.10f), rad); Stroke(r, Mix(C(BORDER), C(ACC1), 0.35f), rad); }
static float PageHeader(const std::wstring& title, const std::wstring& sub) {
    Text(title, Rc(X0, Y0, CW * 0.6f, 38), 26, C(TEXT), 600, AL_LEFT, true);
    Text(sub, Rc(X0, Y0 + 38, CW * 0.62f, 22), 13, C(MUTED), 400, AL_LEFT, true);
    return Y0 + 76;
}

// ============================================================ действия
static int RecTotal(int& applied) {
    int tot = 0; applied = 0;
    for (auto& t : Tweaks()) if (InFullOptimize(t) && t.available) { tot++; if (t.applied) applied++; }
    return tot;
}

static void ApplyList(std::vector<int> idx, bool apply) {
    g_progTot = (int)idx.size();
    for (int i : idx) {
        Tweak& t = Tweaks()[i];
        SetBusyText((apply ? L"Применяю: " : L"Откатываю: ") + t.title);
        Log((apply ? L"→ " : L"↺ ") + t.title);
        if (apply) { ApplyTweak(t); if (t.reboot) g_needReboot = true; }
        else RevertTweak(t);
        g_progCur++;
    }
}

static void DoFullOptimize() {
    std::vector<int> idx;
    for (int i = 0; i < (int)Tweaks().size(); i++) { auto& t = Tweaks()[i]; if (InFullOptimize(t) && t.available && !t.applied) idx.push_back(i); }
    std::vector<int> cl;
    for (int i = 0; i < (int)Cleaners().size(); i++) if (Cleaners()[i].sel) cl.push_back(i);
    StartTask(L"Создаю точку восстановления…", [idx, cl] {
        Log(L"═══ Полная оптимизация ═══");
        CreateRestorePoint();
        ApplyList(idx, true);
        g_progTot = (int)(idx.size() + cl.size());
        uint64_t freed = 0;
        for (int i : cl) {
            Cleaner& c = Cleaners()[i];
            SetBusyText(L"Очистка: " + c.title);
            uint64_t f = RunCleaner(c); freed += f;
            Log(L"🧹 " + c.title + (f ? L" — " + FormatSize(f) : L""));
            g_progCur++;
        }
        Log(Fmt(L"✔ Готово: применено твиков — %d, освобождено — %s", (int)idx.size(), FormatSize(freed).c_str()));
        g_needReboot = true;
    });
}

static void DoAnalyze() {
    for (auto& c : Cleaners()) c.size = -1;
    g_analyzing = true;
    StartTask(L"Анализ мусора…", [] {
        g_progTot = (int)Cleaners().size();
        uint64_t total = 0;
        for (auto& c : Cleaners()) { SetBusyText(L"Анализ: " + c.title); int64_t s = MeasureCleaner(c); if (c.sel && s > 0) total += s; g_progCur++; }
        Log(L"🔍 Анализ: можно освободить " + FormatSize(total));
        g_analyzing = false;
    });
}
static void DoClean() {
    std::vector<int> cl;
    for (int i = 0; i < (int)Cleaners().size(); i++) if (Cleaners()[i].sel) cl.push_back(i);
    if (cl.empty()) { Log(L"Ничего не выбрано для очистки"); return; }
    StartTask(L"Очистка…", [cl] {
        g_progTot = (int)cl.size();
        uint64_t freed = 0;
        for (int i : cl) {
            Cleaner& c = Cleaners()[i];
            SetBusyText(L"Очистка: " + c.title);
            uint64_t f = RunCleaner(c); freed += f;
            Log(L"🧹 " + c.title + (f ? L" — " + FormatSize(f) : L""));
            g_progCur++;
        }
        Log(L"✔ Очистка завершена, освобождено " + FormatSize(freed) + L" (занятые программами файлы пропущены)");
    });
}

// ============================================================ сканирование ПК
static void RefreshCats(std::initializer_list<int> cats) {
    for (auto& t : Tweaks())
        for (int c : cats) if (t.cat == c) { t.available = TweakIsAvailable(t); t.applied = t.available && TweakIsApplied(t); }
}
static void ScanWork(bool slow) {
    auto step = [&](int i) { g_scanStep = i; g_progCur = i; SetBusyText(std::wstring(L"Сканирование: ") + SCAN_STEPS[i]); if (slow) Sleep(220); };
    g_progTot = SCAN_N;
    ScanRes r;
    step(0); SampleSys();
    step(1); RefreshCats({ CAT_PERF, CAT_GAMES, CAT_GPU, CAT_NET, CAT_INPUT, CAT_MEM, CAT_UI, CAT_PRIVACY });
    step(2); RefreshCats({ CAT_SERVICES, CAT_EXPERT });
    step(3); RefreshCats({ CAT_APPS });
    for (auto& t : Tweaks()) if (t.cat == CAT_APPS && t.available && !t.applied) r.bloat.push_back(t.title.substr(t.title.find(L' ') + 1));
    step(4); auto su = EnumStartup();
    step(5); for (auto& c : Cleaners()) { int64_t s = MeasureCleaner(c); if (c.sel && s > 0) r.junk += s; }
    step(6); FortniteInfo fi = FortniteScan(); FindGamesWork(); FindProblemsWork();
    step(7);
    SYSTEMTIME st; GetLocalTime(&st);
    r.when = Fmt(L"%02d.%02d.%04d в %02d:%02d", st.wDay, st.wMonth, st.wYear, st.wHour, st.wMinute);
    r.done = true;
    int on = 0, av = 0; for (auto& t : Tweaks()) if (t.available && t.cat != CAT_APPS) { av++; if (t.applied) on++; }
    Log(Fmt(L"🔍 Сканирование: включено твиков %d из %d, мусора %s, лишних приложений %d", on, av, FormatSize(r.junk).c_str(), (int)r.bloat.size()));
    std::lock_guard<std::mutex> lk(g_pendMx);
    g_pendScan = r; g_pendFn = fi; g_pendStartup = su; g_pendReady = true;
    g_scanStep = SCAN_N;
}
static void TakePending() {
    std::lock_guard<std::mutex> lk(g_pendMx);
    if (!g_pendReady) return;
    g_scan = g_pendScan; g_fn = g_pendFn; g_startup = g_pendStartup; g_pendReady = false;
}
static void AddFortniteTip() {
    if (!g_fn.iniFound) return;
    if (!g_fn.perfMode)
        Sys().tips.insert(Sys().tips.begin(), { 2, L"Fortnite работает на " + g_fn.mode + L" — режим производительности обычно даёт в 2–3 раза больше FPS. Откройте «Fortnite буст»." });
    else if ((g_fn.fpsCapped && !g_fn.lateGame) || g_fn.vsync)   // в профиле Late Game лимит стоит намеренно
        Sys().tips.insert(Sys().tips.begin(), { 1, L"В Fortnite включён лимит FPS или VSync — FPS упирается в него." });
}
static void StartScan() {
    if (g_busy) return;
    g_scanning = true; g_scanStep = 0; g_page = P_SCAN;
    StartTask(L"Сканирование…", [] { ScanWork(true); });
}

// ============================================================ Fortnite: системные твики
static const wchar_t* FN_TWEAKS[] = { L"perf.plan", L"perf.parking", L"perf.usb", L"perf.aspm", L"perf.throttle", L"games.mode", L"games.dvr",
                                      L"games.mmcss", L"games.prio", L"games.noreboot", L"gpu.windowed", L"input.accel", L"perf.edge" };
static std::vector<int> FortniteTweakIdx(int* on = nullptr, int* total = nullptr) {
    std::vector<int> r; int a = 0, t = 0;
    for (auto id : FN_TWEAKS)
        for (int i = 0; i < (int)Tweaks().size(); i++) {
            auto& tw = Tweaks()[i];
            if (tw.id != id || !tw.available || (tw.desktopOnly && Sys().laptop)) continue;
            t++; if (tw.applied) a++; else r.push_back(i);
        }
    if (on) *on = a; if (total) *total = t;
    return r;
}

static void DoRestartExplorer() {
    StartTask(L"Перезапуск проводника…", [] {
        RunHidden(L"taskkill.exe /f /im explorer.exe");
        Sleep(2500);
        if (!ProcessRunning(L"explorer.exe")) RunHidden(L"runas.exe /trustlevel:0x20000 explorer.exe", nullptr, 5000);
        Log(L"✔ Проводник перезапущен");
    });
}

// ============================================================ боковое меню
static float g_navSelY = -1;   // где был выбранный пункт в прошлом кадре — к нему «едет» подсветка
static bool g_sideCollapsed = false;   // 2.9: меню свёрнуто до значков (сохраняется в настройках)
static float g_sideT = 0;              // 0 — развёрнуто, 1 — свёрнуто; плавно между ними
static std::wstring g_tipText;         // подсказка с названием раздела у свёрнутого меню
static float g_tipY = 0;
static D2D1_COLOR_F Fade(D2D1_COLOR_F c, float a) { c.a *= a; return c; }
static const float NAV_H = 34, NAV_ST = 36;
static void NavItem(int page, const wchar_t* icon, const std::wstring& label, float y, const std::wstring& count = L"", bool selAlso = false) {
    R r = Rc(20, y, SIDEW - 40, NAV_H);
    uint64_t id = Id(L"nav", page);
    bool sel = g_page == page || selAlso;   // selAlso — открыта подстраница этого пункта
    if (sel) g_navSelY = y;
    if (Clickable(id, r)) { if (g_page != page) g_search.clear(); g_page = page; }
    float h = std::min(HoverAnim(id, r), 1.f);
    float s = Anim(id, sel ? 1.f : 0.f, 16.f);
    if (h * (1 - s) > 0.01f) Fill(r, C(0xFFFFFF, 0.045f * h * (1 - s)), 10);
    // у выбранного раздела — цветной значок на подсвеченной строке; в свёрнутом меню значок по центру
    float tx = 28 + ((SIDEW - 26) / 2 - 28) * g_sideT;
    R tile = Rc(tx, y + 4, 26, 26);
    Text(icon, tile, 15.5f, Mix(Mix(C(MUTED), C(TEXT), h), C(ACC1), s), 400, AL_CENTER, true, false, F_ICON);
    float la = 1 - g_sideT;   // подписи плавно исчезают при сворачивании
    float lw = SIDEW - 66 - tile.right;
    if (la > 0.03f && lw > 24) {
        Text(label, Rc(tile.right + 10, y, lw, NAV_H), 13.5f, Fade(Mix(C(0xB4B9C8), C(TEXT), std::max(s, h)), la), sel ? 600 : 500, AL_LEFT, true);
        if (count == L"●") Circle(SIDEW - 36, y + NAV_H / 2, 3.5f, Fade(C(YELLOW), la));
        else if (!count.empty()) Text(count, Rc(SIDEW - 76, y, 46, NAV_H), 11.5f, Fade(C(s > 0.5f ? MUTED : DIM), la), 600, AL_RIGHT, true);
    }
    if (g_sideT > 0.5f && count == L"●") Circle(tile.right - 1, tile.top + 1, 3.5f, C(YELLOW));   // есть выбранные твики
    if (g_sideT > 0.6f && h > 0.3f) { g_tipText = label; g_tipY = in.my; }
}
static void SectionLabel(const wchar_t* s, float y) {
    if (g_sideT < 0.97f) Text(s, Rc(32, y, 200, 24), 12, C(DIM, 1 - g_sideT), 600, AL_LEFT, true);
    if (g_sideT > 0.03f) Fill(Rc(SIDEW / 2 - 12, y + 11, 24, 1.5f), C(DIM, 0.6f * g_sideT));   // в свёрнутом меню — черта
}
// подсказка с названием раздела рядом со свёрнутым меню (рисуется поверх страницы)
static void DrawSideTip() {
    if (g_tipText.empty()) return;
    float tw = TextW(g_tipText, 12.5f, 600) + 24;
    R r = Rc(SIDEW + 6, g_tipY - 15, tw, 30);
    Fill(r, C(0x0B0D12, 0.96f), 8); Stroke(r, C(BORDER), 8);
    Text(g_tipText, r, 12.5f, C(TEXT), 600, AL_CENTER, true);
}

// ============================================================ Новый год: с 1 декабря по 14 января (Старый Новый год)
// Тема и снег включаются сами; выключенные в «Оформлении» не возвращаются до следующего декабря.
static bool g_nyOn = true, g_snowOn = true, g_nyHello = false;
static int g_nyForce = -1;          // скриншоты: 1 — сезон, 0 — не сезон
static bool g_festTimer = false;    // таймер кадров для снега и гирлянды
static bool NewYearSeason() {
    if (g_nyForce >= 0) return g_nyForce == 1;
    SYSTEMTIME st; GetLocalTime(&st);
    return st.wMonth == 12 || (st.wMonth == 1 && st.wDay <= 14);
}
static int SeasonYear() { SYSTEMTIME st; GetLocalTime(&st); return st.wMonth == 12 ? st.wYear : st.wYear - 1; }   // зима 2026/27 → 2026
static bool NewYearThemeActive() { return g_nyOn && NewYearSeason(); }
static bool SnowActive() { return g_snowOn && NewYearSeason(); }
// двигаем снег только в активном окне: свёрнутое или фоновое (например, за игрой) не тратит ресурсы
static bool g_snowTest = false;   // --snowtest: снег идёт и без фокуса (замер нагрузки)
static int g_startPage = -1;      // --page home|monitor: открыть сразу эту страницу (замер нагрузки)
static bool FestiveMoving() { return g_hwnd && !IsIconic(g_hwnd) && (GetForegroundWindow() == g_hwnd || g_snowTest); }
// сколько секунд сдвинуть снег в этом кадре: свои часы, кадры снега идут без BeginFrame; 0 — окно неактивно
static float FestiveStep() {
    static LARGE_INTEGER last{}, freq{};
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    float s = last.QuadPart ? (float)(now.QuadPart - last.QuadPart) / (float)freq.QuadPart : 0.f;
    last = now;
    return FestiveMoving() ? std::min(s, 0.05f) : 0.f;
}
// в окне снег рисуется поверх кэша кадра (Render), в скриншотах — прямо в DrawApp
static bool g_festCompose = false;
static void DrawFestive(bool garland) {
    float st = FestiveStep();
    if (garland && NewYearThemeActive()) DrawGarland(12, W - 150, 0, st);
    if (SnowActive()) DrawSnow(W, H, st);
}
static void UpdateFestiveTimer() {
    bool snow = SnowActive(), any = snow || NewYearThemeActive();
    bool want = any && FestiveMoving();
    static UINT period = 0;
    UINT p = snow ? 16 : 66;   // снег — ~60 кадров/с, одна гирлянда мерцает медленно — 15
    if (want && (!g_festTimer || p != period)) { SetTimer(g_hwnd, 2, p, nullptr); period = p; g_festTimer = true; }
    else if (!want && g_festTimer) { KillTimer(g_hwnd, 2); g_festTimer = false; }
}

static void SaveSettings();
extern std::atomic<int> g_fpsPhase;
static void DrawSidebar() {
    g_tipText.clear();
    // 3.2: меню — отдельная панель с отступом от краёв окна
    R panel = Rc(10, 10, SIDEW - 20, H - 20);
    Fill(panel, C(CARD), 18); Stroke(panel, C(BORDER, 0.55f), 18);
    float la = 1 - g_sideT;
    float lx = 26 + ((SIDE_MINI - 42) / 2 - 26) * g_sideT;   // в свёрнутом меню логотип по центру полосы
    FillBrand(Rc(lx, 22, 42, 42), 12);
    Text(L"\xE945", Rc(lx, 22, 42, 42), 20, C(0xFFFFFF), 400, AL_CENTER, true, false, F_ICON);
    if (NewYearThemeActive()) SnowCap(Rc(lx, 22, 42, 42));
    if (la > 0.03f) {
        Text(L"FullOptimizer", Rc(lx + 54, 22, 170, 24), 17, C(TEXT, la), 700, AL_LEFT, true);
        // версия и автор — клик открывает GitHub создателя
        R lr = Rc(lx + 54, 44, 150, 20);
        uint64_t lid = Id(L"authorlink");
        bool lc = g_sideT < 0.5f && Clickable(lid, lr);
        float lh = std::min(HoverAnim(lid, lr), 1.f);
        Text(L"v" APP_VERSION L" · by " APP_AUTHOR, lr, 11, Fade(Mix(C(DIM), C(BLUE), lh), la), 500, AL_LEFT, true);
        if (lc) OpenTarget(APP_GITHUB);
    }

    float y = 86;
    const float st = NAV_ST;
    float selH = g_sel.empty() ? 0.f : (g_sideT > 0.5f ? 66.f : 108.f);   // место под панель «Применить»
    BeginScroll(Id(L"sidescroll"), Rc(12, 82, SIDEW - 26, H - 82 - 72 - selH));   // при низком окне меню прокручивается
    if (g_navSelY >= 0) {   // подсветка выбранного пункта плавно переезжает
        float py = Anim(Id(L"navpill"), g_navSelY, 15.f);
        Fill(Rc(20, py, SIDEW - 40, NAV_H), Mix(C(CARD2), C(ACC1), 0.16f), 10);
    }
    NavItem(P_HOME, L"\xE80F", L"Главная", y); y += st;
    NavItem(P_MONITOR, L"\xE9D2", L"Монитор", y); y += st;
    NavItem(P_SCAN, L"\xE721", L"Сканирование", y, g_scanning ? L"…" : L""); y += st;
    NavItem(P_PROBLEMS, L"\xE7BA", L"Возможные проблемы", y, !g_problemsChecked ? L"…" : g_problems.empty() ? L"" : std::to_wstring(g_problems.size())); y += st;
    // Fortnite и Valorant — подстраницы «Игрового буста»
    NavItem(P_GAMES, L"\xE7FC", L"Игровой буст", y, std::to_wstring(g_games.size()), g_page == P_FORTNITE || g_page == P_VALORANT); y += st;
    NavItem(P_FPS, L"\xE9D9", L"Замер FPS", y, g_fpsPhase ? L"…" : L""); y += st + 4;
    SectionLabel(L"Твики", y); y += 24;
    // «Супер-картошка» — первой в списке, дальше разделы как раньше
    static const int ORDER[] = { CAT_POTATO, CAT_PERF, CAT_GAMES, CAT_GPU, CAT_NET, CAT_INPUT, CAT_MEM, CAT_UI, CAT_PRIVACY, CAT_SERVICES, CAT_APPS, CAT_EXPERT };
    for (int c : ORDER) {
        if (g_mode == 1 && c == CAT_EXPERT) continue;   // новичку экспериментальные не показываем
        int tot = 0, ap = 0;
        for (auto& t : Tweaks()) if (InCat(t, c) && t.available) { tot++; if (t.applied) ap++; }
        std::wstring cnt = SelInCat(c) ? L"●" : Fmt(L"%d/%d", ap, tot);   // ● — в разделе есть выбранные, но не применённые твики
        if (c == CAT_NET) NavItem(P_NET, CategoryIcon(c), L"Интернет", y, cnt);
        else NavItem(P_CAT0 + c, CategoryIcon(c), CategoryName(c), y, cnt);
        y += st;
    }
    y += 4; SectionLabel(L"Система", y); y += 24;
    NavItem(P_CLEAN, L"\xE74D", L"Очистка", y); y += st;
    NavItem(P_STARTUP, L"\xE7E8", L"Автозагрузка", y, std::to_wstring(g_startup.size())); y += st;
    {
        int upd = 0; for (auto& p : Packages()) if (p.upgrade) upd++;
        NavItem(P_INSTALL, L"\xE896", L"Магазин программ", y, g_winget < 0 ? L"…" : upd ? Fmt(L"%d", upd) : L""); y += st;
    }
    NavItem(P_UNINST, L"\xE738", L"Удаление программ", y); y += st;
    NavItem(P_TOOLS, L"\xE90F", L"Инструменты", y); y += st;
    NavItem(P_DIAG, L"\xE9D9", L"Диагностика", y); y += st;
    NavItem(P_THEME, L"\xE790", L"Оформление", y); y += st;
    NavItem(P_LOG, L"\xE8A5", L"Журнал", y); y += st;
    NavItem(P_INFO, L"\xE946", L"Важно знать", y);
    EndScroll(y + NAV_H);
    if (!g_sel.empty()) {   // выбранные твики ждут применения
        int on = 0, off = 0; for (auto& s : g_sel) (s.second ? on : off)++;
        float a = AnimFrom(Id(L"selpanel"), 0.f, 1.f, 14.f);
        if (g_sideT > 0.5f) {   // свёрнутое меню: квадратная кнопка с числом
            R pr = Rc((SIDEW - 52) / 2, H - 60 - 10 - 52 + (1 - a) * 20, 52, 52);
            uint64_t id = Id(L"selmini");
            bool c = !g_busy && Clickable(id, pr);
            float hv = std::min(HoverAnim(id, pr), 1.f);
            FillAccent(pr, 14);
            if (hv > 0.01f) Fill(pr, C(0xFFFFFF, 0.1f * hv), 14);
            Text(L"\xE73E", Rc(pr.left, pr.top + 6, 52, 20), 13, OnAccent(), 400, AL_CENTER, true, false, F_ICON);
            Text(std::to_wstring(g_sel.size()), Rc(pr.left, pr.top + 24, 52, 22), 14, OnAccent(), 700, AL_CENTER, true);
            if (hv > 0.3f) { g_tipText = Fmt(L"Применить выбранные твики: %d", (int)g_sel.size()); g_tipY = in.my; }
            if (c) Confirm(L"Применить выбранные твики?", off ? Fmt(L"Включить: %d, выключить: %d.", on, off) : Fmt(L"Будет включено твиков: %d.", on), L"Применить", [] { ApplySelection(); });
        } else {
            R pr = Rc(20, H - 60 - 10 - 96 + (1 - a) * 20, SIDEW - 40, 96);
            Fill(pr, Mix(C(CARD), C(ACC1), 0.14f), 12); Stroke(pr, Mix(C(BORDER), C(ACC1), 0.7f), 12);
            Text(Fmt(L"Выбрано твиков: %d", (int)g_sel.size()), Rc(pr.left + 14, pr.top + 10, SIDEW - 56, 22), 13.5f, C(TEXT), 700, AL_LEFT, true);
            Text(off ? Fmt(L"включить %d · выключить %d", on, off) : Fmt(L"будет включено: %d", on), Rc(pr.left + 14, pr.top + 31, SIDEW - 56, 18), 11.5f, C(MUTED), 500, AL_LEFT, true);
            float bw = SIDEW - 40 - 28 - 46;
            if (Button(Id(L"selapply"), Rc(pr.left + 14, pr.top + 54, bw, 32), L"Применить", BTN_PRIMARY, !g_busy, L"\xE73E", 13)) ApplySelection();
            if (Button(Id(L"selclear"), Rc(pr.right - 14 - 40, pr.top + 54, 40, 32), L"", BTN_GHOST, !g_busy, L"\xE711", 12)) { g_sel.clear(); ShowToast(L"Выбор снят", 1); }
        }
    }
    // низ: режим (новичок/профи) и кнопка «свернуть меню»
    R tg = g_sideT > 0.5f ? Rc((SIDEW - 38) / 2, H - 60, 38, 38) : Rc(SIDEW - 20 - 38, H - 60, 38, 38);
    if (la > 0.4f) {
        R mr = Rc(20, H - 60, SIDEW - 40 - 46, 38);
        uint64_t mid = Id(L"modesw");
        bool mc = Clickable(mid, mr);
        float mh = std::min(HoverAnim(mid, mr), 1.f);
        float ma = (la - 0.4f) / 0.6f;
        Fill(mr, Fade(Mix(C(CARD2, 0.6f), C(CARD2), mh), ma), 10); Stroke(mr, C(BORDER, ma), 10);
        Text(g_mode == 1 ? L"\xE7BE" : L"\xE943", Rc(mr.left + 12, mr.top, 20, 38), 14, C(BLUE, ma), 400, AL_LEFT, true, false, F_ICON);
        Text(g_mode == 1 ? L"Новичок" : L"Профи", Rc(mr.left + 38, mr.top, 100, 38), 12.5f, C(TEXT, ma), 600, AL_LEFT, true);
        Text(L"сменить", Rc(mr.right - 80, mr.top, 68, 38), 12, Fade(Mix(C(MUTED), C(BLUE), mh), ma), 600, AL_RIGHT, true);
        if (mc) g_ob = OB_CHOOSE;
    }
    {
        uint64_t id = Id(L"sidetoggle");
        bool c = Clickable(id, tg);
        float hv = std::min(HoverAnim(id, tg), 1.f);
        Fill(tg, Mix(C(CARD2, 0.6f), C(CARD2), hv), 10); Stroke(tg, C(BORDER), 10);
        Text(g_sideCollapsed ? L"\xE76C" : L"\xE76B", tg, 12, Mix(C(MUTED), C(TEXT), hv), 400, AL_CENTER, true, false, F_ICON);
        if (hv > 0.3f && g_sideT > 0.5f) { g_tipText = L"Развернуть меню"; g_tipY = in.my; }
        if (c) { g_sideCollapsed = !g_sideCollapsed; SaveSettings(); }
    }
}

// ============================================================ верхняя панель
static void WindowButtons();
// 2.9: быстрый поиск по всей программе (Ctrl+K) — разделы, твики, инструменты, программы магазина
static bool g_palOpen = false;
static std::wstring g_palQ;
static int g_palSel = 0, g_palShown = 0;
static void OpenPalette() { g_palOpen = true; g_palQ.clear(); g_palSel = 0; g_palShown++; }
static const float SEARCH_W = 300;
static void DrawTopBar() {
    float y = 14;
    {   // строка поиска — открывает быстрый поиск
        R sr = Rc(X0, 12, SEARCH_W, 32);
        uint64_t sid = Id(L"palopen");
        bool sc = Clickable(sid, sr);
        float sh = std::min(HoverAnim(sid, sr), 1.f);
        Fill(sr, Mix(C(CARD), C(CARD2), sh), 10);
        Stroke(sr, Mix(C(BORDER), C(ACC1), 0.35f * sh), 10);
        Text(L"\xE721", Rc(sr.left + 12, sr.top, 16, 30), 12, C(MUTED), 400, AL_LEFT, true, false, F_ICON);
        Text(L"Поиск по программе", Rc(sr.left + 36, sr.top, SEARCH_W - 100, 30), 12.5f, C(DIM), 400, AL_LEFT, true);
        R kb = Rc(sr.right - 56, sr.top + 6, 46, 18);
        Fill(kb, C(0xFFFFFF, 0.06f), 5);
        Text(L"Ctrl+K", kb, 10.5f, C(MUTED), 600, AL_CENTER, true);
        if (sc) OpenPalette();
    }
    float sx = X0 + SEARCH_W + 20, avail = W - 150 - sx;
    if (g_needReboot) avail -= ButtonW(L"Нужна перезагрузка", L"\xE777", 12) + 12;
    if (g_busy) {
        Spinner(sx + 7, TOPH / 2, 6);
        std::wstring bt = BusyText();
        bool prog = g_progTot > 0 && avail > 300;
        float tw = std::max(60.f, avail - 22 - (prog ? 132 : 0));
        Text(bt, Rc(sx + 22, 0, tw, TOPH), 12.5f, C(0xE0E3EC), 500, AL_LEFT, true);
        if (prog) Progress(Rc(sx + 22 + tw + 12, TOPH / 2 - 2, 110, 4), (float)g_progCur / g_progTot);
    } else {
        Circle(sx + 5, TOPH / 2, 4, C(GREEN));
        std::wstring last = LastLog();
        Text(last.empty() ? L"Готов к работе" : last, Rc(sx + 18, 0, std::max(60.f, avail - 18), TOPH), 12, C(MUTED), 400, AL_LEFT, true);
    }
    if (g_needReboot) {
        float bw = ButtonW(L"Нужна перезагрузка", L"\xE777", 12);
        R br = Rc(W - 150 - bw, y - 2, bw, 30);
        uint64_t id = Id(L"reboot");
        bool c = Clickable(id, br);
        float h = std::min(HoverAnim(id, br), 1.f);
        Fill(br, Mix(C(0x2E2614), C(0x3C311A), h), 9); Stroke(br, C(0x5A4720), 9);
        Text(L"\xE777", Rc(br.left + 12, br.top, 16, 30), 12, C(YELLOW), 400, AL_LEFT, true, false, F_ICON);
        Text(L"Нужна перезагрузка", Rc(br.left + 32, br.top, bw, 30), 12, C(YELLOW), 600, AL_LEFT, true);
        if (c) Confirm(L"Перезагрузить компьютер?", L"Часть твиков вступит в силу только после перезагрузки. Сохраните открытые документы — компьютер перезагрузится через 5 секунд.",
                       L"Перезагрузить", [] { RunHidden(L"shutdown.exe /r /t 5"); });
    }
    WindowButtons();
}
static void WindowButtons() {
    R mn = Rc(W - 136, 10, 40, 32), mx = Rc(W - 92, 10, 40, 32), cl = Rc(W - 48, 10, 40, 32);
    uint64_t idm = Id(L"wmin"), idx = Id(L"wmax"), idc = Id(L"wclose");
    bool cm = Clickable(idm, mn), cx = Clickable(idx, mx), cc = Clickable(idc, cl);
    float hm = std::min(HoverAnim(idm, mn), 1.f), hx = std::min(HoverAnim(idx, mx), 1.f), hc = std::min(HoverAnim(idc, cl), 1.f);
    if (hm > 0.01f) Fill(mn, C(CARD2, hm), 8);
    if (hx > 0.01f) Fill(mx, C(CARD2, hx), 8);
    if (hc > 0.01f) Fill(cl, C(0xC42B4B, hc), 8);
    bool zoomed = g_hwnd && IsZoomed(g_hwnd);
    Text(L"\xE921", mn, 10, Mix(C(MUTED), C(TEXT), hm), 400, AL_CENTER, true, false, F_ICON);
    Text(zoomed ? L"\xE923" : L"\xE922", mx, 10, Mix(C(MUTED), C(TEXT), hx), 400, AL_CENTER, true, false, F_ICON);
    Text(L"\xE8BB", cl, 10, Mix(C(MUTED), C(0xFFFFFF), hc), 400, AL_CENTER, true, false, F_ICON);
    if (cm && g_hwnd) MinimizeLater(g_hwnd);
    if (cx && g_hwnd) ToggleMaximize(g_hwnd);
    if (cc && g_hwnd) PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
}

// ============================================================ главная
static void KV(float x, float y, float w, const std::wstring& k, const std::wstring& v) {
    Text(k, Rc(x, y, 130, 26), 12.5f, C(MUTED), 400, AL_LEFT, true);
    Text(v, Rc(x + 130, y, w - 130, 26), 12.5f, C(TEXT), 600, AL_RIGHT, true);
}

// ---- 2.9: индекс здоровья ПК — одна цифра вместо «% твиков»: учитывает твики, проблемы, мусор, автозагрузку и место на диске
struct HealthPart { std::wstring label, value; bool bad; int page; };   // page — что открыть по щелчку, −1 — ничего
static int HealthScore(std::vector<HealthPart>& parts) {
    auto& s = Sys();
    int ap = 0, tot = RecTotal(ap);
    float opt = tot ? (float)ap / tot : 1.f;
    float score = 100 - (1 - opt) * 35;
    parts.push_back({ L"Рекомендуемые твики", Fmt(L"%d%%", (int)(opt * 100 + 0.5f)), opt < 0.8f, P_SCAN });
    int np = g_problemsChecked ? (int)g_problems.size() : 0;
    score -= (float)std::min(24, np * 6);
    parts.push_back({ L"Проблемы", np ? std::to_wstring(np) : std::wstring(g_problemsChecked ? L"нет" : L"проверяю…"), np > 0, P_PROBLEMS });
    if (g_scan.done) {
        double gb = g_scan.junk / 1073741824.0;
        score -= gb > 5 ? 10.f : gb > 1 ? 5.f : gb > 0.3 ? 2.f : 0.f;
        parts.push_back({ L"Мусор", FormatSize(g_scan.junk), gb > 1, P_CLEAN });
    }
    int st = 0; for (auto& it : g_startup) if (it.enabled) st++;
    score -= st > 12 ? 8.f : st > 8 ? 4.f : 0.f;
    parts.push_back({ L"Автозагрузка", std::to_wstring(st), st > 8, P_STARTUP });
    if (s.diskTotal) {
        double fr = (double)s.diskFree / s.diskTotal;
        score -= fr < 0.1 ? 10.f : fr < 0.2 ? 4.f : 0.f;
        parts.push_back({ L"Свободно на C:", Fmt(L"%d%%", (int)(fr * 100 + 0.5)), fr < 0.15, -1 });
    }
    if (s.ramLoad > 88) score -= 4;
    return std::max(5, std::min(100, (int)(score + 0.5f)));
}
static const wchar_t* HealthLabel(int sc) { return sc >= 85 ? L"отлично" : sc >= 65 ? L"хорошо" : sc >= 45 ? L"можно лучше" : L"требует внимания"; }

static void HomeQuickAction(int k);   // реализация после RunTool
static void ShowStore(int filter);    // магазин с фильтром (-4 — обновления); реализация рядом с магазином
static bool QuickTile(uint64_t id, R r, const wchar_t* icon, const std::wstring& title, const std::wstring& sub, uint32_t tint, bool enabled = true) {
    bool c = enabled && Clickable(id, r);
    float hv = enabled ? std::min(HoverAnim(id, r), 1.f) : 0.f;
    float w = r.right - r.left, h = r.bottom - r.top;
    R rr = r;
    Card(rr, hv);
    R ic = Rc(rr.left + 14, rr.top + (h - 38) / 2, 38, 38);
    Fill(ic, C(tint, 0.13f), 10);
    Text(icon, ic, 17, C(tint, enabled ? 1.f : 0.5f), 400, AL_CENTER, true, false, F_ICON);
    Text(title, Rc(ic.right + 14, rr.top + h / 2 - 21, w - 110, 22), 14, C(TEXT, enabled ? 1.f : 0.5f), 600, AL_LEFT, true);
    Text(sub, Rc(ic.right + 14, rr.top + h / 2 + 1, w - 110, 20), 12, C(MUTED), 400, AL_LEFT, true);
    Text(L"\xE76C", Rc(rr.right - 34, rr.top, 20, h), 11, C(DIM, 0.5f + 0.5f * hv), 400, AL_CENTER, true, false, F_ICON);
    return c;
}
static std::wstring RateStr(double bps) { return FormatSize((uint64_t)bps) + L"/с"; }
// отпечаток данных графика: новый замер, другой цвет (тема) или масштаб — перерисовать картинку
static uint64_t GraphStamp(uint32_t col, float maxV) { return ((uint64_t)MonitorVersion() << 32) ^ ((uint64_t)col << 4) ^ (uint64_t)(uint32_t)maxV; }
static void LiveTile(R r, const wchar_t* label, const std::wstring& value, const std::wstring& sub, const std::vector<float>& v, float maxV, uint32_t col,
                     const std::vector<float>* v2 = nullptr, uint32_t col2 = 0) {
    Card(r);
    float w = r.right - r.left;
    Text(label, Rc(r.left + 16, r.top + 11, w - 32, 18), 12, C(MUTED), 500, AL_LEFT, true);
    Text(value, Rc(r.left + 16, r.top + 30, w - 32, 26), 19, C(TEXT), 700, AL_LEFT, true);
    if (!sub.empty()) Text(sub, Rc(r.left + 16, r.top + 12, w - 32, 16), 11, C(MUTED), 500, AL_RIGHT, true);
    R g = Rc(r.left + 14, r.top + 62, w - 28, r.bottom - r.top - 62 - 12);
    if (v.size() < 2) { Text(L"собираю данные…", g, 11.5f, C(DIM), 400, AL_CENTER, true); return; }
    AreaGraphCached(Id(L"livegraph", (int)label[0] * 31 + (int)label[1]), GraphStamp(col, maxV), g, v, maxV, C(col), 60, v2, C(col2));
}
struct MonSeries { std::vector<float> cpu, ram, gpu, disk, down, up; bool hasGpu = false, hasDisk = false; float netMax = 65536; MonSample last; };
static MonSeries MonitorSeries() {
    MonSeries m;
    auto h = MonitorHistory();
    for (auto& s : h) {
        m.cpu.push_back(s.cpu); m.ram.push_back(s.ram);
        m.gpu.push_back(std::max(0.f, s.gpu)); m.disk.push_back(std::max(0.f, s.disk));
        m.down.push_back((float)s.down); m.up.push_back((float)s.up);
        if (s.gpu >= 0) m.hasGpu = true;
        if (s.disk >= 0) m.hasDisk = true;
        m.netMax = std::max(m.netMax, (float)std::max(s.down, s.up) * 1.15f);
    }
    if (!h.empty()) m.last = h.back();
    return m;
}
// данные монитора меняются раз в секунду — пересобираем ряды только тогда, а не в каждом кадре
static const MonSeries& MonSeriesNow() {
    static int ver = -1;
    static MonSeries m;
    int v = MonitorVersion();
    if (v != ver) { ver = v; m = MonitorSeries(); }
    return m;
}

static void PageHome() {
    float y = PageHeader(L"Главная", L"Состояние компьютера, быстрые действия и нагрузка в реальном времени");
    MonitorKeepAlive(false);
    BeginScroll(Id(L"scroll", P_HOME), Rc(X0 - 4, y, CW + 12, Y1 - y));
    auto& s = Sys();
    int recAp = 0, recTot = RecTotal(recAp);

    // --- hero: индекс здоровья
    const float HH = 214;
    R hero = Rc(X0, y, CW, HH);
    Card(hero);
    std::vector<HealthPart> parts;
    int score = HealthScore(parts);
    float fa = Anim(Id(L"herofrac"), score / 100.f, 6.f);
    Ring(X0 + 78, y + 72, 46, 9, fa);
    Text(Fmt(L"%d", (int)(fa * 100 + 0.5f)), Rc(X0 + 28, y + 48, 100, 34), 30, C(TEXT), 700, AL_CENTER, true);
    Text(L"из 100", Rc(X0 + 28, y + 80, 100, 16), 11, C(MUTED), 500, AL_CENTER, true);
    float tx = X0 + 150, tw = CW - 150 - 248;
    Text(std::wstring(L"Здоровье ПК: ") + HealthLabel(score), Rc(tx, y + 30, tw, 32), 22, C(TEXT), 600, AL_LEFT, true);
    Text(Fmt(L"«Оптимизировать» создаст точку восстановления, применит %d рекомендуемых твиков и очистит мусор. Всё откатывается одной кнопкой.", recTot),
         Rc(tx, y + 66, tw, 42), 13, C(MUTED), 400, AL_LEFT, false, true);
    LineH(X0 + 20, X1 - 20, y + 144, C(BORDER));
    {   // из чего складывается оценка: щелчок открывает нужный раздел
        float pw = (CW - 24) / (float)std::max<size_t>(1, parts.size()), px = X0 + 12, py = y + 150;
        for (size_t k = 0; k < parts.size(); k++, px += pw) {
            auto& p = parts[k];
            R cr = Rc(px, py, pw, 56);
            uint64_t id = Id(L"hpart", (int)k);
            float hv = 0;
            if (p.page >= 0) {
                if (Clickable(id, cr)) g_page = p.page;
                hv = std::min(HoverAnim(id, cr), 1.f);
                if (hv > 0.01f) Fill(cr, C(CARD2, hv), 10);
            }
            Text(p.label, Rc(px + 12, py + 7, pw - 20, 18), 12, C(MUTED), 400, AL_LEFT, true);
            Text(p.value, Rc(px + 12, py + 26, pw - 20, 24), 17, C(p.bad ? YELLOW : TEXT), 600, AL_LEFT, true);
        }
    }
    if (Button(Id(L"optimize"), Rc(X1 - 220, y + 26, 200, 46), L"Оптимизировать", BTN_PRIMARY, !g_busy, L"\xE945", 15)) {
        int left = recTot - recAp;
        Confirm(L"Полная оптимизация",
                Fmt(L"Будет создана точка восстановления, применено %d рекомендуемых твиков и очищен мусор (отмеченное во вкладке «Очистка»).\n\nВсе изменения можно откатить кнопкой «Откатить всё».", left),
                L"Оптимизировать", DoFullOptimize);
    }
    if (Button(Id(L"revertall"), Rc(X1 - 220, y + 82, 200, 36), L"Откатить всё", BTN_SECONDARY, !g_busy, L"\xE7A7")) {
        Confirm(L"Откатить все изменения?", L"Все твики, применённые этой программой, вернутся к исходным значениям из backup.dat.", L"Откатить", [] {
            StartTask(L"Откат всех изменений…", [] { int n = RevertAllTweaks(); Log(Fmt(L"✔ Откат завершён: возвращено твиков — %d", n)); g_needReboot = true; });
        }, true);
    }
    y += HH + 18;

    // --- быстрые действия
    Text(L"Быстрые действия", Rc(X0, y, 300, 20), 13, C(MUTED), 600, AL_LEFT, true);
    y += 26;
    {
        float qw = (CW - 24) / 3, qh = 66;
        int upd = 0; for (auto& p : Packages()) if (p.upgrade) upd++;
        int np = (int)g_problems.size();
        if (QuickTile(Id(L"q", 0), Rc(X0, y, qw, qh), L"\xE74D", L"Очистить мусор",
                      g_scan.done ? L"Найдено " + FormatSize(g_scan.junk) : std::wstring(L"Временные файлы и кэш"), ACC1)) g_page = P_CLEAN;
        if (QuickTile(Id(L"q", 1), Rc(X0 + qw + 12, y, qw, qh), L"\xE7FC", L"Подготовить к игре", L"Фон, ОЗУ и DNS — в один клик", ACC1, !g_busy)) HomeQuickAction(0);
        if (QuickTile(Id(L"q", 2), Rc(X0 + 2 * (qw + 12), y, qw, qh), L"\xE964", L"Очистить ОЗУ",
                      Fmt(L"Занято %d%% · ", (int)s.ramLoad) + FormatSize(s.ramUsed), ACC1, !g_busy)) HomeQuickAction(1);
        y += qh + 12;
        if (QuickTile(Id(L"q", 3), Rc(X0, y, qw, qh), L"\xE7BA", L"Возможные проблемы",
                      !g_problemsChecked ? std::wstring(L"Проверяю…") : np ? Fmt(L"Найдено: %d — исправить", np) : std::wstring(L"Ничего не найдено"), np ? YELLOW : ACC1)) g_page = P_PROBLEMS;
        if (QuickTile(Id(L"q", 4), Rc(X0 + qw + 12, y, qw, qh), L"\xE896", L"Обновить программы",
                      g_winget < 0 ? std::wstring(L"Проверяю…") : upd ? Fmt(L"Доступно обновлений: %d", upd) : std::wstring(L"Всё обновлено"), ACC1))
            ShowStore(upd ? -4 : -1);
        if (QuickTile(Id(L"q", 5), Rc(X0 + 2 * (qw + 12), y, qw, qh), L"\xE9D2", L"Монитор", L"Что сейчас грузит компьютер", ACC1)) g_page = P_MONITOR;
        y += qh + 22;
    }

    // --- нагрузка в реальном времени
    const MonSeries& m = MonSeriesNow();
    Text(L"Нагрузка сейчас", Rc(X0, y, 300, 20), 13, C(MUTED), 600, AL_LEFT, true);
    if (Button(Id(L"homemon"), Rc(X1 - 150, y - 8, 150, 30), L"Подробнее", BTN_GHOST, true, L"\xE9D2", 12)) g_page = P_MONITOR;
    y += 26;
    {
        const int N = 5;
        float lw = (CW - 12 * (N - 1)) / N, lh = 132;
        float x = X0;
        LiveTile(Rc(x, y, lw, lh), L"Процессор", Fmt(L"%d%%", (int)(m.last.cpu + 0.5f)), L"", m.cpu, 100, ACC1); x += lw + 12;
        LiveTile(Rc(x, y, lw, lh), L"Память", Fmt(L"%d%%", (int)(m.last.ram + 0.5f)), FormatSize(s.ramUsed), m.ram, 100, ACC1); x += lw + 12;
        LiveTile(Rc(x, y, lw, lh), L"Видеокарта", m.hasGpu ? Fmt(L"%d%%", (int)(m.last.gpu + 0.5f)) : std::wstring(L"—"), L"", m.gpu, 100, ACC1); x += lw + 12;
        LiveTile(Rc(x, y, lw, lh), L"Диск", m.hasDisk ? Fmt(L"%d%%", (int)(m.last.disk + 0.5f)) : std::wstring(L"—"), L"активность", m.disk, 100, ACC1); x += lw + 12;
        LiveTile(Rc(x, y, lw, lh), L"Сеть", L"↓ " + RateStr(m.last.down), L"↑ " + RateStr(m.last.up), m.down, m.netMax, ACC1, &m.up, MUTED);
        y += lh + 22;
    }

    // --- компьютер + рекомендации
    float wl = CW * 0.46f, wr = CW - wl - 16;
    float tipsH = 52;
    for (auto& t : s.tips) tipsH += TextH(t.text, wr - 64, 13) + 16;
    float rowH = std::max(300.f, tipsH + 12);
    {
        R r = Rc(X0, y, wl, rowH); Card(r);
        Text(L"Компьютер", Rc(X0 + 20, y + 16, 200, 18), 13, C(MUTED), 600, AL_LEFT, true);
        float ky = y + 44, kw = wl - 40;
        std::wstring ram = FormatSize(s.ramTotal);
        if (!s.ramType.empty()) ram += L" " + s.ramType;
        if (s.ramSpeed) ram += Fmt(L" %d МТ/с", s.ramSpeed);
        if (s.ramModules) ram += Fmt(L" · модулей: %d", s.ramModules);
        KV(X0 + 20, ky, kw, L"Процессор", s.cpu); ky += 30;
        KV(X0 + 20, ky, kw, L"Видеокарта", s.gpu + (s.vram ? L" · " + FormatSize(s.vram) : L"")); ky += 30;
        KV(X0 + 20, ky, kw, L"Память", ram); ky += 30;
        KV(X0 + 20, ky, kw, L"Монитор", s.monitor); ky += 30;
        KV(X0 + 20, ky, kw, L"Windows", s.os + (s.build.empty() ? L"" : L" · " + s.build)); ky += 30;
        KV(X0 + 20, ky, kw, L"Время работы", UptimeStr()); ky += 30;
        KV(X0 + 20, ky, kw, L"Диск C:", L"свободно " + FormatSize(s.diskFree) + L" из " + FormatSize(s.diskTotal)); ky += 34;
        Progress(Rc(X0 + 20, ky, kw, 6), s.diskTotal ? 1.f - (float)s.diskFree / s.diskTotal : 0.f);
    }
    {
        float x = X0 + wl + 16; R r = Rc(x, y, wr, rowH); Card(r);
        Text(L"Рекомендации", Rc(x + 20, y + 16, 200, 18), 13, C(MUTED), 600, AL_LEFT, true);
        float ty = y + 46;
        for (auto& t : s.tips) {
            float th = TextH(t.text, wr - 64, 13);
            D2D1_COLOR_F col = t.level == 2 ? C(YELLOW) : t.level == 1 ? C(BLUE) : C(GREEN);
            Fill(Rc(x + 16, ty - 6, wr - 32, th + 12), C(0xFFFFFF, 0.025f), 8);
            Text(t.level == 0 ? L"\xE73E" : t.level == 2 ? L"\xE7BA" : L"\xE946", Rc(x + 24, ty, 18, 20), 13, col, 400, AL_LEFT, true, false, F_ICON);
            Text(t.text, Rc(x + 48, ty, wr - 64, th + 2), 13, C(0xD5D8E2), 400, AL_LEFT, false, true);
            ty += th + 16;
        }
    }
    y += rowH;
    EndScroll(y);
}

// ============================================================ строка твика (категории и «Интернет»)
// смесь двух цветов палитры — для меток, которые должны подходить к любой теме
static uint32_t MixU(uint32_t a, uint32_t b, float t) {
    auto ch = [&](int s) { float x = (float)((a >> s) & 255), z = (float)((b >> s) & 255); return (uint32_t)(x + (z - x) * t + 0.5f) << s; };
    return ch(16) | ch(8) | ch(0);
}
static uint32_t AccText() { return MixU(ACC1, 0xFFFFFF, 0.35f); }   // светлый оттенок темы — текст на тёмном
static uint32_t AccTint() { return MixU(CARD, ACC1, 0.22f); }       // приглушённая подложка в цвет темы
static float DrawTweakRow(int i, float y, float cw) {
    Tweak& t = Tweaks()[i];
    float descW = cw - 40 - 90;
    float dh = TextH(t.desc, descW, 12.5f);
    float h = 18 + 22 + 6 + dh + 18;
    R r = Rc(X0, y, cw, h);
    uint64_t id = Id(L"tw", i);
    bool enabled = t.available && !g_busy;
    bool click = enabled && Clickable(id, r);
    float hv = enabled ? std::min(HoverAnim(id, r), 1.f) : 0.f;
    bool pend = g_sel.count(i) > 0;
    Card(r, hv);
    if (pend) Stroke(r, Mix(C(BORDER), C(ACC1), 0.85f), 16);
    if (i == g_focusTweak) {   // найден быстрым поиском: прокрутить к нему и подсветить на пару секунд
        if (g_focusPending) { ScrollToContent(y); g_focusPending = false; }
        float age = (GetTickCount64() - g_focusAt) / 1000.f;
        if (age < 2.8f) {
            float k = age < 0.3f ? age / 0.3f : 1.f - (age - 0.3f) / 2.5f;
            Stroke(r, C(ACC1, std::max(0.f, k)), 16, 2.f);
            animating = true;
        } else g_focusTweak = -1;
    }
    float op = t.available ? 1.f : 0.45f;

    // бейджи справа от заголовка
    std::vector<std::pair<std::wstring, std::pair<uint32_t, uint32_t>>> badges;
    if (pend) badges.push_back({ g_sel[i] ? L"будет включено" : L"будет выключено", { OnAccent().r < 0.5f ? 0x0B0D12u : 0xFFFFFFu, ACC1 } });
    if (!t.available) badges.push_back({ L"недоступно", { MUTED, TRACK } });
    if (IsRecommended(t) && t.available) badges.push_back({ L"рекомендуется", { AccText(), AccTint() } });
    if (t.risk == RISK_MED) badges.push_back({ L"умеренно", { 0xFFC46B, 0x3A2E16 } });
    if (t.risk == RISK_HIGH) badges.push_back({ L"осторожно", { 0xFF8DA0, 0x3E1C26 } });
    if (t.reboot) badges.push_back({ L"перезагрузка", { 0x8FD9FF, 0x16303E } });
    if (t.desktopOnly && Sys().laptop) badges.push_back({ L"для ПК", { MUTED, TRACK } });
    if (g_page == P_CAT0 + CAT_POTATO && t.cat != CAT_POTATO) badges.push_back({ std::wstring(L"из «") + CategoryName(t.cat) + L"»", { MUTED, TRACK } });   // собран из другого раздела
    float bw = 0; for (auto& b : badges) bw += TextW(b.first, 11, 600) + 14 + 6;
    float titleW = std::min(TextW(t.title, 14.5f, 600) + 4, cw - 40 - 90 - bw);
    Text(t.title, Rc(X0 + 20, y + 16, titleW, 24), 14.5f, C(TEXT, op), 600, AL_LEFT, true);
    float bxx = X0 + 20 + titleW + 10;
    for (auto& b : badges) bxx += Badge(bxx, y + 18, b.first, C(b.second.first), C(b.second.second)) + 6;
    Text(t.desc, Rc(X0 + 20, y + 44, descW, dh + 2), 12.5f, C(MUTED, op), 400, AL_LEFT, false, true);

    R tr = Rc(X0 + cw - 20 - 48, y + h / 2 - 13, 48, 26);
    if (g_busy && g_selRunning.count(i)) Spinner(tr.left + 24, tr.top + 13, 9);
    else DrawToggle(id, tr, SelTarget(i), t.available, hv);
    if (click) SelSet(i, !SelTarget(i));
    return h + 8;
}

// ============================================================ категория твиков
// ---- «Супер-картошка»: насколько слабый этот ПК
struct PotatoInfo { bool weak = false; std::wstring why; };
static PotatoInfo PotatoAssess() {
    auto& s = Sys();
    PotatoInfo r;
    double gb = s.ramTotal / 1073741824.0;
    std::vector<std::wstring> w;
    if (s.ramTotal && gb <= 8.5) w.push_back(Fmt(L"%.0f ГБ ОЗУ", gb));
    if (s.threads && s.threads <= 4) w.push_back(Fmt(s.threads == 1 ? L"%d поток процессора" : L"%d потока процессора", s.threads));
    if (s.sysDiskHdd == 1) w.push_back(L"Windows на жёстком диске (HDD)");
    r.weak = !w.empty();
    for (size_t i = 0; i < w.size(); i++) r.why += (i ? L", " : L"") + w[i];
    return r;
}
static std::vector<int> CategoryTweaks(int cat) {
    std::vector<int> idx;
    auto& T = Tweaks();
    if (cat == CAT_POTATO) {   // порядок — по группам раздела
        for (auto& g : PotatoGroups()) for (auto& id : g.second) for (int i = 0; i < (int)T.size(); i++) if (T[i].id == id) idx.push_back(i);
        for (int i = 0; i < (int)T.size(); i++) if (T[i].cat == CAT_POTATO && std::find(idx.begin(), idx.end(), i) == idx.end()) idx.push_back(i);
    } else for (int i = 0; i < (int)T.size(); i++) if (T[i].cat == cat) idx.push_back(i);
    return idx;
}

static void PageCategory(int cat) {
    bool potato = cat == CAT_POTATO;
    float y = PageHeader(CategoryName(cat), CategoryDesc(cat));
    int tot = 0, ap = 0;
    std::vector<int> idx = CategoryTweaks(cat);
    for (int i : idx) { auto& t = Tweaks()[i]; if (t.available) { tot++; if (t.applied) ap++; } }

    // правая часть заголовка
    float bx = X1;
    float w1 = ButtonW(L"Откатить", L"\xE7A7");
    bx -= w1;
    if (Button(Id(L"catrev", cat), Rc(bx, Y0 + 8, w1, 38), L"Откатить", BTN_GHOST, !g_busy, L"\xE7A7")) {
        std::vector<int> l; for (int i : idx) if (BackupHas(L"T", Tweaks()[i].id) && !Tweaks()[i].manualRevert) l.push_back(i);
        if (l.empty()) Log(L"В этой категории нет изменений для отката");
        else Confirm(L"Откатить категорию «" + std::wstring(CategoryName(cat)) + L"»?", Fmt(L"Твиков с изменениями: %d. Они вернутся к значениям, которые были до программы.", (int)l.size()),
                     L"Откатить", [l] { for (int i : l) g_sel.erase(i); StartTask(L"Откат…", [l] { ApplyList(l, false); }); });
    }
    const wchar_t* pickLabel = potato ? L"Выбрать для картошки" : L"Выбрать рекомендуемые";
    float w2 = ButtonW(pickLabel, L"\xE73E");
    bx -= w2 + 8;
    if (Button(Id(L"catrec", cat), Rc(bx, Y0 + 8, w2, 38), pickLabel, BTN_PRIMARY, !g_busy, L"\xE73E")) {
        std::vector<int> l;
        for (int i : idx) { auto& t = Tweaks()[i]; if (potato ? PotatoAutoPick(t) : IsRecommended(t) && t.available) l.push_back(i); }
        SelectedToast(SelectMany(l));
    }
    int pend = SelInCat(cat);
    Text(pend ? Fmt(L"Включено %d из %d · выбрано %d", ap, tot, pend) : Fmt(L"Включено %d из %d", ap, tot), Rc(bx - 260, Y0 + 8, 248, 38), 12.5f, C(MUTED), 500, AL_RIGHT, true);

    BeginScroll(Id(L"scroll", P_CAT0 + cat), Rc(X0 - 4, y, CW + 12, Y1 - y));
    float cw = CW;
    {
        std::wstring note;
        bool warn = cat == CAT_EXPERT;
        if (potato) {
            auto pi = PotatoAssess();
            auto& s = Sys();
            warn = pi.weak;
            note = pi.weak
                ? L"Похоже на слабый ПК: " + pi.why + L". Этот раздел — для вас. Нажмите «Выбрать для картошки» (только безопасные твики), затем «Применить» слева внизу и перезагрузите компьютер. Твики с пометкой «осторожно» включайте по одному."
                : Fmt(L"Ваш ПК не слабый: %.0f ГБ ОЗУ, %d потоков процессора%s. Здесь собраны твики, которые сильнее всего ускоряют слабые ПК; на мощном они дадут мало, а часть упростит вид Windows.",
                      s.ramTotal / 1073741824.0, s.threads, s.sysDiskHdd == 0 ? L", Windows на SSD" : L"");
            if (s.laptop) note += L" На ноутбуке схема «Максимальная производительность» сама не выбирается — с ней он сильнее греется и быстрее садится.";
        } else if (cat == CAT_EXPERT)
            note = L"Эти твики — то, что продают в платных «твик-паках». Польза многих спорна, а часть снижает безопасность системы. Включайте по одному, перезагружайтесь и сравнивайте FPS замером. Не входят в «Полную оптимизацию».";
        else if (cat == CAT_APPS)
            note = L"Включённый переключатель = приложение удалено. Удаление выполняется для текущего пользователя; вернуть приложение можно из Microsoft Store (выключение переключателя откроет его). Не входит в «Полную оптимизацию».";
        else note = L"Отметьте нужные твики переключателями — они применятся только после кнопки «Применить» слева внизу. Выбор сохраняется при переходе между разделами.";
        float nh = TextH(note, cw - 76, 12.5f) + 28;
        R nr = Rc(X0, y, cw, nh);
        Fill(nr, C(warn ? 0x2A2314 : CARD2), 14);
        Stroke(nr, C(warn ? 0x4A3B1C : BORDER), 14);
        Text(potato ? L"\xE945" : warn ? L"\xE7BA" : L"\xE946", Rc(X0 + 20, y + 14, 20, 20), 15, C(warn ? YELLOW : BLUE), 400, AL_LEFT, true, false, F_ICON);
        Text(note, Rc(X0 + 52, y + 14, cw - 76, nh), 12.5f, C(warn ? 0xE0D6C0 : 0xD5D8E2), 400, AL_LEFT, false, true);
        y += nh + 12;
    }
    if (potato) {
        for (auto& g : PotatoGroups()) {
            std::vector<int> gi;
            for (auto& id : g.second) for (int i : idx) if (Tweaks()[i].id == id) gi.push_back(i);
            if (gi.empty()) continue;
            Text(g.first, Rc(X0 + 4, y + 6, cw, 22), 13, C(MUTED), 600, AL_LEFT, true);
            y += 32;
            for (int i : gi) y += DrawTweakRow(i, y, cw);
            y += 6;
        }
        // что ещё сильно помогает слабому ПК — это не твики, а разделы программы
        Text(L"Ещё для слабого ПК", Rc(X0 + 4, y + 6, cw, 22), 13, C(MUTED), 600, AL_LEFT, true);
        y += 32;
        struct Go { const wchar_t* icon; std::wstring title, sub; int page; const wchar_t* search; };
        int st = 0; for (auto& it : g_startup) if (it.enabled) st++;
        std::vector<Go> go = {
            { L"\xE7E8", L"Автозагрузка", Fmt(L"Включено программ: %d — уберите лишние", st), P_STARTUP, nullptr },
            { L"\xE74D", L"Очистка", L"Мусор и кэш освобождают место на диске", P_CLEAN, nullptr },
            { L"\xE71D", L"Удалить приложения", L"Встроенные приложения Windows, которые не нужны", P_CAT0 + CAT_APPS, nullptr },
            { L"\xE9F5", L"Авто-очистка ОЗУ", L"Сама чистит память, когда её мало", P_TOOLS, L"Авто-очистка ОЗУ" },
        };
        float gw = (cw - 3 * 12) / 4, gh = 92;
        for (int k = 0; k < (int)go.size(); k++) {
            R r = Rc(X0 + k * (gw + 12), y, gw, gh);
            uint64_t id = Id(L"potgo", k);
            bool c = Clickable(id, r);
            float hv = std::min(HoverAnim(id, r), 1.f);
            Card(r, hv);
            Fill(Rc(r.left + 16, r.top + 16, 32, 32), C(BLUE, 0.14f), 10);
            Text(go[k].icon, Rc(r.left + 16, r.top + 16, 32, 32), 14, C(BLUE), 400, AL_CENTER, true, false, F_ICON);
            Text(go[k].title, Rc(r.left + 58, r.top + 16, gw - 70, 32), 13.5f, C(TEXT), 600, AL_LEFT, true);
            Text(go[k].sub, Rc(r.left + 16, r.top + 54, gw - 32, 32), 11.5f, C(MUTED), 400, AL_LEFT, false, true);
            if (c) { g_page = go[k].page; g_search = go[k].search ? go[k].search : L""; }
        }
        y += gh + 12;
    } else for (int i : idx) y += DrawTweakRow(i, y, cw);
    EndScroll(y);
}



// ============================================================ очистка
static bool IsPersonalCleaner(const Cleaner& c) { return c.special == 1 || c.title.find(L"недавних") != std::wstring::npos; }   // корзина и история — не мусор
static void PageClean() {
    float y = PageHeader(L"Очистка", L"Сначала «Анализ» — покажет, сколько места занимает мусор");
    int64_t total = 0; bool measured = false;
    for (auto& c : Cleaners()) if (c.sel && c.size > 0) { total += c.size; measured = true; }
    float w1 = ButtonW(L"Очистить", L"\xE74D"), w2 = ButtonW(L"Анализ", L"\xE721"), w3 = ButtonW(L"Глубокая очистка", L"\xE81E");
    if (Button(Id(L"clean"), Rc(X1 - w1, Y0 + 8, w1, 38), L"Очистить", BTN_PRIMARY, !g_busy, L"\xE74D")) DoClean();
    if (Button(Id(L"analyze"), Rc(X1 - w1 - 8 - w2, Y0 + 8, w2, 38), L"Анализ", BTN_SECONDARY, !g_busy, L"\xE721")) DoAnalyze();
    if (Button(Id(L"deepclean"), Rc(X1 - w1 - w2 - 16 - w3, Y0 + 8, w3, 38), L"Глубокая очистка", BTN_SECONDARY, !g_busy, L"\xE81E"))
        Confirm(L"Глубокая очистка",
                L"Будут очищены все разделы, кроме корзины и списка недавних документов: временные файлы, кэши браузеров, игр и шейдеров, остатки обновлений и старой Windows (Windows.old), хранилище компонентов WinSxS.\n\n"
                L"Это займёт 10–40 минут, компьютером можно пользоваться. Ваши файлы, пароли, сохранения игр и настройки не удаляются. После очистки Windows.old откатиться на прошлую версию Windows будет нельзя.\n\nЗакройте браузеры и лаунчеры игр.",
                L"Начать", [] { for (auto& c : Cleaners()) if (!IsPersonalCleaner(c)) c.sel = true; DoClean(); });
    float tx = X1 - w1 - w2 - w3 - 24 - 190;
    Text(L"Можно освободить", Rc(tx, Y0 + 4, 178, 18), 12.5f, C(MUTED), 600, AL_RIGHT, true);
    Text(measured ? FormatSize(total) : L"—", Rc(tx, Y0 + 20, 178, 30), 21, C(BLUE), 700, AL_RIGHT, true);

    BeginScroll(Id(L"scroll", P_CLEAN), Rc(X0 - 4, y, CW + 12, Y1 - y));
    auto row = [&](int i) {
        Cleaner& c = Cleaners()[i];
        float dh = TextH(c.desc, CW - 300, 12), h = std::max(66.f, 40 + dh + 14);
        R r = Rc(X0, y, CW, h);
        uint64_t id = Id(L"cl", i);
        bool click = !g_busy && Clickable(id, r);
        float hv = g_busy ? 0.f : std::min(HoverAnim(id, r), 1.f);
        Card(r, hv);
        DrawToggle(id, Rc(X0 + 20, y + h / 2 - 13, 48, 26), c.sel, !g_busy, hv);
        Text(c.title, Rc(X0 + 86, y + 12, CW - 300, 22), 14, C(TEXT), 600, AL_LEFT, true);
        Text(c.desc, Rc(X0 + 86, y + 34, CW - 300, dh + 2), 12, C(MUTED), 400, AL_LEFT, false, true);
        bool noSize = c.special == 2 || c.special == 4;
        std::wstring sz = noSize ? (c.special == 4 ? L"размер узнаем после" : L"") : c.size >= 0 ? FormatSize(c.size) : L"—";
        if (g_analyzing && c.size < 0 && !noSize) Spinner(X0 + CW - 34, y + h / 2, 7);
        else Text(sz, Rc(X0 + CW - 200, y, 180, h), noSize ? 12.f : 14.f, c.size > 0 ? C(BLUE) : C(DIM), noSize ? 500 : 700, AL_RIGHT, true);
        if (click) c.sel = !c.sel;
        y += h + 8;
    };
    for (int i = 0; i < (int)Cleaners().size(); i++) if (!Cleaners()[i].deep) row(i);
    // --- глубокая очистка
    y += 14;
    Text(L"Глубокая очистка", Rc(X0 + 4, y, 400, 20), 13, C(MUTED), 600, AL_LEFT, true);
    y += 26;
    {
        const wchar_t* note = L"Разделы, которые освобождают больше всего места, но работают дольше: остатки обновлений и старой Windows, хранилище компонентов, кэши шейдеров и игр. "
                              L"Используются встроенные средства Windows («Очистка диска» и DISM) — система и программы продолжают работать как раньше.";
        float nh = TextH(note, CW - 76, 12.5f) + 28;
        R nr = Rc(X0, y, CW, nh);
        Fill(nr, C(CARD2), 14); Stroke(nr, C(BORDER), 14);
        Text(L"\xE946", Rc(X0 + 20, y + 14, 20, 20), 15, C(BLUE), 400, AL_LEFT, true, false, F_ICON);
        Text(note, Rc(X0 + 52, y + 14, CW - 76, nh), 12.5f, C(0xD5D8E2), 400, AL_LEFT, false, true);
        y += nh + 10;
    }
    for (int i = 0; i < (int)Cleaners().size(); i++) if (Cleaners()[i].deep) row(i);
    EndScroll(y);
}

// ============================================================ автозагрузка
static void PageStartup() {
    float y = PageHeader(L"Автозагрузка", L"Программы, которые запускаются вместе с Windows. Отключение обратимо");
    float w1 = ButtonW(L"Диспетчер задач", L"\xE8A7"), w2 = ButtonW(L"Обновить", L"\xE72C");
    if (Button(Id(L"tm"), Rc(X1 - w1, Y0 + 8, w1, 38), L"Диспетчер задач", BTN_SECONDARY, true, L"\xE8A7")) OpenTarget(L"taskmgr.exe", L"/7 /startup");
    if (Button(Id(L"refr"), Rc(X1 - w1 - 8 - w2, Y0 + 8, w2, 38), L"Обновить", BTN_SECONDARY, true, L"\xE72C")) g_startup = EnumStartup();
    int on = 0; for (auto& s : g_startup) if (s.enabled) on++;
    Text(Fmt(L"Включено %d из %d", on, (int)g_startup.size()), Rc(X1 - w1 - w2 - 240, Y0 + 8, 216, 38), 12.5f, C(MUTED), 500, AL_RIGHT, true);

    BeginScroll(Id(L"scroll", P_STARTUP), Rc(X0 - 4, y, CW + 12, Y1 - y));
    if (g_startup.empty()) { Text(L"Автозагрузка пуста.", Rc(X0, y, CW, 40), 14, C(MUTED)); y += 40; }
    for (int i = 0; i < (int)g_startup.size(); i++) {
        StartupItem& it = g_startup[i];
        float h = 64;
        R r = Rc(X0, y, CW, h);
        uint64_t id = Id(L"su", i);
        bool click = Clickable(id, r);
        float hv = std::min(HoverAnim(id, r), 1.f);
        Card(r, hv);
        DrawToggle(id, Rc(X0 + 20, y + h / 2 - 13, 48, 26), it.enabled, true, hv);
        Text(it.name, Rc(X0 + 86, y + 11, CW - 330, 22), 14, C(TEXT, it.enabled ? 1.f : 0.6f), 600, AL_LEFT, true);
        Text(it.command, Rc(X0 + 86, y + 33, CW - 330, 20), 11.5f, C(DIM), 400, AL_LEFT, true, false, F_MONO);
        float bw = TextW(it.source, 11, 600) + 14;
        Badge(X0 + CW - 20 - bw, y + h / 2 - 10, it.source, C(MUTED), C(0x232838));
        if (click) {
            bool target = !it.enabled;
            if (SetStartupEnabled(it, target)) Log((target ? L"Автозагрузка включена: " : L"Автозагрузка отключена: ") + it.name);
            else Log(L"✗ Не удалось изменить автозагрузку: " + it.name);
        }
        y += h + 8;
    }
    EndScroll(y);
}

// ============================================================ всплывающие уведомления
struct Toast { std::wstring text; int kind; ULONGLONG t0; int id; };
static std::vector<Toast> g_toasts;
static int g_toastSeq = 0;
static void ShowToast(const std::wstring& text, int kind) {   // 0 — успех, 1 — инфо, 2 — ошибка
    if (text.empty()) return;
    g_toasts.push_back({ text, kind, GetTickCount64(), ++g_toastSeq });
    if (g_toasts.size() > 3) g_toasts.erase(g_toasts.begin());
}
static void DrawToasts() {
    ULONGLONG now = GetTickCount64();
    for (size_t i = g_toasts.size(); i-- > 0;) if (now - g_toasts[i].t0 > 4500) g_toasts.erase(g_toasts.begin() + i);
    float y = H - 24;
    for (size_t i = g_toasts.size(); i-- > 0;) {
        auto& t = g_toasts[i];
        float ap = AnimFrom(Id(L"toast", t.id), 0.f, 1.f, 12.f);
        float age = (float)(now - t.t0);
        float out = age > 4000 ? std::max(0.f, 1.f - (age - 4000) / 500.f) : 1.f;
        float a = ap * out;
        float tw = std::min(460.f, TextW(t.text, 13, 500) + 84);
        float th = 54;
        y -= th;
        float x = W - 24 - tw + (1 - ap) * 60;
        uint32_t col = t.kind == 2 ? RED : t.kind == 1 ? BLUE : GREEN;
        Fill(Rc(x + 2, y + 6, tw, th), C(0x000000, 0.3f * a), 14);
        Fill(Rc(x, y, tw, th), C(CARD2, a), 14);
        Stroke(Rc(x, y, tw, th), C(BORDER, a), 14);
        Fill(Rc(x, y + 12, 3, th - 24), C(col, a), 1.5f);
        Text(t.kind == 2 ? L"\xE711" : t.kind == 1 ? L"\xE946" : L"\xE73E", Rc(x + 18, y, 20, th), 14, C(col, a), 400, AL_LEFT, true, false, F_ICON);
        Text(t.text, Rc(x + 46, y, tw - 62, th), 13, C(TEXT, a), 500, AL_LEFT, true);
        y -= 10;
        animating = true;
    }
}

// ============================================================ магазин программ (winget)
// g_search объявлен выше
static bool SearchPage() { return g_page == P_INSTALL || g_page == P_TOOLS || (g_page == P_UNINST && !g_busy); }   // страницы со строкой поиска
static bool g_searchFocus = false, g_keepFocus = false;   // g_keepFocus: страницу сменил Ctrl+F
static R g_searchRect{};
static int g_storeFilter = -1;   // -1 все, -2 выбранные, -3 установленные, -4 обновления, 0.. — группа
static void ShowStore(int filter) { g_page = P_INSTALL; g_search.clear(); g_storeFilter = filter; ResetScroll(Id(L"scroll", P_INSTALL)); }
static std::wstring LowerW(std::wstring s) { if (!s.empty()) CharLowerBuffW(&s[0], (DWORD)s.size()); return s; }

static bool PkgMatches(const Pkg& p) {
    if (g_storeFilter == -2 && !p.sel) return false;
    if (g_storeFilter == -3 && p.state != PKG_INSTALLED && p.state != PKG_UPDATING) return false;
    if (g_storeFilter == -4 && !p.upgrade) return false;
    if (g_storeFilter >= 0 && p.group != g_storeFilter) return false;
    if (g_search.empty()) return true;
    std::wstring hay = LowerW(p.name + L" " + p.desc + L" " + p.id + L" " + PkgGroupName(p.group));
    std::wstring q = LowerW(g_search);
    size_t pos = 0;
    while (pos < q.size()) {
        size_t e = q.find(L' ', pos); if (e == std::wstring::npos) e = q.size();
        std::wstring w = q.substr(pos, e - pos);
        if (!w.empty() && hay.find(w) == std::wstring::npos) return false;
        pos = e + 1;
    }
    return true;
}

static void StartWingetDetect() {
    g_winget = -1;
    std::thread([] { g_winget = WingetDetect(); if (g_hwnd) PostMessageW(g_hwnd, WM_APP_REDRAW, 0, 0); }).detach();
}
// action: 0 — установить, 1 — обновить, 2 — удалить
static void PkgTask(std::vector<int> idx, int action) {
    if (idx.empty() || g_busy) return;
    for (int i : idx) Packages()[i].state = action == 1 ? PKG_UPDATING : action == 2 ? PKG_REMOVING : PKG_QUEUED;
    static const wchar_t* verbs[] = { L"Установка", L"Обновление", L"Удаление" };
    StartTask(std::wstring(verbs[action]) + L" программ…", [idx, action] {
        g_progTot = (int)idx.size();
        int ok = 0;
        for (int i : idx) {
            Pkg& p = Packages()[i];
            p.state = action == 0 ? PKG_INSTALLING : action == 1 ? PKG_UPDATING : PKG_REMOVING;
            static const wchar_t* ing[] = { L"Устанавливаю: ", L"Обновляю: ", L"Удаляю: " };
            SetBusyText(ing[action] + p.name);
            Log((action == 2 ? L"🗑 " : L"⬇ ") + p.name);
            std::wstring err;
            bool r = action == 0 ? WingetInstall(p, err) : action == 1 ? WingetUpgrade(p, err) : WingetUninstall(p, err);
            if (r) { ok++; p.state = action == 2 ? PKG_ABSENT : PKG_INSTALLED; if (action == 1) p.upgrade = false; if (action == 2) p.upgrade = false; }
            else { p.state = action == 0 ? PKG_FAILED : PKG_INSTALLED; Log(L"   ✗ " + p.name + L": " + err); }
            p.sel = false;
            g_progCur++;
        }
        static const wchar_t* done[] = { L"установлено", L"обновлено", L"удалено" };
        Log(Fmt(L"%s %s: %d из %d", ok == (int)idx.size() ? L"✔" : L"✗", done[action], ok, (int)idx.size()));
    });
}

static void SearchBox(R r, const wchar_t* placeholder) {
    g_searchRect = r;
    float h = r.bottom - r.top;
    bool hover = Hit(r);
    float f = Anim(Id(L"sfocus"), g_searchFocus ? 1.f : 0.f, 16.f);
    Fill(r, Mix(C(CARD), C(CARD2), std::max(f, hover ? 0.5f : 0.f)), 12);
    Stroke(r, Mix(C(BORDER), C(ACC1), f), 12, 1 + f);
    Text(L"\xE721", Rc(r.left + 16, r.top, 20, h), 14, Mix(C(MUTED), C(BLUE), f), 400, AL_LEFT, true, false, F_ICON);
    float tx = r.left + 46, tw = r.right - tx - 50;
    if (g_search.empty()) Text(placeholder, Rc(tx, r.top, tw, h), 13.5f, C(DIM), 400, AL_LEFT, true);
    else Text(g_search, Rc(tx, r.top, tw, h), 13.5f, C(TEXT), 500, AL_LEFT, true);
    if (g_searchFocus && (GetTickCount64() / 530) % 2 == 0) {
        float cx = tx + (g_search.empty() ? 0 : TextW(g_search, 13.5f, 500)) + 1;
        Fill(Rc(cx, r.top + 11, 1.5f, h - 22), C(TEXT));
    }
    if (g_searchFocus) animating = true;   // мигание курсора
    if (!g_search.empty()) {
        R cr = Rc(r.right - 38, r.top + (h - 26) / 2, 26, 26);
        uint64_t id = Id(L"sclear");
        bool c = Clickable(id, cr);
        float hv = std::min(HoverAnim(id, cr), 1.f);
        if (hv > 0.01f) Fill(cr, C(CARD2, hv), 13);
        Text(L"\xE711", cr, 10, Mix(C(MUTED), C(TEXT), hv), 400, AL_CENTER, true, false, F_ICON);
        if (c) { g_search.clear(); g_searchFocus = true; ResetScroll(Id(L"scroll", g_page)); }
    } else if (!g_searchFocus)
        Text(L"Ctrl + F", Rc(r.right - 100, r.top, 84, h), 11.5f, C(DIM), 600, AL_RIGHT, true);
}

static bool Chip(uint64_t id, float x, float y, const std::wstring& label, bool active, float& w) {
    w = TextW(label, 12.5f, 600) + 28;
    R r = Rc(x, y, w, 32);
    bool c = Clickable(id, r);
    float h = std::min(HoverAnim(id, r), 1.f);
    float s = Anim(id ^ 0x3131ull, active ? 1.f : 0.f, 16.f);
    Fill(r, Mix(C(CARD), C(CARD2), h), 16);
    if (s > 0.01f) FillAccent(r, 16, s);
    Stroke(r, C(BORDER, 1 - s), 16);
    Text(label, r, 12.5f, Mix(C(0xC5C9D6), OnAccent(), s), 600, AL_CENTER, true);
    return c;
}

static void PageInstall() {
    int nsel = 0, nupd = 0, ninst = 0, ntot = (int)Packages().size();
    for (auto& p : Packages()) { if (p.sel && p.state != PKG_INSTALLED) nsel++; if (p.upgrade) nupd++; if (p.state == PKG_INSTALLED) ninst++; }
    float y = PageHeader(L"Магазин программ", Fmt(L"%d программ из каталога winget: установка, обновление и удаление", ntot));
    bool ready = g_winget == 1 && !g_busy;
    std::wstring l1 = nsel ? Fmt(L"Установить (%d)", nsel) : L"Установить";
    std::wstring l2 = nupd ? Fmt(L"Обновить всё (%d)", nupd) : L"Обновить всё";
    float w1 = ButtonW(l1, L"\xE896"), w2 = ButtonW(l2, L"\xE895"), w3b = 42;
    if (Button(Id(L"instgo"), Rc(X1 - w1, Y0 + 8, w1, 38), l1, BTN_PRIMARY, nsel > 0 && ready, L"\xE896")) {
        std::vector<int> idx; for (int i = 0; i < ntot; i++) if (Packages()[i].sel && Packages()[i].state != PKG_INSTALLED) idx.push_back(i);
        PkgTask(idx, 0);
    }
    if (Button(Id(L"instupg"), Rc(X1 - w1 - 8 - w2, Y0 + 8, w2, 38), l2, BTN_SECONDARY, nupd > 0 && ready, L"\xE895")) {
        std::vector<int> idx; for (int i = 0; i < ntot; i++) if (Packages()[i].upgrade) idx.push_back(i);
        PkgTask(idx, 1);
    }
    if (Button(Id(L"instrefresh"), Rc(X1 - w1 - w2 - 16 - w3b, Y0 + 8, w3b, 38), L"", BTN_GHOST, g_winget >= 0 && !g_busy, L"\xE72C")) StartWingetDetect();

    if (g_winget != 1) {
        bool missing = g_winget == 0;
        std::wstring note = missing ? L"Не найден Windows Package Manager (winget) — без него магазин не работает. Программа может установить его сама (официальный способ Microsoft, 1–5 минут)."
                                    : L"Проверяем, какие программы уже установлены и для каких есть обновления…";
        R nr = Rc(X0, y, CW, 46);
        Fill(nr, C(missing ? 0x2A2314 : CARD), 12); Stroke(nr, C(missing ? 0x4A3B1C : BORDER), 12);
        if (missing) Text(L"\xE7BA", Rc(X0 + 18, y, 20, 46), 14, C(YELLOW), 400, AL_LEFT, true, false, F_ICON); else Spinner(X0 + 27, y + 23, 7);
        Text(note, Rc(X0 + 48, y, CW - 260, 46), 12.5f, C(0xD5D8E2), 400, AL_LEFT, true);
        if (missing && Button(Id(L"getwinget"), Rc(X1 - 190, y + 6, 172, 34), L"Установить winget", BTN_PRIMARY, !g_busy))
            StartTask(L"Устанавливаю winget…", [] {
                std::wstring e;
                if (InstallWinget(e)) { Log(L"✔ winget установлен"); g_winget = WingetDetect(); }
                else { Log(L"✗ " + e); OpenTarget(L"ms-windows-store://pdp/?productid=9NBLGGH4NNS1"); }
            });
        y += 58;
    }
    SearchBox(Rc(X0, y, CW, 42), L"Поиск: «браузер», «discord», «vpn», «запись экрана», «архиватор»…");
    y += 54;
    // фильтры
    {
        float x = X0, cw = 0;
        auto chip = [&](int f, const std::wstring& label) {
            float w = TextW(label, 12.5f, 600) + 28;
            if (x + w > X1) { x = X0; y += 40; }
            if (Chip(Id(L"chip", f + 10), x, y, label, g_storeFilter == f, cw)) { g_storeFilter = f; ResetScroll(Id(L"scroll", P_INSTALL)); }
            x += cw + 8;
        };
        chip(-1, Fmt(L"Все  %d", ntot));
        if (nsel) chip(-2, Fmt(L"Выбрано  %d", nsel));
        chip(-3, Fmt(L"Установлено  %d", ninst));
        if (nupd) chip(-4, Fmt(L"Обновления  %d", nupd));
        for (int g = 0; g < PkgGroupCount(); g++) chip(g, PkgGroupName(g));
        y += 46;
    }

    BeginScroll(Id(L"scroll", P_INSTALL), Rc(X0 - 4, y, CW + 12, Y1 - y));
    int cols = std::max(2, std::min(4, (int)((CW + 16) / 310)));
    float cw = (CW - (cols - 1) * 14) / cols, ch = 78;
    int shown = 0;
    for (int g = 0; g < PkgGroupCount(); g++) {
        int cnt = 0; for (auto& p : Packages()) if (p.group == g && PkgMatches(p)) cnt++;
        if (!cnt) continue;
        Text(PkgGroupName(g), Rc(X0, y, CW, 20), 13, C(MUTED), 600, AL_LEFT, true);
        Text(std::to_wstring(cnt), Rc(X0 + TextW(PkgGroupName(g), 13, 600) + 8, y, 40, 20), 12, C(MUTED), 600, AL_LEFT, true);
        y += 28;
        int k = 0;
        for (int i = 0; i < ntot; i++) {
            Pkg& p = Packages()[i];
            if (p.group != g || !PkgMatches(p)) continue;
            float x = X0 + (k % cols) * (cw + 14), yy = y + (k / cols) * (ch + 12);
            R r = Rc(x, yy, cw, ch);
            uint64_t id = Id(L"pkg", i);
            bool installed = p.state == PKG_INSTALLED;
            bool busyItem = p.state == PKG_INSTALLING || p.state == PKG_UPDATING || p.state == PKG_REMOVING || p.state == PKG_QUEUED;
            bool can = g_winget == 1 && !g_busy && !installed && !busyItem;
            bool hoverCard = Hit(r);
            bool click = can && Clickable(id, r);
            float hv = std::min(HoverAnim(id, r), 1.f);
            float s = Anim(id ^ 0x77ull, p.sel ? 1.f : 0.f, 16.f);
            R rr = Rc(x, yy - 2 * hv, cw, ch);
            Fill(rr, Mix(Mix(C(CARD), C(CARD2), hv), Mix(C(CARD2), C(ACC1), 0.18f), s), 14);
            Stroke(rr, Mix(C(BORDER), C(ACC1), s), 14, 1 + s);
            float my = rr.top + ch / 2;
            R cb = Rc(x + 18, my - 11, 22, 22);
            if (busyItem) Spinner(x + 29, my, 9);
            else if (installed) { Circle(x + 29, my, 12, C(0x1C3A2E)); Text(L"\xE73E", cb, 12, C(GREEN), 400, AL_CENTER, true, false, F_ICON); }
            else {
                Stroke(cb, Mix(C(0x4A5068), C(ACC1), s), 6, 1.5f);
                if (s > 0.01f) { FillAccent(cb, 6, s); Text(L"\xE73E", cb, 11, OnAccent(s), 400, AL_CENTER, true, false, F_ICON); }
            }
            const wchar_t* st = p.state == PKG_INSTALLING ? L"установка…" : p.state == PKG_UPDATING ? L"обновление…" : p.state == PKG_REMOVING ? L"удаление…"
                              : p.state == PKG_QUEUED ? L"в очереди" : p.state == PKG_FAILED ? L"ошибка" : p.upgrade ? L"есть обновление" : installed ? L"установлено" : nullptr;
            bool showActions = installed && hoverCard && !g_busy && g_winget == 1;
            float badgeW = st && !showActions ? TextW(st, 11, 600) + 14 : showActions ? (p.upgrade ? 170.f : 80.f) : 0.f;
            Text(p.name, Rc(x + 54, rr.top + 14, cw - 70 - badgeW - 10, 24), 14, C(TEXT), 600, AL_LEFT, true);
            Text(p.desc, Rc(x + 54, rr.top + 40, cw - 70, 20), 12, C(MUTED), 400, AL_LEFT, true);
            if (st && !showActions) {
                float bw = TextW(st, 11, 600) + 14;
                uint32_t fg = p.upgrade ? 0x8FD9FF : installed ? 0x6FE3B0 : p.state == PKG_FAILED ? 0xFF8DA0 : 0xFFC46B;
                uint32_t bg = p.upgrade ? 0x16303E : installed ? 0x16352A : p.state == PKG_FAILED ? 0x3E1C26 : 0x3A2E16;
                Badge(x + cw - 14 - bw, rr.top + 14, st, C(fg), C(bg));
            }
            if (showActions) {
                float bx = x + cw - 14;
                float dw = ButtonW(L"Удалить", nullptr, 11.5f) - 8;
                bx -= dw;
                if (Button(Id(L"pkgdel", i), Rc(bx, rr.top + 10, dw, 28), L"Удалить", BTN_DANGER, true, nullptr, 11.5f)) {
                    int idx = i;
                    Confirm(L"Удалить " + p.name + L"?", L"Программа будет удалена через winget. Её настройки и файлы пользователя обычно сохраняются.", L"Удалить",
                            [idx] { PkgTask({ idx }, 2); }, true);
                }
                if (p.upgrade) {
                    float uw = ButtonW(L"Обновить", nullptr, 11.5f) - 8;
                    bx -= uw + 6;
                    if (Button(Id(L"pkgupd", i), Rc(bx, rr.top + 10, uw, 28), L"Обновить", BTN_PRIMARY, true, nullptr, 11.5f)) PkgTask({ i }, 1);
                }
            }
            if (click) p.sel = !p.sel;
            k++; shown++;
        }
        y += ((k + cols - 1) / cols) * (ch + 12) + 12;
    }
    if (!shown) {
        Text(L"\xE721", Rc(X0, y + 30, CW, 40), 30, C(DIM), 400, AL_CENTER, true, false, F_ICON);
        Text(g_search.empty() ? L"В этом фильтре пока пусто" : L"По запросу «" + g_search + L"» ничего не найдено", Rc(X0, y + 76, CW, 26), 15, C(MUTED), 600, AL_CENTER, true);
        y += 120;
    }
    EndScroll(y);
}

// ============================================================ диагностика
static std::mutex g_diagMx;
static std::vector<PingResult> g_ping;
static std::vector<BigFile> g_big;
static std::wstring g_bigNow;
static int g_diagRun = 0;   // 1 — пинг, 2 — большие файлы
static bool g_pingDone = false, g_bigDone = false;
// 2.9: здоровье дисков — читается в фоне при первом открытии «Диагностики» (WMI отвечает 1–3 с)
static std::vector<DiskHealth> g_disks;
static std::atomic<int> g_disksState{ 0 };   // 0 — не читали, 1 — читаем, 2 — готово
static void LoadDiskHealth() {
    if (g_disksState == 1) return;
    g_disksState = 1;
    std::thread([] {
        auto d = ReadDiskHealth();
        { std::lock_guard<std::mutex> lk(g_diagMx); g_disks = d; }
        g_disksState = 2;
        if (g_hwnd) PostMessageW(g_hwnd, WM_APP_REDRAW, 0, 0);
    }).detach();
}

static void DiagCard(float& y, const wchar_t* icon, const wchar_t* title, const wchar_t* desc, float bodyH, std::function<void(float, float)> body) {
    float dh = TextH(desc, CW - 120, 12.5f);
    float h = 30 + 24 + dh + 18 + bodyH;
    Card(Rc(X0, y, CW, h));
    FillAccent(Rc(X0 + 20, y + 20, 42, 42), 12, 0.18f);
    Text(icon, Rc(X0 + 20, y + 20, 42, 42), 18, C(ACC1), 400, AL_CENTER, true, false, F_ICON);
    Text(title, Rc(X0 + 76, y + 18, CW - 300, 26), 16, C(TEXT), 700, AL_LEFT, true);
    Text(desc, Rc(X0 + 76, y + 46, CW - 120 - 200, dh + 2), 12.5f, C(MUTED), 400, AL_LEFT, false, true);
    body(y, y + 30 + 24 + dh + 12);
    y += h + 14;
}

static void PageDiag() {
    float y = PageHeader(L"Диагностика", L"Здоровье дисков, проверка сети, поиск больших файлов и перенос настроек на другой компьютер");
    BeginScroll(Id(L"scroll", P_DIAG), Rc(X0 - 4, y, CW + 12, Y1 - y));
    std::vector<PingResult> ping; std::vector<BigFile> big; std::wstring bigNow; std::vector<DiskHealth> disks;
    { std::lock_guard<std::mutex> lk(g_diagMx); ping = g_ping; big = g_big; bigNow = g_bigNow; disks = g_disks; }

    // --- здоровье дисков (2.9)
    if (g_disksState == 0) LoadDiskHealth();
    float dRows = g_disksState < 2 ? 44.f : disks.empty() ? 44.f : disks.size() * 62.f + 6;
    DiagCard(y, L"\xEDA2", L"Здоровье дисков", L"Оценка Windows по данным SMART: состояние, температура, износ SSD, сколько часов диск проработал и ошибки чтения и записи. Износ 100% — ресурс SSD выработан, пора сохранить данные и менять диск.",
             dRows, [&](float top, float by) {
        if (Button(Id(L"diskrefresh"), Rc(X1 - 20 - 170, top + 20, 170, 38), g_disksState == 1 ? L"Проверяем…" : L"Обновить", BTN_SECONDARY, g_disksState != 1, L"\xE72C"))
            LoadDiskHealth();
        if (g_disksState < 2) { Text(L"Читаю данные дисков…", Rc(X0 + 76, by, CW - 100, 34), 12.5f, C(MUTED), 400, AL_LEFT, true); return; }
        if (disks.empty()) { Text(L"Windows не отдала данные о дисках (служба WMI недоступна).", Rc(X0 + 76, by, CW - 100, 34), 12.5f, C(YELLOW), 400, AL_LEFT, true); return; }
        float ry = by;
        float mx = X0 + 560, mw = (X1 - 20 - mx) / 4;
        for (auto& d : disks) {
            Fill(Rc(X0 + 16, ry, CW - 32, 54), C(0xFFFFFF, 0.025f), 10);
            Text(d.name.empty() ? L"Диск " + d.id : d.name, Rc(X0 + 30, ry + 8, 300, 20), 13.5f, C(TEXT), 600, AL_LEFT, true);
            Text(DiskKindName(d) + (d.size ? L" · " + FormatSize(d.size) : L""), Rc(X0 + 30, ry + 29, 300, 18), 11.5f, C(DIM), 400, AL_LEFT, true);
            bool worn = d.wear >= 90;
            uint32_t sc = d.health == 0 && !worn ? GREEN : d.health == 2 ? RED : d.health < 0 ? MUTED : YELLOW;
            const wchar_t* st = d.health == 0 && !worn ? L"Исправен" : d.health == 2 ? L"Неисправен" : d.health < 0 ? L"Нет данных" : worn ? L"Износ почти 100%" : L"Предупреждение";
            float pw = TextW(st, 12, 700) + 28;
            R pr = Rc(X0 + 350, ry + 15, pw, 24);
            Fill(pr, C(sc, 0.14f), 12);
            Circle(pr.left + 12, pr.top + 12, 3.5f, C(sc));
            Text(st, Rc(pr.left + 20, pr.top, pw - 22, 24), 12, C(sc), 700, AL_LEFT, true);
            auto metric = [&](int col, const wchar_t* k, const std::wstring& v, uint32_t vc) {
                float x = mx + col * mw;
                Text(k, Rc(x, ry + 9, mw - 8, 16), 11, C(DIM), 500, AL_LEFT, true);
                Text(v, Rc(x, ry + 26, mw - 8, 20), 13, C(vc), 600, AL_LEFT, true);
            };
            if (!d.reliability) { Text(L"SMART", Rc(mx, ry + 9, X1 - 20 - mx, 16), 11, C(DIM), 500, AL_LEFT, true); Text(L"диск не отдаёт температуру и износ", Rc(mx, ry + 26, X1 - 20 - mx, 20), 13, C(MUTED), 600, AL_LEFT, true); }
            else {
                metric(0, L"Температура", d.temp > 0 ? Fmt(L"%d °C", d.temp) : std::wstring(L"—"), d.temp >= 70 ? RED : d.temp >= 55 ? YELLOW : TEXT);
                metric(1, L"Износ", d.wear >= 0 && (d.wear > 0 || d.bus == 17) ? Fmt(L"%d %%", d.wear) : std::wstring(L"—"), d.wear >= 90 ? RED : d.wear >= 70 ? YELLOW : TEXT);
                metric(2, L"Проработал", d.hours >= 0 ? Fmt(L"%lld ч", (long long)d.hours) : std::wstring(L"—"), TEXT);
                int64_t errs = (d.readErr > 0 ? d.readErr : 0) + (d.writeErr > 0 ? d.writeErr : 0);
                metric(3, L"Ошибки", d.readErr < 0 && d.writeErr < 0 ? std::wstring(L"—") : Fmt(L"%lld", (long long)errs), errs > 0 ? YELLOW : TEXT);
            }
            ry += 62;
        }
    });

    // --- пинг
    float pingH = ping.empty() ? 0 : ping.size() * 34.f + 10;
    DiagCard(y, L"\xE774", L"Пинг до серверов", L"Задержка от вашего ПК до DNS, сайтов и игровых сервисов. Помогает понять, виноват ли интернет в лагах: зелёный — отлично, жёлтый — терпимо, красный — плохо.",
             pingH, [&](float top, float by) {
        if (Button(Id(L"pinggo"), Rc(X1 - 20 - 170, top + 20, 170, 38), g_diagRun == 1 ? L"Проверяем…" : L"Проверить", BTN_PRIMARY, !g_busy, L"\xE768"))
            StartTask(L"Пинг-тест…", [] {
                g_diagRun = 1; g_progTot = 10;
                auto r = PingTest([](int n) { g_progCur = n; SetBusyText(Fmt(L"Пинг-тест: %d из 10", n)); });
                int good = 0; for (auto& x : r) if (x.ms >= 0 && x.ms < 60) good++;
                { std::lock_guard<std::mutex> lk(g_diagMx); g_ping = r; }
                Log(Fmt(L"✔ Пинг-тест завершён: %d из %d узлов отвечают быстрее 60 мс", good, (int)r.size()));
                g_diagRun = 0;
            });
        float ry = by;
        for (auto& p : ping) {
            uint32_t col = p.ms < 0 ? RED : p.ms < 40 ? GREEN : p.ms < 100 ? YELLOW : RED;
            Circle(X0 + 34, ry + 15, 4, C(col));
            Text(p.name, Rc(X0 + 48, ry, 180, 30), 13, C(TEXT), 600, AL_LEFT, true);
            Text(p.host + (p.ip.empty() || p.ip == p.host ? L"" : L"  ·  " + p.ip), Rc(X0 + 230, ry, CW - 560, 30), 12, C(DIM), 400, AL_LEFT, true);
            float bw = 160, bx = X1 - 20 - 120 - bw;
            Fill(Rc(bx, ry + 13, bw, 5), C(TRACK), 2.5f);
            if (p.ms >= 0) Fill(Rc(bx, ry + 13, bw * std::min(1.f, p.ms / 150.f) + 4, 5), C(col), 2.5f);
            Text(p.ms < 0 ? L"нет ответа" : Fmt(L"%d мс", p.ms) + (p.loss ? Fmt(L" · потери %d%%", p.loss) : L""), Rc(X1 - 20 - 112, ry, 112, 30), 12.5f, C(col), 700, AL_RIGHT, true);
            ry += 34;
        }
    });

    // --- большие файлы
    float bigH = g_diagRun == 2 ? 36 : big.empty() ? (g_bigDone ? 36 : 0) : big.size() * 40.f + 6;
    DiagCard(y, L"\xEDA2", L"Большие файлы", L"Ищем файлы больше 500 МБ в вашей папке пользователя: забытые установщики, видео, образы дисков, старые архивы. Удалять или нет — решаете вы.",
             bigH, [&](float top, float by) {
        if (Button(Id(L"biggo"), Rc(X1 - 20 - 170, top + 20, 170, 38), g_diagRun == 2 ? L"Ищем…" : L"Найти", BTN_PRIMARY, !g_busy, L"\xE721"))
            StartTask(L"Поиск больших файлов…", [] {
                g_diagRun = 2;
                auto r = FindBigFiles(500ull << 20, 25, [](const std::wstring& d) {
                    std::lock_guard<std::mutex> lk(g_diagMx); g_bigNow = d;
                    if (g_hwnd) PostMessageW(g_hwnd, WM_APP_REDRAW, 0, 0);
                });
                uint64_t sum = 0; for (auto& f : r) sum += f.size;
                { std::lock_guard<std::mutex> lk(g_diagMx); g_big = r; g_bigNow.clear(); }
                g_bigDone = true;
                Log(Fmt(L"✔ Найдено больших файлов: %d, всего %s", (int)r.size(), FormatSize(sum).c_str()));
                g_diagRun = 0;
            });
        if (g_diagRun == 2) {
            Spinner(X0 + 34, by + 16, 7);
            Text(bigNow, Rc(X0 + 52, by, CW - 80, 32), 12, C(DIM), 400, AL_LEFT, true, false, F_MONO);
            return;
        }
        if (big.empty() && g_bigDone) { Text(L"Файлов больше 500 МБ не найдено — места ничего не съедает.", Rc(X0 + 24, by, CW - 48, 32), 13, C(GREEN), 500, AL_LEFT, true); return; }
        float ry = by;
        for (int i = 0; i < (int)big.size(); i++) {
            auto& f = big[i];
            size_t sl = f.path.find_last_of(L'\\');
            std::wstring name = f.path.substr(sl + 1), dir = f.path.substr(0, sl);
            Text(L"\xE8A5", Rc(X0 + 24, ry, 20, 36), 13, C(MUTED), 400, AL_LEFT, true, false, F_ICON);
            Text(name, Rc(X0 + 50, ry + 2, CW - 330, 18), 13, C(TEXT), 600, AL_LEFT, true);
            Text(dir, Rc(X0 + 50, ry + 20, CW - 330, 16), 11, C(DIM), 400, AL_LEFT, true);
            Text(FormatSize(f.size), Rc(X1 - 20 - 120 - 110, ry, 110, 36), 13, C(BLUE), 700, AL_RIGHT, true);
            if (Button(Id(L"bigshow", i), Rc(X1 - 20 - 110, ry + 4, 110, 28), L"Показать", BTN_SECONDARY, true, nullptr, 12))
                ShellExecuteW(nullptr, L"open", L"explorer.exe", (L"/select,\"" + f.path + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
            ry += 40;
        }
    });

    // --- профиль твиков
    DiagCard(y, L"\xE8C8", L"Профиль твиков", L"Сохраните все включённые твики в файл на рабочем столе и примените их на другом компьютере (или после переустановки Windows) одной кнопкой.",
             0, [&](float top, float) {
        float iw = ButtonW(L"Импорт", L"\xE8B5"), ew = ButtonW(L"Экспорт", L"\xE896");
        if (Button(Id(L"profexp"), Rc(X1 - 20 - ew, top + 20, ew, 38), L"Экспорт", BTN_PRIMARY, !g_busy, L"\xE896")) {
            std::wstring p = ExportTweakProfile();
            if (p.empty()) ShowToast(L"Нечего сохранять — ни один твик не включён", 2);
            else { Log(L"✔ Профиль сохранён: " + p); ShowToast(L"Профиль сохранён на рабочий стол"); }
        }
        if (Button(Id(L"profimp"), Rc(X1 - 20 - ew - 8 - iw, top + 20, iw, 38), L"Импорт", BTN_SECONDARY, !g_busy, L"\xE8B5")) {
            std::wstring f = PickProfileFile(g_hwnd);
            if (!f.empty()) {
                auto ids = ReadTweakProfile(f);
                std::vector<int> idx;
                for (auto& id : ids) for (int i = 0; i < (int)Tweaks().size(); i++)
                    if (Tweaks()[i].id == id && Tweaks()[i].available && !Tweaks()[i].applied) idx.push_back(i);
                if (idx.empty()) ShowToast(L"Все твики из профиля уже включены", 1);
                else Confirm(L"Применить профиль?", Fmt(L"Будет включено твиков: %d. Исходные значения сохранятся — всё можно откатить.", (int)idx.size()), L"Применить",
                             [idx] { StartTask(L"Применяю профиль…", [idx] { ApplyList(idx, true); Log(Fmt(L"✔ Профиль применён: %d твиков", (int)idx.size())); }); });
            }
        }
    });

    // --- батарея
    bool lap = Sys().laptop;
    DiagCard(y, L"\xE83F", L"Отчёт о батарее", lap ? L"Отчёт Windows об износе батареи: ёмкость сейчас и при покупке, история зарядки. Откроется в браузере."
                                                 : L"Отчёт об износе батареи доступен только на ноутбуках.", 0, [&](float top, float) {
        if (Button(Id(L"battery"), Rc(X1 - 20 - 190, top + 20, 190, 38), L"Открыть отчёт", BTN_SECONDARY, lap && !g_busy, L"\xE8A7"))
            StartTask(L"Создаю отчёт о батарее…", [] {
                std::wstring out = ExpandEnv(L"%TEMP%\\battery-report.html");
                RunHidden(L"powercfg.exe /batteryreport /output \"" + out + L"\"");
                OpenTarget(out);
                Log(L"✔ Отчёт о батарее открыт");
            });
    });
    EndScroll(y);
}

// ============================================================ монитор (2.9): графики и «что грузит компьютер»
static int g_procSort = 0;   // 0 — по процессору, 1 — по памяти
static void GraphCard(R r, const wchar_t* icon, const wchar_t* title, const std::wstring& value, const std::wstring& sub, const std::vector<float>& v, float maxV,
                      uint32_t col, const std::vector<float>* v2 = nullptr, uint32_t col2 = 0, const wchar_t* note = nullptr) {
    Card(r);
    float w = r.right - r.left;
    R ic = Rc(r.left + 18, r.top + 16, 34, 34);
    Fill(ic, C(col, 0.15f), 10);
    Text(icon, ic, 15, C(col), 400, AL_CENTER, true, false, F_ICON);
    Text(title, Rc(ic.right + 12, r.top + 14, w - 300, 18), 12, C(MUTED), 600, AL_LEFT, true);
    Text(value, Rc(ic.right + 12, r.top + 31, w - 100, 24), 18, C(TEXT), 700, AL_LEFT, true);
    if (!sub.empty()) Text(sub, Rc(r.right - 18 - 300, r.top + 14, 300, 20), 11.5f, C(MUTED), 500, AL_RIGHT, true);
    R g = Rc(r.left + 18, r.top + 66, w - 36, r.bottom - r.top - 66 - 16);
    if (note) { Text(note, g, 12, C(DIM), 400, AL_CENTER, true); return; }
    if (v.size() < 2) { Text(L"собираю данные…", g, 12, C(DIM), 400, AL_CENTER, true); return; }
    AreaGraphCached(Id(L"mongraph", (int)title[0] * 31 + (int)title[1]), GraphStamp(col, maxV), g, v, maxV, C(col), 120, v2, C(col2));
}

static void PageMonitor() {
    float y = PageHeader(L"Монитор", L"Нагрузка в реальном времени и программы, которые больше всего грузят компьютер");
    MonitorKeepAlive(true);
    BeginScroll(Id(L"scroll", P_MONITOR), Rc(X0 - 4, y, CW + 12, Y1 - y));
    auto& s = Sys();
    const MonSeries& m = MonSeriesNow();
    bool warm = m.cpu.size() >= 2;
    float gw = (CW - 16) / 2, gh = 178;
    GraphCard(Rc(X0, y, gw, gh), L"\xE945", L"Процессор", Fmt(L"%d%%", (int)(m.last.cpu + 0.5f)), s.cpu, m.cpu, 100, ACC1);
    GraphCard(Rc(X0 + gw + 16, y, gw, gh), L"\xE7F4", L"Видеокарта", m.hasGpu ? Fmt(L"%d%%", (int)(m.last.gpu + 0.5f)) : std::wstring(L"—"), s.gpu, m.gpu, 100, GREEN,
              nullptr, 0, warm && !m.hasGpu ? L"Windows не отдаёт загрузку видеокарты (нужна Windows 10 1709 или новее и драйвер WDDM 2)" : nullptr);
    y += gh + 16;
    GraphCard(Rc(X0, y, gw, gh), L"\xE964", L"Оперативная память", Fmt(L"%d%%", (int)(m.last.ram + 0.5f)), FormatSize(s.ramUsed) + L" из " + FormatSize(s.ramTotal), m.ram, 100, 0x5CB8FF);
    GraphCard(Rc(X0 + gw + 16, y, gw, gh), L"\xEDA2", L"Диск", m.hasDisk ? Fmt(L"%d%%", (int)(m.last.disk + 0.5f)) : std::wstring(L"—"),
              L"самый загруженный диск, как в диспетчере задач", m.disk, 100, YELLOW, nullptr, 0, warm && !m.hasDisk ? L"Счётчики дисков отключены в Windows" : nullptr);
    y += gh + 16;
    GraphCard(Rc(X0, y, CW, 156), L"\xE774", L"Сеть", L"↓ " + RateStr(m.last.down) + L"     ↑ " + RateStr(m.last.up), L"голубой — загрузка, розовый — отдача",
              m.down, m.netMax, 0x5CB8FF, &m.up, 0xFF7AD9);
    y += 156 + 26;

    // --- процессы
    Text(L"Что грузит компьютер", Rc(X0, y, 300, 20), 13, C(MUTED), 600, AL_LEFT, true);
    {
        float w1 = 0, w2 = 0;
        float x2 = X1 - TextW(L"По памяти", 12.5f, 600) - 28;
        float x1 = x2 - 8 - TextW(L"По процессору", 12.5f, 600) - 28;
        if (Chip(Id(L"psort", 0), x1, y - 8, L"По процессору", g_procSort == 0, w1)) g_procSort = 0;
        if (Chip(Id(L"psort", 1), x2, y - 8, L"По памяти", g_procSort == 1, w2)) g_procSort = 1;
    }
    y += 30;
    static std::vector<ProcGroup> procs;   // список меняется раз в секунду — копируем только тогда
    static int procVer = -1;
    if (MonitorVersion() != procVer) { procVer = MonitorVersion(); procs = MonitorProcesses(); }
    std::sort(procs.begin(), procs.end(), [](const ProcGroup& a, const ProcGroup& b) {
        if (g_procSort == 1) return a.ram > b.ram;
        if ((int)(a.cpu * 10) != (int)(b.cpu * 10)) return a.cpu > b.cpu;
        return a.ram > b.ram;
    });
    if (procs.empty()) {
        R r = Rc(X0, y, CW, 64); Card(r);
        Text(L"Собираю список программ…", r, 13, C(MUTED), 400, AL_CENTER, true);
        y += 64;
    } else {
        const int N = std::min<int>(15, (int)procs.size());
        float rowH = 50, bw = 110;
        float xBtn = X1 - 16 - bw, xRam = xBtn - 16 - 110, xCpu = xRam - 12 - 110, xCnt = xCpu - 12 - 90;
        R head = Rc(X0, y, CW, 30);
        Text(L"Программа", Rc(X0 + 20, y, 300, 30), 11.5f, C(DIM), 600, AL_LEFT, true);
        Text(L"Процессов", Rc(xCnt, y, 90, 30), 11.5f, C(DIM), 600, AL_RIGHT, true);
        Text(L"Процессор", Rc(xCpu, y, 110, 30), 11.5f, C(g_procSort == 0 ? TEXT : DIM), 600, AL_RIGHT, true);
        Text(L"Память", Rc(xRam, y, 110, 30), 11.5f, C(g_procSort == 1 ? TEXT : DIM), 600, AL_RIGHT, true);
        (void)head;
        y += 32;
        R box = Rc(X0, y, CW, N * rowH + 8); Card(box);
        y += 4;
        for (int i = 0; i < N; i++) {
            const ProcGroup& g = procs[i];
            R r = Rc(X0 + 6, y, CW - 12, rowH);
            uint64_t id = Id(L"proc", (int)std::hash<std::wstring>{}(g.exe));
            float hv = std::min(HoverAnim(id, r), 1.f);
            if (hv > 0.01f) Fill(r, C(0xFFFFFF, 0.035f * hv), 10);
            if (i) Fill(Rc(r.left + 14, y, CW - 40, 1), C(BORDER, 0.6f));
            Text(g.title, Rc(X0 + 20, y + 7, xCnt - X0 - 40, 20), 13.5f, C(TEXT), 600, AL_LEFT, true);
            Text(g.exe + (g.protect && !g.self ? L"  ·  системный" : L""), Rc(X0 + 20, y + 27, xCnt - X0 - 40, 16), 11, C(DIM), 400, AL_LEFT, true);
            Text(std::to_wstring(g.count), Rc(xCnt, y, 90, rowH), 12.5f, C(MUTED), 500, AL_RIGHT, true);
            uint32_t cc = g.cpu >= 50 ? RED : g.cpu >= 20 ? YELLOW : TEXT;
            Text(Fmt(L"%.1f %%", g.cpu), Rc(xCpu, y, 110, rowH), 13, C(cc), 600, AL_RIGHT, true);
            uint32_t rc = g.ram >= (3ull << 30) ? RED : g.ram >= (1ull << 30) ? YELLOW : TEXT;
            Text(FormatSize(g.ram), Rc(xRam, y, 110, rowH), 13, C(rc), 600, AL_RIGHT, true);
            if (g.protect) Text(g.self ? L"это FullOptimizer" : L"нельзя закрыть", Rc(xBtn, y, bw, rowH), 11.5f, C(DIM), 500, AL_CENTER, true);
            else if (Button(Id(L"pkill", (int)std::hash<std::wstring>{}(g.exe)), Rc(xBtn, y + 10, bw, 30), L"Завершить", BTN_DANGER, !g_busy, nullptr, 12)) {
                ProcGroup copy = g;
                Confirm(L"Завершить «" + g.title + L"»?",
                        Fmt(L"Будет закрыто процессов: %d. Несохранённые данные в этой программе пропадут.", g.count), L"Завершить", [copy] {
                    std::wstring err;
                    int n = KillProcessGroup(copy, err);
                    if (n) { Log(Fmt(L"✔ Завершено «%s»: процессов — %d", copy.title.c_str(), n)); ShowToast(Fmt(L"«%s» закрыта", copy.title.c_str())); }
                    else { Log(L"✗ Не удалось завершить «" + copy.title + L"»: " + err); ShowToast(L"Не удалось закрыть: " + err, 2); }
                }, true);
            }
            y += rowH;
        }
        y += 8;
        Text(L"Процессы одной программы собраны вместе. Системные процессы Windows закрыть нельзя — защита от случайного зависания системы.",
             Rc(X0 + 4, y + 8, CW - 8, 20), 11.5f, C(DIM), 400, AL_LEFT, true);
        y += 32;
    }
    EndScroll(y);
}

// ============================================================ оформление
static int g_theme = 0, g_zoomPct = 100;
static int g_themeSwitch = 0;
static uint32_t g_prevBG = 0;
static void SaveSettings() {
    const std::wstring K = L"Software\\PCOptimizer";
    RegWriteDword(HKEY_CURRENT_USER, K, L"Theme", (DWORD)g_theme);
    RegWriteDword(HKEY_CURRENT_USER, K, L"NoAnim", animOn ? 0 : 1);
    RegWriteDword(HKEY_CURRENT_USER, K, L"NoGlow", glowOn ? 0 : 1);
    RegWriteDword(HKEY_CURRENT_USER, K, L"Zoom", (DWORD)g_zoomPct);
    RegWriteDword(HKEY_CURRENT_USER, K, L"SideCollapsed", g_sideCollapsed ? 1 : 0);   // 2.9: меню свёрнуто до значков
    // новогоднее: храним год сезона, в котором выключили — в следующем декабре всё включится снова
    if (g_nyForce < 0) {
        DWORD sy = (DWORD)SeasonYear();
        RegWriteDword(HKEY_CURRENT_USER, K, L"NewYearOff", g_nyOn ? 0 : sy);
        RegWriteDword(HKEY_CURRENT_USER, K, L"SnowOff", g_snowOn ? 0 : sy);
        RegWriteDword(HKEY_CURRENT_USER, K, L"NewYearHello", g_nyHello ? sy : 0);
    }
}
// своя тема или новогодняя, если сейчас сезон и она не выключена
static void ApplyCurrentTheme() { if (NewYearThemeActive()) ApplyThemeData(NewYearTheme()); else ApplyTheme(g_theme); }
static void LoadSettings() {
    const std::wstring K = L"Software\\PCOptimizer";
    DWORD v;
    if (RegReadDword(HKEY_CURRENT_USER, K, L"Theme", v) && (int)v < ThemeCount()) g_theme = (int)v;
    if (RegReadDword(HKEY_CURRENT_USER, K, L"NoAnim", v)) animOn = v == 0;
    if (RegReadDword(HKEY_CURRENT_USER, K, L"NoGlow", v)) glowOn = v == 0;
    if (RegReadDword(HKEY_CURRENT_USER, K, L"Zoom", v) && v >= 80 && v <= 150) g_zoomPct = (int)v;
    if (RegReadDword(HKEY_CURRENT_USER, K, L"SideCollapsed", v)) g_sideCollapsed = v != 0;
    DWORD sy = (DWORD)SeasonYear();
    if (RegReadDword(HKEY_CURRENT_USER, K, L"NewYearOff", v)) g_nyOn = v != sy;
    if (RegReadDword(HKEY_CURRENT_USER, K, L"SnowOff", v)) g_snowOn = v != sy;
    if (RegReadDword(HKEY_CURRENT_USER, K, L"NewYearHello", v)) g_nyHello = v == sy;
    ApplyCurrentTheme();
}
// раз в секунду: смена сезона на лету (окно открыто в полночь 1 декабря или 15 января) и приветствие
static void NewYearTick() {
    static int last = -1;
    int s = NewYearSeason() ? 1 : 0;
    if (last >= 0 && s != last) { g_prevBG = BG; g_themeSwitch++; if (!s) g_nyHello = false; ApplyCurrentTheme(); }
    last = s;
    if (s && !g_nyHello && g_ob == OB_NONE) {
        g_nyHello = true; SaveSettings();
        ShowToast(L"С наступающим! Снег и новогоднюю тему можно выключить в «Оформлении»", 1);
    }
}
static void SetZoom(int pct);   // реализация рядом с окном

static void ThemePreview(R r, const Theme& t) {
    float w = r.right - r.left, h = r.bottom - r.top;
    Fill(r, C(t.bg), 10);
    Fill(Rc(r.left, r.top, w * 0.26f, h), C(t.side), 10);
    Fill(Rc(r.left + w * 0.26f - 10, r.top, 10, h), C(t.side));
    for (int i = 0; i < 4; i++) Fill(Rc(r.left + 8, r.top + 12 + i * 14, w * 0.26f - 16, 7), C(i == 1 ? t.card2 : t.card), 3.5f);
    FillGrad(Rc(r.left + w * 0.30f, r.top + 10, w * 0.66f, h * 0.36f), 8, C(t.hero1), C(t.hero2));
    Fill(Rc(r.left + w * 0.30f, r.top + h * 0.52f, w * 0.31f, h * 0.38f), C(t.card), 6);
    Fill(Rc(r.left + w * 0.65f, r.top + h * 0.52f, w * 0.31f, h * 0.38f), C(t.card), 6);
    FillGrad(Rc(r.left + w * 0.34f, r.top + h * 0.62f, w * 0.20f, 7), 3.5f, C(t.acc1), C(t.acc2));
    FillGrad(Rc(r.left + w * 0.69f, r.top + h * 0.62f, w * 0.13f, 7), 3.5f, C(t.acc1), C(t.acc2));
    FillGrad(Rc(r.left + w * 0.78f, r.top + 18, w * 0.14f, 14), 7, C(t.acc1), C(t.acc2));
}

static void PageTheme() {
    float y = PageHeader(L"Оформление", L"Цветовая тема, анимации и размер интерфейса — настройки сохраняются");
    BeginScroll(Id(L"scroll", P_THEME), Rc(X0 - 4, y, CW + 12, Y1 - y));
    auto row = [&](const wchar_t* icon, const wchar_t* title, const wchar_t* desc, bool& val, const wchar_t* key) {
        R r = Rc(X0, y, CW, 72);
        uint64_t id = Id(L"setrow", (int)(intptr_t)key[0] + (int)wcslen(key));
        bool c = Clickable(id, r);
        float hv = std::min(HoverAnim(id, r), 1.f);
        Card(r, hv);
        Text(icon, Rc(X0 + 22, y, 24, 72), 17, C(BLUE), 400, AL_LEFT, true, false, F_ICON);
        Text(title, Rc(X0 + 60, y + 14, CW - 160, 24), 14.5f, C(TEXT), 600, AL_LEFT, true);
        Text(desc, Rc(X0 + 60, y + 38, CW - 160, 20), 12, C(MUTED), 400, AL_LEFT, true);
        DrawToggle(id, Rc(X1 - 20 - 48, y + 23, 48, 26), val, true, hv);
        if (c) { val = !val; SaveSettings(); }
        y += 82;
    };
    if (NewYearSeason()) {   // с 1 декабря по 14 января
        Text(L"Новый год · до 14 января", Rc(X0, y, 400, 20), 13, C(MUTED), 600, AL_LEFT, true);
        y += 28;
        bool was = g_nyOn;
        row(L"\xE790", L"Новогодняя тема", L"Ночное небо, мерцающая гирлянда и снег на логотипе. Выключите — вернётся ваша тема", g_nyOn, L"newyear");
        if (was != g_nyOn) {
            g_prevBG = BG; g_themeSwitch++; ApplyCurrentTheme();
            ShowToast(g_nyOn ? L"Новогодняя тема включена" : std::wstring(L"Вернулась тема «") + ThemeAt(g_theme).name + L"»");
        }
        row(L"\xE753", L"Снег", L"Падающие снежинки поверх окна. Замирают, когда окно свёрнуто или неактивно — в играх не мешают", g_snowOn, L"snow");
        y += 6;
    }
    Text(L"Тема", Rc(X0, y, 200, 20), 13, C(MUTED), 600, AL_LEFT, true);
    y += 28;
    int cols = std::max(2, std::min(4, (int)((CW + 16) / 250)));
    float cw = (CW - (cols - 1) * 16) / cols, ch = cw * 0.55f + 64;
    for (int i = 0; i < ThemeCount(); i++) {
        const Theme& t = ThemeAt(i);
        float x = X0 + (i % cols) * (cw + 16), yy = y + (i / cols) * (ch + 16);
        R r = Rc(x, yy, cw, ch);
        uint64_t id = Id(L"theme", i);
        bool c = Clickable(id, r);
        float hv = std::min(HoverAnim(id, r), 1.f);
        float s = Anim(id ^ 0x55ull, g_theme == i && !NewYearThemeActive() ? 1.f : 0.f, 14.f);
        R rr = Rc(x, yy - 3 * hv, cw, ch);
        Fill(rr, Mix(C(CARD), C(CARD2), hv), 16);
        Stroke(rr, Mix(C(BORDER), C(t.acc1), std::max(s, hv * 0.4f)), 16, 1 + s * 1.5f);
        ThemePreview(Rc(x + 12, rr.top + 12, cw - 24, cw * 0.55f - 4), t);
        Text(t.name, Rc(x + 16, rr.top + cw * 0.55f + 14, cw - 60, 22), 14.5f, C(TEXT), 700, AL_LEFT, true);
        Text(t.desc, Rc(x + 16, rr.top + cw * 0.55f + 36, cw - 32, 18), 11.5f, C(MUTED), 400, AL_LEFT, true);
        if (s > 0.01f) {
            Circle(x + cw - 26, rr.top + cw * 0.55f + 26, 11 * s, C(t.acc1));
            Text(L"\xE73E", Rc(x + cw - 37, rr.top + cw * 0.55f + 15, 22, 22), 10, C(0xFFFFFF, s), 400, AL_CENTER, true, false, F_ICON);
        }
        if (c && (g_theme != i || NewYearThemeActive())) {
            bool wasNy = NewYearThemeActive();
            g_prevBG = BG; g_themeSwitch++;
            g_theme = i; g_nyOn = false; ApplyCurrentTheme(); SaveSettings();   // выбрали свою тему — новогоднюю выключаем
            ShowToast(std::wstring(L"Тема «") + t.name + L"» применена" + (wasNy ? L" — новогоднюю можно вернуть выше" : L""));
        }
    }
    y += ((ThemeCount() + cols - 1) / cols) * (ch + 16) + 10;

    Text(L"Эффекты", Rc(X0, y, 200, 20), 13, C(MUTED), 600, AL_LEFT, true);
    y += 28;
    row(L"\xE768", L"Анимации", L"Плавные переходы между страницами, переключатели, кольца и всплывающие уведомления", animOn, L"anim");
    row(L"\xE706", L"Свечение", L"Мягкая подсветка фона на экранах приветствия и в карточках", glowOn, L"glow");

    Text(L"Масштаб интерфейса", Rc(X0, y + 6, 300, 20), 13, C(MUTED), 600, AL_LEFT, true);
    y += 34;
    {
        float x = X0, w = 0;
        for (int z : { 90, 100, 110, 125, 150 }) {
            if (Chip(Id(L"zoom", z), x, y, Fmt(L"%d%%", z), g_zoomPct == z, w) && g_zoomPct != z) PostMessageW(g_hwnd, WM_APP + 5, (WPARAM)z, 0);   // применяется после кадра
            x += w + 8;
        }
        Text(L"Удобно на больших мониторах и 4K", Rc(x + 8, y, 300, 32), 12, C(DIM), 400, AL_LEFT, true);
        y += 46;
    }
    EndScroll(y);
}

// ============================================================ инструменты
enum ToolKind { TK_BTN, TK_TOGGLE, TK_DANGER };
enum ToolAct {
    TA_RESTORE, TA_SFC, TA_DISM, TA_WINSXS, TA_DEFRAG, TA_NETRESET, TA_EXPLORER, TA_REVERTALL,
    TA_GAMEPREP, TA_RAM, TA_AUTORAM, TA_TIMER, TA_KILLBG, TA_GPU, TA_AUDIO,
    TA_FLUSH, TA_WIFIPW, TA_WIFIREP, TA_FIREWALL, TA_HOSTS,
    TA_CHKDSK, TA_ICONS, TA_WSRESET, TA_WUREPAIR, TA_MEMTEST, TA_PROBLEMDEV, TA_FONTCACHE,
    TA_BATTERY, TA_ENERGY, TA_BIOS, TA_ADVBOOT,
    TA_SYSREPORT, TA_APPLIST, TA_DRVBACKUP, TA_GODMODE, TA_SHORTCUT, TA_ACTIVATION, TA_RELIAB, TA_CLIPBOARD, TA_INPUTRESET,
};
struct ToolDef { int sec; const wchar_t* icon; const wchar_t* title; const wchar_t* desc; const wchar_t* btn; int action; int kind; const wchar_t* keys; };
static const wchar_t* TOOL_SECS[] = { L"Быстрые действия", L"Память и отклик", L"Сеть", L"Обслуживание и ремонт", L"Питание и запуск", L"Отчёты, бэкап и ярлыки", L"Откат" };
enum { TS_QUICK, TS_MEM, TS_NET, TS_REPAIR, TS_POWER, TS_REPORT, TS_REVERT, TS_COUNT };
static const ToolDef TOOLS[] = {
    { TS_QUICK, L"\xE7FC", L"Подготовить ПК к игре", L"Закрыть фоновые программы, очистить ОЗУ и DNS-кэш, включить таймер 0.5 мс — в один клик.", L"Подготовить", TA_GAMEPREP, TK_BTN, L"игра буст fps перед" },
    { TS_QUICK, L"\xE81C", L"Точка восстановления", L"Снимок системы, к которому можно вернуться через «Восстановление системы».", L"Создать", TA_RESTORE, TK_BTN, L"бэкап" },
    { TS_QUICK, L"\xE8B7", L"Перезапуск проводника", L"Применяет настройки интерфейса без перезахода в систему.", L"Перезапустить", TA_EXPLORER, TK_BTN, L"explorer панель задач" },
    { TS_QUICK, L"\xE7F4", L"Перезапуск видеодрайвера", L"Win+Ctrl+Shift+B: экран мигнёт. Лечит зависания картинки и артефакты без перезагрузки.", L"Перезапустить", TA_GPU, TK_BTN, L"gpu видеокарта nvidia amd экран" },
    { TS_QUICK, L"\xE767", L"Перезапуск звука", L"Перезапускает аудиослужбы — помогает, если пропал звук, хрипит или отстаёт.", L"Перезапустить", TA_AUDIO, TK_BTN, L"аудио звук audio наушники" },
    { TS_QUICK, L"\xE77F", L"Очистить буфер обмена", L"Удаляет скопированный текст и картинки из буфера обмена.", L"Очистить", TA_CLIPBOARD, TK_BTN, L"clipboard копировать" },

    { TS_MEM, L"\xE964", L"Очистка ОЗУ", L"Сбрасывает «ожидающий» кэш памяти (как ISLC). Убирает микрофризы при нехватке RAM.", L"Очистить", TA_RAM, TK_BTN, L"ram память standby islc фризы" },
    { TS_MEM, L"\xE9F5", L"Авто-очистка ОЗУ", L"Пока программа открыта: если свободно < 1 ГБ, кэш чистится сам (проверка раз в 30 с).", L"", TA_AUTORAM, TK_TOGGLE, L"ram память islc авто" },
    { TS_MEM, L"\xE916", L"Таймер 0.5 мс", L"Держит точное разрешение системного таймера, пока программа открыта. Ровнее кадры и ввод.", L"", TA_TIMER, TK_TOGGLE, L"timer resolution задержка latency" },
    { TS_MEM, L"\xE711", L"Закрыть фоновые программы", L"OneDrive, Teams, виджеты, Game Bar, апдейтеры Adobe/Google и т.п. Покажет список перед закрытием.", L"Закрыть", TA_KILLBG, TK_BTN, L"фон процессы kill" },

    { TS_NET, L"\xE895", L"Сброс DNS и обновление IP", L"Очищает DNS- и ARP-кэш, заново получает IP-адрес. Интернет пропадёт на пару секунд.", L"Запустить", TA_FLUSH, TK_BTN, L"dns ip ipconfig flushdns" },
    { TS_NET, L"\xE8D7", L"Пароли Wi-Fi", L"Показывает пароли всех сохранённых сетей Wi-Fi на этом ПК (в Блокноте).", L"Показать", TA_WIFIPW, TK_BTN, L"wifi пароль сеть wlan" },
    { TS_NET, L"\xE701", L"Отчёт о Wi-Fi", L"HTML-отчёт Windows: обрывы связи, ошибки драйвера, качество сигнала за 3 дня.", L"Создать", TA_WIFIREP, TK_BTN, L"wifi wlan отчёт обрывы" },
    { TS_NET, L"\xE774", L"Сброс сети", L"Сброс Winsock и TCP/IP — помогает при проблемах с интернетом. Нужна перезагрузка.", L"Сбросить", TA_NETRESET, TK_BTN, L"winsock tcp интернет" },
    { TS_NET, L"\xE83D", L"Сброс брандмауэра", L"Возвращает правила брандмауэра Windows к стандартным. Лечит «игра не подключается».", L"Сбросить", TA_FIREWALL, TK_BTN, L"firewall фаервол брандмауэр" },
    { TS_NET, L"\xE70F", L"Файл hosts", L"Открывает файл hosts в Блокноте (блокировки сайтов, ручные адреса).", L"Открыть", TA_HOSTS, TK_BTN, L"hosts блокировка" },

    { TS_REPAIR, L"\xE765", L"Сброс настроек клавиатуры и мыши", L"Ложные или двойные нажатия, залипание, не меняется язык? Возвращает стандартные настройки ввода Windows.", L"Сбросить", TA_INPUTRESET, TK_BTN, L"клавиатура мышь залипание ложные нажатия раскладка язык alt shift input" },
    { TS_REPAIR, L"\xE90F", L"Проверка системных файлов", L"SFC находит и чинит повреждённые файлы Windows. 5–15 минут.", L"Запустить", TA_SFC, TK_BTN, L"sfc scannow ремонт" },
    { TS_REPAIR, L"\xE895", L"Восстановление образа Windows", L"DISM RestoreHealth чинит хранилище компонентов, если SFC не помог.", L"Запустить", TA_DISM, TK_BTN, L"dism ремонт" },
    { TS_REPAIR, L"\xE74D", L"Очистка папки WinSxS", L"Удаляет старые версии системных компонентов после обновлений.", L"Запустить", TA_WINSXS, TK_BTN, L"winsxs dism место" },
    { TS_REPAIR, L"\xEDA2", L"Оптимизация дисков", L"TRIM для SSD и дефрагментация HDD на всех дисках.", L"Запустить", TA_DEFRAG, TK_BTN, L"trim ssd hdd дефрагментация" },
    { TS_REPAIR, L"\xE9F9", L"Проверка диска", L"CHKDSK /scan ищет ошибки файловой системы на диске C: без перезагрузки.", L"Запустить", TA_CHKDSK, TK_BTN, L"chkdsk диск ошибки" },
    { TS_REPAIR, L"\xE8B9", L"Пересоздать кэш значков", L"Чинит пустые, чёрные или чужие иконки на рабочем столе и в проводнике.", L"Пересоздать", TA_ICONS, TK_BTN, L"иконки значки icon cache" },
    { TS_REPAIR, L"\xE8C1", L"Пересоздать кэш шрифтов", L"Лечит «кракозябры» и пропавшие шрифты. Перезапускает службу кэша шрифтов.", L"Пересоздать", TA_FONTCACHE, TK_BTN, L"шрифты font" },
    { TS_REPAIR, L"\xE719", L"Сброс Microsoft Store", L"WSReset — чинит зависшие загрузки и ошибки магазина.", L"Сбросить", TA_WSRESET, TK_BTN, L"store магазин wsreset" },
    { TS_REPAIR, L"\xE777", L"Починить Windows Update", L"Сбрасывает службы и кэш обновлений (SoftwareDistribution, catroot2).", L"Починить", TA_WUREPAIR, TK_BTN, L"обновления update ошибка" },
    { TS_REPAIR, L"\xE950", L"Проверка памяти", L"Средство проверки ОЗУ Windows. Запустится после перезагрузки.", L"Открыть", TA_MEMTEST, TK_BTN, L"ram mdsched bsod синий экран" },
    { TS_REPAIR, L"\xE7BA", L"Устройства с ошибками", L"Список устройств, у которых в диспетчере есть проблема или нет драйвера.", L"Показать", TA_PROBLEMDEV, TK_BTN, L"драйвер устройство pnputil" },
    { TS_REPAIR, L"\xE9D9", L"Монитор стабильности", L"История сбоев, вылетов программ и BSOD по дням.", L"Открыть", TA_RELIAB, TK_BTN, L"вылеты сбои bsod reliability" },

    { TS_POWER, L"\xE83F", L"Отчёт о батарее", L"Износ батареи ноутбука: заводская и текущая ёмкость, история заряда.", L"Создать", TA_BATTERY, TK_BTN, L"батарея ноутбук battery износ" },
    { TS_POWER, L"\xE945", L"Диагностика энергопотребления", L"powercfg /energy: 60 секунд анализа, что мешает сну и экономии энергии.", L"Запустить", TA_ENERGY, TK_BTN, L"energy сон питание" },
    { TS_POWER, L"\xE7F8", L"Перезагрузка в BIOS / UEFI", L"Сразу перезагружает ПК в настройки UEFI (XMP, Resizable BAR и т.д.).", L"Перезагрузить", TA_BIOS, TK_BTN, L"bios uefi xmp" },
    { TS_POWER, L"\xE777", L"Особые варианты загрузки", L"Перезагрузка в меню восстановления: безопасный режим, откат, командная строка.", L"Перезагрузить", TA_ADVBOOT, TK_BTN, L"безопасный режим safe mode восстановление" },

    { TS_REPORT, L"\xE9F9", L"Отчёт о системе", L"Железо, твики, игры, советы и драйверы — в один файл на рабочем столе.", L"Создать", TA_SYSREPORT, TK_BTN, L"отчёт характеристики" },
    { TS_REPORT, L"\xE71D", L"Список программ", L"Все установленные программы с версиями — в файл на рабочем столе.", L"Сохранить", TA_APPLIST, TK_BTN, L"программы список приложения" },
    { TS_REPORT, L"\xE8F1", L"Бэкап драйверов", L"Копирует все сторонние драйверы в папку на рабочем столе — пригодится после переустановки.", L"Сохранить", TA_DRVBACKUP, TK_BTN, L"драйверы backup dism" },
    { TS_REPORT, L"\xE713", L"Ярлык «Все настройки»", L"Создаёт на рабочем столе папку GodMode со всеми настройками Windows в одном списке.", L"Создать", TA_GODMODE, TK_BTN, L"godmode настройки" },
    { TS_REPORT, L"\xE71B", L"Ярлык FullOptimizer", L"Ярлык программы на рабочем столе.", L"Создать", TA_SHORTCUT, TK_BTN, L"ярлык shortcut" },
    { TS_REPORT, L"\xE8D7", L"Проверка активации", L"Показывает, активирована ли Windows и до какого числа.", L"Проверить", TA_ACTIVATION, TK_BTN, L"активация лицензия slmgr" },

    { TS_REVERT, L"\xE7A7", L"Откатить все твики", L"Вернуть все изменения программы к исходным значениям.", L"Откатить", TA_REVERTALL, TK_DANGER, L"откат вернуть" },
};
static const int TOOL_N = (int)(sizeof TOOLS / sizeof TOOLS[0]);

static void SaveToolOpt(const wchar_t* name, bool on) { RegWriteDword(HKEY_CURRENT_USER, L"Software\\PCOptimizer", name, on ? 1 : 0); }
static bool LoadToolOpt(const wchar_t* name) { DWORD v = 0; RegReadDword(HKEY_CURRENT_USER, L"Software\\PCOptimizer", name, v); return v != 0; }
static void ApplySavedToolOpts() {
    if (LoadToolOpt(L"AutoRam")) SetAutoRam(true);
    if (LoadToolOpt(L"MatchMode")) SetMatchMode(true);
    if (LoadToolOpt(L"TimerRes")) SetTimerResHold(true);
}
static bool ToolOn(int a) { return a == TA_AUTORAM ? AutoRamEnabled() : a == TA_TIMER ? TimerResHeld() : false; }

static void OpenWhenReady(const std::wstring& path, const std::wstring& what) {
    if (path.empty() || GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) { Log(L"✗ Не удалось создать: " + what); return; }
    Log(L"✔ " + what + L": " + path);
    OpenTarget(path);
}

static void RunTool(int a) {
    switch (a) {
    case TA_RESTORE: StartTask(L"Создаю точку восстановления…", [] { CreateRestorePoint(); }); break;
    case TA_INPUTRESET: Confirm(L"Сбросить настройки ввода?", L"Повтор клавиш, буфер клавиатуры и мыши, залипание и фильтрация клавиш, переключение языка (снова Alt+Shift) и приоритет csrss вернутся к стандартным значениям Windows. Скорость мыши и акселерация не меняются. Нужна перезагрузка.", L"Сбросить", [] {
            StartTask(L"Сбрасываю настройки ввода…", [] { int n = ResetInputDefaults(); RefreshTweakStates(); Log(Fmt(L"✔ Настройки ввода сброшены (%d параметров). Перезагрузите ПК.", n)); g_needReboot = true; });
        }); break;
    case TA_SFC: RunConsole(L"sfc /scannow"); Log(L"Запущена проверка SFC в отдельном окне"); break;
    case TA_DISM: RunConsole(L"DISM /Online /Cleanup-Image /RestoreHealth"); Log(L"Запущен DISM RestoreHealth в отдельном окне"); break;
    case TA_WINSXS: RunConsole(L"DISM /Online /Cleanup-Image /StartComponentCleanup"); Log(L"Запущена очистка WinSxS в отдельном окне"); break;
    case TA_DEFRAG: RunConsole(L"defrag /C /O /U /V"); Log(L"Запущена оптимизация дисков в отдельном окне"); break;
    case TA_NETRESET: Confirm(L"Сбросить сетевые настройки?", L"Будут сброшены Winsock и TCP/IP. Статические IP-адреса и настройки VPN-адаптеров могут потребовать повторной настройки. После сброса нужна перезагрузка.",
                    L"Сбросить", [] { RunConsole(L"netsh winsock reset & netsh int ip reset & ipconfig /flushdns & echo. & echo Готово. Перезагрузите компьютер."); g_needReboot = true; }, true); break;
    case TA_EXPLORER: DoRestartExplorer(); break;
    case TA_REVERTALL: Confirm(L"Откатить все изменения?", L"Все твики, применённые этой программой, вернутся к исходным значениям.", L"Откатить", [] {
                StartTask(L"Откат всех изменений…", [] { int n = RevertAllTweaks(); Log(Fmt(L"✔ Откат завершён: возвращено твиков — %d", n)); g_needReboot = true; });
            }, true); break;
    case TA_GAMEPREP:
        StartTask(L"Готовлю ПК к игре…", [] {
            g_progTot = 4;
            SetBusyText(L"Закрываю фоновые программы…"); int k = KillBackgroundApps(); g_progCur++;
            SetBusyText(L"Очищаю ОЗУ…"); std::wstring m; uint64_t fr = PurgeStandbyMemory(false, m); g_progCur++;
            SetBusyText(L"Сбрасываю DNS-кэш…"); RunHidden(L"ipconfig.exe /flushdns"); g_progCur++;
            SetBusyText(L"Таймер 0.5 мс…"); bool t = SetTimerResHold(true); g_progCur++;
            Log(Fmt(L"🎮 ПК готов к игре: закрыто программ — %d, освобождено ОЗУ — %s, таймер — %s", k, FormatSize(fr).c_str(), t ? L"0.5 мс" : L"не удалось"));
        }); break;
    case TA_RAM:
        StartTask(L"Очищаю ОЗУ…", [] {
            std::wstring m; uint64_t fr = PurgeStandbyMemory(false, m);
            if (!m.empty()) Log(L"✗ Очистка ОЗУ: " + m); else Log(L"🧠 ОЗУ очищена: освобождено " + FormatSize(fr));
        }); break;
    case TA_AUTORAM: { bool on = !AutoRamEnabled(); SetAutoRam(on); SaveToolOpt(L"AutoRam", on); Log(on ? L"Авто-очистка ОЗУ включена" : L"Авто-очистка ОЗУ выключена"); ShowToast(on ? L"Авто-очистка ОЗУ включена" : L"Авто-очистка ОЗУ выключена", 1); break; }
    case TA_TIMER: {
        bool on = !TimerResHeld();
        if (SetTimerResHold(on)) { SaveToolOpt(L"TimerRes", on); Log(Fmt(L"Таймер: %.2f мс", TimerResCurrentMs())); ShowToast(on ? L"Таймер 0.5 мс включён" : L"Таймер возвращён Windows", 1); }
        else ShowToast(L"Не удалось изменить таймер", 2);
        break;
    }
    case TA_KILLBG: {
        auto names = RunningBackgroundApps();
        if (names.empty()) { ShowToast(L"Фоновых программ из списка не запущено", 1); break; }
        std::wstring list; for (auto& n : names) list += (list.empty() ? L"" : L", ") + n;
        Confirm(L"Закрыть фоновые программы?", L"Будут закрыты: " + list + L". Несохранённые данные в них пропадут. Программы запустятся снова при следующем входе.", L"Закрыть", [] {
            int k = KillBackgroundApps(); Log(Fmt(L"✔ Закрыто фоновых процессов: %d", k)); ShowToast(Fmt(L"Закрыто процессов: %d", k));
        }); break;
    }
    case TA_GPU: RestartGpuDriver(); Log(L"↻ Перезапуск видеодрайвера (Win+Ctrl+Shift+B)"); break;
    case TA_AUDIO: StartTask(L"Перезапускаю звук…", [] { bool ok = RestartAudio(); Log(ok ? L"✔ Аудиослужбы перезапущены" : L"✗ Не удалось перезапустить аудиослужбы"); }); break;
    case TA_CLIPBOARD: if (OpenClipboard(g_hwnd)) { EmptyClipboard(); CloseClipboard(); ShowToast(L"Буфер обмена очищен"); Log(L"Буфер обмена очищен"); } break;

    case TA_FLUSH: RunConsole(L"ipconfig /flushdns & arp -d * & nbtstat -R & ipconfig /release & ipconfig /renew & echo. & echo Готово."); Log(L"Сброс DNS и обновление IP в отдельном окне"); break;
    case TA_WIFIPW: StartTask(L"Читаю сохранённые сети Wi-Fi…", [] {
            int n = 0; std::wstring p = ExportWifiPasswords(n);
            if (p.empty()) Log(L"Сохранённых сетей Wi-Fi нет (или на ПК нет Wi-Fi адаптера)");
            else { Log(Fmt(L"✔ Найдено сетей Wi-Fi: %d", n)); OpenTarget(L"notepad.exe", L"\"" + p + L"\""); }
        }); break;
    case TA_WIFIREP: StartTask(L"Создаю отчёт о Wi-Fi…", [] {
            RunHidden(L"netsh.exe wlan show wlanreport", nullptr, 120000);
            OpenWhenReady(ExpandEnv(L"%ProgramData%\\Microsoft\\Windows\\WlanReport\\wlan-report-latest.html"), L"Отчёт о Wi-Fi");
        }); break;
    case TA_FIREWALL: Confirm(L"Сбросить брандмауэр?", L"Все свои правила брандмауэра (разрешения для игр и программ) удалятся, Windows спросит разрешение заново при первом запуске.", L"Сбросить", [] {
            StartTask(L"Сброс брандмауэра…", [] { DWORD c = RunHidden(L"netsh.exe advfirewall reset"); Log(c == 0 ? L"✔ Брандмауэр сброшен к стандартным правилам" : L"✗ Не удалось сбросить брандмауэр"); });
        }, true); break;
    case TA_HOSTS: OpenTarget(L"notepad.exe", ExpandEnv(L"%WINDIR%\\System32\\drivers\\etc\\hosts")); break;

    case TA_CHKDSK: RunConsole(L"chkdsk %SystemDrive% /scan"); Log(L"Запущена проверка диска в отдельном окне"); break;
    case TA_ICONS: StartTask(L"Пересоздаю кэш значков…", [] { RebuildIconCache(); Log(L"✔ Кэш значков пересоздан"); }); break;
    case TA_FONTCACHE: StartTask(L"Пересоздаю кэш шрифтов…", [] {
            RunHidden(L"cmd.exe /c net stop FontCache /y & del /f /q \"%WINDIR%\\ServiceProfiles\\LocalService\\AppData\\Local\\FontCache\\*\" & del /f /q \"%WINDIR%\\System32\\FNTCACHE.DAT\" & net start FontCache", nullptr, 60000);
            Log(L"✔ Кэш шрифтов пересоздан — полностью применится после перезагрузки"); g_needReboot = true;
        }); break;
    case TA_WSRESET: OpenTarget(L"wsreset.exe"); Log(L"Запущен сброс Microsoft Store"); break;
    case TA_WUREPAIR: Confirm(L"Починить Windows Update?", L"Службы обновлений будут остановлены, кэш загрузок и catroot2 переименованы, затем службы запустятся снова. История обновлений в «Параметрах» очистится.", L"Починить", [] {
            RunConsole(L"net stop wuauserv /y & net stop bits /y & net stop cryptsvc /y & net stop msiserver /y & "
                       L"rd /s /q %WINDIR%\\SoftwareDistribution.old 2>nul & rd /s /q %WINDIR%\\System32\\catroot2.old 2>nul & "
                       L"ren %WINDIR%\\SoftwareDistribution SoftwareDistribution.old & ren %WINDIR%\\System32\\catroot2 catroot2.old & "
                       L"net start cryptsvc & net start bits & net start wuauserv & net start msiserver & echo. & echo Готово. Проверьте обновления в Параметрах.");
            Log(L"Запущено восстановление Windows Update в отдельном окне");
        }); break;
    case TA_MEMTEST: OpenTarget(L"mdsched.exe"); break;
    case TA_PROBLEMDEV: RunConsole(L"pnputil /enum-devices /problem & echo. & echo Если список пуст — проблемных устройств нет."); break;
    case TA_RELIAB: OpenTarget(L"perfmon.exe", L"/rel"); break;

    case TA_BATTERY: StartTask(L"Создаю отчёт о батарее…", [] {
            std::wstring p = ExpandEnv(L"%TEMP%\\FullOptimizer-battery.html"); DeleteFileW(p.c_str());
            RunHidden(L"powercfg.exe /batteryreport /output \"" + p + L"\"", nullptr, 60000);
            OpenWhenReady(p, L"Отчёт о батарее");
        }); break;
    case TA_ENERGY: {
        std::wstring p = ExpandEnv(L"%TEMP%\\FullOptimizer-energy.html");
        RunConsole(L"echo Анализ займёт 60 секунд... & powercfg /energy /output \"" + p + L"\" & start \"\" \"" + p + L"\"");
        break;
    }
    case TA_BIOS: Confirm(L"Перезагрузиться в BIOS?", L"Компьютер сразу перезагрузится в настройки UEFI. Сохраните открытые файлы.", L"Перезагрузить", [] {
            DWORD c = RunHidden(L"shutdown.exe /r /fw /t 0");
            if (c != 0) { Log(L"✗ Перезагрузка в UEFI не поддерживается (старый BIOS / Legacy)"); ShowToast(L"Этот ПК не поддерживает перезагрузку в UEFI", 2); }
        }, true); break;
    case TA_ADVBOOT: Confirm(L"Особые варианты загрузки?", L"Компьютер сразу перезагрузится в меню восстановления Windows. Сохраните открытые файлы.", L"Перезагрузить", [] {
            RunHidden(L"shutdown.exe /r /o /t 0");
        }, true); break;

    case TA_SYSREPORT: StartTask(L"Собираю отчёт о системе…", [] { OpenWhenReady(ExportSystemReport(), L"Отчёт о системе"); }); break;
    case TA_APPLIST: StartTask(L"Собираю список программ…", [] { int n = 0; std::wstring p = ExportInstalledApps(n); Log(Fmt(L"Программ найдено: %d", n)); OpenWhenReady(p, L"Список программ"); }); break;
    case TA_DRVBACKUP: {
        std::wstring d = DesktopPath() + L"\\Драйверы (бэкап)";
        CreateDirectoryW(d.c_str(), nullptr);
        RunConsole(L"dism /online /export-driver /destination:\"" + d + L"\" & echo. & echo Готово. Восстановить: Диспетчер устройств - Обновить драйвер - указать эту папку.");
        Log(L"Бэкап драйверов → " + d);
        break;
    }
    case TA_GODMODE: if (CreateGodMode()) { ShowToast(L"Папка «Все настройки» на рабочем столе"); Log(L"✔ Создана папка GodMode на рабочем столе"); } break;
    case TA_SHORTCUT: StartTask(L"Создаю ярлык…", [] { Log(CreateDesktopShortcut() ? L"✔ Ярлык FullOptimizer на рабочем столе" : L"✗ Не удалось создать ярлык"); }); break;
    case TA_ACTIVATION: RunConsole(L"cscript //nologo %windir%\\system32\\slmgr.vbs /xpr & cscript //nologo %windir%\\system32\\slmgr.vbs /dli"); break;
    }
}
// быстрые действия на главной — те же инструменты, что во вкладке «Инструменты»
static void HomeQuickAction(int k) {
    if (k == 0) RunTool(TA_GAMEPREP);
    else if (k == 1) RunTool(TA_RAM);
}

// ---- DNS
static std::wstring g_dnsCur;
static bool g_dnsLoaded = false;
static std::vector<int> g_dnsLat;
static std::atomic<bool> g_dnsPinging{ false };
static std::mutex g_dnsMx;
static void RefreshDns() { std::wstring c = CurrentDns(); std::lock_guard<std::mutex> lk(g_dnsMx); g_dnsCur = c; g_dnsLoaded = true; }

static bool ToolMatch(const std::wstring& hay) {
    if (g_search.empty()) return true;
    std::wstring h = LowerW(hay), q = LowerW(g_search);
    size_t pos = 0;
    while (pos < q.size()) {
        size_t e = q.find(L' ', pos); if (e == std::wstring::npos) e = q.size();
        std::wstring w = q.substr(pos, e - pos);
        if (!w.empty() && h.find(w) == std::wstring::npos) return false;
        pos = e + 1;
    }
    return true;
}

static float ChipsHeight(const std::vector<std::wstring>& labels, float x0, float x1) {
    float x = x0; int rows = 1;
    for (auto& l : labels) { float w = TextW(l, 12.5f, 600) + 28; if (x + w > x1 && x > x0) { x = x0; rows++; } x += w + 8; }
    return rows * 40.f;
}

static float DnsCard(float y) {
    if (!g_dnsLoaded) RefreshDns();
    std::wstring cur; std::vector<int> lat;
    { std::lock_guard<std::mutex> lk(g_dnsMx); cur = g_dnsCur; lat = g_dnsLat; }
    int match = DnsPresetMatch(cur);
    std::vector<std::wstring> labels;
    for (int i = 0; i < DnsPresetCount(); i++) {
        std::wstring l = DnsPresetName(i);
        if (i > 0 && i < (int)lat.size()) l += lat[i] >= 0 ? Fmt(L" · %d мс", lat[i]) : (lat[i] == -1 && !lat.empty() ? L" · нет ответа" : L"");
        labels.push_back(l);
    }
    float cx0 = X0 + 76, cx1 = X1 - 20;
    float h = 92 + ChipsHeight(labels, cx0, cx1) + 6;
    Card(Rc(X0, y, CW, h));
    FillAccent(Rc(X0 + 20, y + 20, 42, 42), 12, 0.18f);
    Text(L"\xE774", Rc(X0 + 20, y + 20, 42, 42), 18, C(ACC1), 400, AL_CENTER, true, false, F_ICON);
    Text(L"DNS-сервер", Rc(X0 + 76, y + 18, CW - 300, 24), 14.5f, C(TEXT), 600, AL_LEFT, true);
    Text(L"Сейчас: " + (cur.empty() ? std::wstring(L"не определён") : cur) + L".  Быстрый DNS ускоряет открытие сайтов и вход в игры, AdGuard режет рекламу.",
         Rc(X0 + 76, y + 44, CW - 96, 36), 12.5f, C(MUTED), 400, AL_LEFT, false, true);
    std::wstring pb = g_dnsPinging ? L"Замеряю…" : L"Замерить пинг";
    float bw = ButtonW(pb, L"\xE9D9");
    if (Button(Id(L"dnsping"), Rc(X1 - 20 - bw, y + 16, bw, 32), pb, BTN_SECONDARY, !g_dnsPinging, L"\xE9D9")) {
        g_dnsPinging = true;
        std::thread([] { auto l = DnsLatency(); { std::lock_guard<std::mutex> lk(g_dnsMx); g_dnsLat = l; } g_dnsPinging = false; if (g_hwnd) PostMessageW(g_hwnd, WM_APP_REDRAW, 0, 0); }).detach();
    }
    float x = cx0, cy = y + 88;
    for (int i = 0; i < (int)labels.size(); i++) {
        float w = TextW(labels[i], 12.5f, 600) + 28;
        if (x + w > cx1 && x > cx0) { x = cx0; cy += 40; }
        float cw;
        if (Chip(Id(L"dns", i), x, cy, labels[i], match == i && !cur.empty(), cw) && !g_busy) {
            int p = i;
            StartTask(std::wstring(L"Ставлю DNS: ") + DnsPresetName(p) + L"…", [p] {
                std::wstring err;
                if (SetDnsPreset(p, err)) Log(std::wstring(L"✔ DNS: ") + DnsPresetName(p)); else Log(L"✗ Не удалось сменить DNS: " + err);
                RefreshDns();
            });
        }
        x += w + 8;
    }
    return h;
}

// ---- таймер выключения
static int g_shutMode = 0;   // 0 — выключение, 1 — перезагрузка
static float ShutdownCard(float y) {
    static const int mins[] = { 15, 30, 60, 90, 120, 180 };
    static const wchar_t* lbl[] = { L"15 мин", L"30 мин", L"1 час", L"1.5 часа", L"2 часа", L"3 часа" };
    float h = 140;
    Card(Rc(X0, y, CW, h));
    FillAccent(Rc(X0 + 20, y + 20, 42, 42), 12, 0.18f);
    Text(L"\xE823", Rc(X0 + 20, y + 20, 42, 42), 18, C(ACC1), 400, AL_CENTER, true, false, F_ICON);
    Text(L"Таймер выключения", Rc(X0 + 76, y + 18, CW - 300, 24), 14.5f, C(TEXT), 600, AL_LEFT, true);
    bool rb = false; int left = ShutdownSecondsLeft(&rb);
    std::wstring st = left < 0 ? L"Не запущен. Удобно, если оставляете ПК качать игру на ночь."
        : Fmt(L"%s через %d:%02d:%02d", rb ? L"Перезагрузка" : L"Выключение", left / 3600, left / 60 % 60, left % 60);
    Text(st, Rc(X0 + 76, y + 44, CW - 300, 22), 12.5f, left < 0 ? C(MUTED) : C(BLUE), left < 0 ? 400 : 600, AL_LEFT, true);
    if (left >= 0) {
        animating = true;
        float bw = ButtonW(L"Отменить");
        if (Button(Id(L"shutcancel"), Rc(X1 - 20 - bw, y + 18, bw, 32), L"Отменить", BTN_DANGER)) { ScheduleShutdown(0, false); Log(L"Таймер выключения отменён"); ShowToast(L"Таймер отменён", 1); }
    } else {
        float w, x = X1 - 20;
        float w1 = TextW(L"Перезагрузка", 12.5f, 600) + 28, w0 = TextW(L"Выключение", 12.5f, 600) + 28;
        if (Chip(Id(L"shutm", 1), x - w1, y + 18, L"Перезагрузка", g_shutMode == 1, w)) g_shutMode = 1;
        if (Chip(Id(L"shutm", 0), x - w1 - 8 - w0, y + 18, L"Выключение", g_shutMode == 0, w)) g_shutMode = 0;
    }
    float x = X0 + 76;
    for (int i = 0; i < 6; i++) {
        float w;
        if (Chip(Id(L"shut", i), x, y + 86, lbl[i], false, w)) {
            bool reboot = g_shutMode == 1;
            if (ScheduleShutdown(mins[i], reboot)) { Log(std::wstring(reboot ? L"⏰ Перезагрузка через " : L"⏰ Выключение через ") + lbl[i]); ShowToast(std::wstring(L"Таймер: ") + lbl[i]); }
            else ShowToast(L"Не удалось запустить таймер", 2);
        }
        x += w + 8;
    }
    return h;
}

static void PageTools() {
    float y = PageHeader(L"Инструменты", Fmt(L"%d инструментов для ремонта, обслуживания и ускорения Windows", TOOL_N + 2));
    SearchBox(Rc(X0, y, CW, 42), L"Поиск инструмента: «звук», «wifi», «bios», «ram», «драйверы»…");
    y += 56;
    BeginScroll(Id(L"scroll", P_TOOLS), Rc(X0 - 4, y, CW + 12, Y1 - y));
    float w2 = (CW - 16) / 2, h = 124;
    uint64_t memFree = 0, memSb = 0;
    static ULONGLONG memT = 0; static uint64_t cFree = 0, cSb = 0;
    if (GetTickCount64() - memT > 1500) { memT = GetTickCount64(); MemListInfo(cFree, cSb); }
    memFree = cFree; memSb = cSb;
    bool any = false;
    for (int s = 0; s < TS_COUNT; s++) {
        bool dns = s == TS_NET && ToolMatch(L"dns днс cloudflare google quad9 adguard реклама пинг сеть"), shut = s == TS_POWER && ToolMatch(L"таймер выключение перезагрузка ночь shutdown питание");
        std::vector<int> items;
        for (int i = 0; i < TOOL_N; i++) if (TOOLS[i].sec == s && ToolMatch(std::wstring(TOOLS[i].title) + L" " + TOOLS[i].desc + L" " + TOOLS[i].keys + L" " + TOOL_SECS[s])) items.push_back(i);
        if (items.empty() && !dns && !shut) continue;
        any = true;
        Text(TOOL_SECS[s], Rc(X0 + 4, y, CW, 22), 13, C(MUTED), 600, AL_LEFT, true);
        y += 30;
        if (dns) y += DnsCard(y) + 14;
        if (shut) y += ShutdownCard(y) + 14;
        for (int k = 0; k < (int)items.size(); k++) {
            const ToolDef& t = TOOLS[items[k]];
            float x = X0 + (k % 2) * (w2 + 16), yy = y + (k / 2) * (h + 14);
            bool danger = t.kind == TK_DANGER, on = ToolOn(t.action);
            Card(Rc(x, yy, w2, h));
            FillAccent(Rc(x + 20, yy + 20, 42, 42), 12, t.kind == TK_TOGGLE && on ? 0.45f : 0.18f);
            Text(t.icon, Rc(x + 20, yy + 20, 42, 42), 18, C(danger ? 0xFF8DA0 : BLUE), 400, AL_CENTER, true, false, F_ICON);
            Text(t.title, Rc(x + 76, yy + 18, w2 - 150, 24), 14.5f, C(TEXT), 600, AL_LEFT, true);
            Text(t.desc, Rc(x + 76, yy + 44, w2 - 96, 40), 12.5f, C(MUTED), 400, AL_LEFT, false, true);
            std::wstring extra;
            if (t.action == TA_RAM && memSb) extra = L"Кэш: " + FormatSize(memSb) + L" · свободно: " + FormatSize(memFree);
            if (t.action == TA_AUTORAM && on) extra = Fmt(L"Работает · очисток: %d", AutoRamRuns());
            if (t.action == TA_TIMER) { float ms = TimerResCurrentMs(); if (ms > 0) extra = Fmt(L"Сейчас: %.2f мс", ms); }
            if (!extra.empty()) Text(extra, Rc(x + 20, yy + h - 46, w2 - 180, 28), 11.5f, C(on || t.action == TA_RAM || t.action == TA_TIMER ? BLUE : DIM), 600, AL_LEFT, true);
            if (t.kind == TK_TOGGLE) {
                if (Toggle(Id(L"tooltg", t.action), Rc(x + w2 - 20 - 46, yy + 20, 46, 26), on, !g_busy)) RunTool(t.action);
            } else {
                float bw = ButtonW(t.btn);
                if (Button(Id(L"tool", t.action), Rc(x + w2 - 20 - bw, yy + h - 50, bw, 34), t.btn, danger ? BTN_DANGER : BTN_SECONDARY, !g_busy)) RunTool(t.action);
            }
        }
        y += ((items.size() + 1) / 2) * (h + 14) + 10;
    }
    if (!any) Text(L"По запросу «" + g_search + L"» ничего не найдено", Rc(X0, y + 30, CW, 26), 15, C(MUTED), 600, AL_CENTER, true);

    // быстрые ссылки
    struct Link { const wchar_t* label; const wchar_t* target; const wchar_t* args; };
    static const Link links[] = {
        { L"Настройки графики", L"ms-settings:display-advancedgraphics", L"" }, { L"Дисплей и частота", L"ms-settings:display", L"" },
        { L"Игровой режим", L"ms-settings:gaming-gamemode", L"" }, { L"Электропитание", L"powercfg.cpl", L"" },
        { L"Диспетчер устройств", L"devmgmt.msc", L"" }, { L"Диспетчер задач", L"taskmgr.exe", L"" },
        { L"Монитор ресурсов", L"resmon.exe", L"" }, { L"Службы", L"services.msc", L"" },
        { L"Просмотр событий", L"eventvwr.msc", L"" }, { L"Конфигурация системы", L"msconfig.exe", L"" },
        { L"Редактор реестра", L"regedit.exe", L"" }, { L"Планировщик заданий", L"taskschd.msc", L"" },
        { L"Сетевые подключения", L"ncpa.cpl", L"" }, { L"Звук", L"mmsys.cpl", L"" }, { L"Мышь", L"main.cpl", L"" },
        { L"Управление дисками", L"diskmgmt.msc", L"" }, { L"Память устройства", L"ms-settings:storagesense", L"" },
        { L"Центр обновления", L"ms-settings:windowsupdate", L"" }, { L"Безопасность Windows", L"windowsdefender:", L"" },
        { L"Конфиденциальность", L"ms-settings:privacy", L"" }, { L"Панель управления", L"control.exe", L"" },
        { L"Сведения о системе", L"msinfo32.exe", L"" }, { L"Средство DirectX", L"dxdiag.exe", L"" },
        { L"Восстановление системы", L"rstrui.exe", L"" }, { L"Программы и компоненты", L"appwiz.cpl", L"" },
        { L"Компоненты Windows", L"optionalfeatures.exe", L"" }, { L"Папка автозагрузки", L"shell:startup", L"" },
        { L"Папка TEMP", L"%TEMP%", L"" }, { L"Папка программы", L"", L"" },
    };
    std::vector<int> li;
    for (int i = 0; i < (int)(sizeof links / sizeof links[0]); i++) if (ToolMatch(std::wstring(links[i].label) + L" ссылка открыть")) li.push_back(i);
    if (!li.empty()) {
        int rows = 1; { float lx = X0 + 20; for (int i : li) { float bw = ButtonW(links[i].label, nullptr, 12.5f); if (lx + bw > X1 - 20) { lx = X0 + 20; rows++; } lx += bw + 8; } }
        float lh = 46 + rows * 42 + 12;
        Card(Rc(X0, y, CW, lh));
        Text(L"Быстрые ссылки", Rc(X0 + 20, y + 16, 300, 18), 13, C(MUTED), 600, AL_LEFT, true);
        float lx = X0 + 20, ly = y + 46;
        for (int i : li) {
            float bw = ButtonW(links[i].label, nullptr, 12.5f);
            if (lx + bw > X1 - 20) { lx = X0 + 20; ly += 42; }
            if (Button(Id(L"link", i), Rc(lx, ly, bw, 34), links[i].label, BTN_SECONDARY, true, nullptr, 12.5f)) {
                if (!*links[i].target) OpenTarget(ExeDir()); else OpenTarget(ExpandEnv(links[i].target), links[i].args);
            }
            lx += bw + 8;
        }
        y += lh;
    }
    EndScroll(y);
}

// ============================================================ журнал
static void PageLog() {
    float y = PageHeader(L"Журнал", L"Всё, что программа делала в этом сеансе (новое сверху)");
    auto lines = LogSnapshot();
    R box = Rc(X0, y, CW, Y1 - y);
    Card(box);
    BeginScroll(Id(L"scroll", P_LOG), Rc(X0 + 4, y + 8, CW - 4, Y1 - y - 16));
    float ly = y + 14;
    for (size_t i = lines.size(); i-- > 0;) {
        float th = TextH(lines[i], CW - 48, 12.5f, 400, F_MONO);
        Text(lines[i], Rc(X0 + 20, ly, CW - 48, th + 2), 12.5f, C(i + 1 == lines.size() ? TEXT : 0xA8AEC0), 400, AL_LEFT, false, true, F_MONO);
        ly += th + 6;
    }
    EndScroll(ly);
}

// ============================================================ важно знать
static void PageInfo() {
    float y = PageHeader(L"Важно знать", L"Что реально влияет на FPS и задержку, а что — маркетинг");
    struct Sec { const wchar_t* title; uint32_t color; std::vector<const wchar_t*> items; };
    static const Sec secs[] = {
        { L"Что реально даёт FPS (сильнее любых твиков)", GREEN, {
            L"Свежий драйвер видеокарты с сайта NVIDIA / AMD / Intel.",
            L"XMP / EXPO в BIOS — без него память работает на базовой частоте: легко −10–20% FPS в процессорозависимых играх. Программа проверяет это на главной.",
            L"Две планки памяти вместо одной (двухканальный режим).",
            L"Монитор подключён к видеокарте, а не к материнской плате; в Windows выставлена максимальная частота обновления.",
            L"Закрытые фоновые программы: браузер с кучей вкладок, оверлеи, RGB-софт, лаунчеры.",
            L"Температуры: пыль и высохшая термопаста = троттлинг. Игры — на SSD, а не на HDD." } },
        { L"Что снижает задержку ввода", BLUE, {
            L"NVIDIA Reflex / AMD Anti-Lag в настройках игры.",
            L"Лимит FPS чуть ниже частоты монитора (например 160 при 165 Гц) + G-Sync / FreeSync.",
            L"Отключённое ускорение мыши и залипание клавиш (категория «Мышь и клавиатура»)." } },
        { L"Чего здесь нет специально — плацебо или вред", RED, {
            L"«Очистка оперативной памяти» — Windows сама управляет кэшем, очистка только замедляет.",
            L"Массовое отключение служб — ломает обновления, Bluetooth, печать, Store и античиты.",
            L"Чистка реестра — прироста ноль, риск сломать программы.",
            L"Удаление Prefetch — программы потом запускаются медленнее.",
            L"bcdedit-твики (useplatformtick, disabledynamictick) — эффект в пределах погрешности.",
            L"«Ускорители интернета» — скорость канала программой не увеличить." } },
        { L"Безопасность", YELLOW, {
            L"Перед изменениями создаётся точка восстановления (при полной оптимизации — автоматически).",
            L"Исходное значение каждого параметра сохраняется в backup.dat рядом с программой (если папка только для чтения — в C:\\ProgramData\\FullOptimizer). Не удаляйте этот файл, пока твики применены.",
            L"Выключение переключателя возвращает старое значение; «Откатить всё» возвращает всё сразу.",
            L"Проверяйте эффект сами: замерьте FPS (CapFrameX, MSI Afterburner) до и после в одной и той же сцене." } },
    };
    BeginScroll(Id(L"scroll", P_INFO), Rc(X0 - 4, y, CW + 12, Y1 - y));
    {   // о программе
        R ar = Rc(X0, y, CW, 104);
        HeroCard(ar, 16);
        Stroke(ar, C(0xFFFFFF, 0.06f), 16);
        FillBrand(Rc(X0 + 24, y + 24, 56, 56), 16);
        Text(L"\xE945", Rc(X0 + 24, y + 24, 56, 56), 26, C(0xFFFFFF), 400, AL_CENTER, true, false, F_ICON);
        Text(APP_NAME L" " APP_VERSION, Rc(X0 + 98, y + 24, CW - 360, 30), 22, C(0xFFFFFF), 800, AL_LEFT, true);
        Text(L"Создатель — " APP_AUTHOR L"  ·  github.com/Denuver", Rc(X0 + 98, y + 56, CW - 360, 24), 13.5f, C(0xDDE0F5), 500, AL_LEFT, true);
        float gw = ButtonW(L"GitHub " APP_AUTHOR, L"\xE8A7", 13.5f);
        if (Button(Id(L"github"), Rc(X1 - 24 - gw, y + 32, gw, 40), L"GitHub " APP_AUTHOR, BTN_SECONDARY, true, L"\xE8A7", 13.5f)) OpenTarget(APP_GITHUB);
        y += 104 + 14;
    }
    for (auto& s : secs) {
        float h = 54;
        for (auto it : s.items) h += TextH(it, CW - 76, 13) + 10;
        h += 8;
        Card(Rc(X0, y, CW, h));
        Circle(X0 + 26, y + 29, 5, C(s.color));
        Text(s.title, Rc(X0 + 42, y + 16, CW - 60, 26), 15.5f, C(TEXT), 700, AL_LEFT, true);
        float iy = y + 52;
        for (auto it : s.items) {
            float th = TextH(it, CW - 76, 13);
            Circle(X0 + 46, iy + 9, 2.2f, C(s.color, 0.8f));
            Text(it, Rc(X0 + 58, iy, CW - 76, th + 2), 13, C(0xC5C9D6), 400, AL_LEFT, false, true);
            iy += th + 10;
        }
        y += h + 12;
    }
    EndScroll(y);
}

// ============================================================ сканирование
static void StatCard(R r, const wchar_t* icon, const std::wstring& caption, const std::wstring& value, const std::wstring& sub, D2D1_COLOR_F valCol, int gotoPage) {
    uint64_t id = Id(L"stat", gotoPage);
    bool click = gotoPage >= 0 && Clickable(id, r);
    float hv = gotoPage >= 0 ? std::min(HoverAnim(id, r), 1.f) : 0.f;
    Card(r, hv);
    FillAccent(Rc(r.left + 18, r.top + 18, 36, 36), 10, 0.18f);
    Text(icon, Rc(r.left + 18, r.top + 18, 36, 36), 15, C(ACC1), 400, AL_CENTER, true, false, F_ICON);
    Text(caption, Rc(r.left + 64, r.top + 18, r.right - r.left - 80, 36), 13, C(MUTED), 600, AL_LEFT, true);
    Text(value, Rc(r.left + 18, r.top + 64, r.right - r.left - 36, 34), 24, valCol, 700, AL_LEFT, true);
    Text(sub, Rc(r.left + 18, r.top + 100, r.right - r.left - 36, 20), 12, C(MUTED), 400, AL_LEFT, true);
    if (click) g_page = gotoPage;
}

static void PageScanProgress(float y) {
    float frac = Anim(Id(L"scanfrac"), (float)g_scanStep / SCAN_N, 5.f);
    R card = Rc(X0, y, CW, Y1 - y);
    Card(card);
    float cx = X0 + 210, cy = y + (Y1 - y) / 2;
    Ring(cx, cy, 110, 14, frac);
    Text(Fmt(L"%d%%", (int)(frac * 100 + 0.5f)), Rc(cx - 100, cy - 34, 200, 50), 40, C(TEXT), 700, AL_CENTER, true);
    Text(L"сканирование", Rc(cx - 100, cy + 16, 200, 22), 13, C(MUTED), 500, AL_CENTER, true);
    float sx = X0 + 420, sy = cy - SCAN_N * 44 / 2.f;
    Text(L"Проверяем ваш ПК", Rc(sx, sy - 56, 500, 34), 22, C(TEXT), 700, AL_LEFT, true);
    for (int i = 0; i < SCAN_N; i++) {
        float ly = sy + i * 44;
        int cur = g_scanStep;
        bool done = i < cur, active = i == cur;
        if (done) { Circle(sx + 12, ly + 16, 12, C(0x1C3A2E)); Text(L"\xE73E", Rc(sx, ly + 4, 24, 24), 12, C(GREEN), 400, AL_CENTER, true, false, F_ICON); }
        else if (active) Spinner(sx + 12, ly + 16, 9);
        else Circle(sx + 12, ly + 16, 5, C(0x2A2F3D));
        Text(SCAN_STEPS[i], Rc(sx + 40, ly, 460, 32), 14.5f, done ? C(0xC5C9D6) : active ? C(TEXT) : C(DIM), active ? 600 : 400, AL_LEFT, true);
    }
}

static void PageScan() {
    if (g_scanning || !g_scan.done) {
        float y = PageHeader(L"Сканирование", L"Проверяем, что уже настроено, какие приложения установлены и сколько мусора");
        PageScanProgress(y);
        return;
    }
    float y = PageHeader(L"Результаты сканирования", L"Проверено " + g_scan.when);
    float w1 = ButtonW(L"Оптимизировать", L"\xE945"), w2 = ButtonW(L"Сканировать снова", L"\xE72C");
    if (Button(Id(L"scanopt"), Rc(X1 - w1, Y0 + 8, w1, 38), L"Оптимизировать", BTN_PRIMARY, !g_busy, L"\xE945")) g_page = P_HOME;
    if (Button(Id(L"rescan"), Rc(X1 - w1 - 8 - w2, Y0 + 8, w2, 38), L"Сканировать снова", BTN_SECONDARY, !g_busy, L"\xE72C")) StartScan();

    BeginScroll(Id(L"scroll", P_SCAN), Rc(X0 - 4, y, CW + 12, Y1 - y));
    int on = 0, av = 0; for (auto& t : Tweaks()) if (t.available && t.cat != CAT_APPS) { av++; if (t.applied) on++; }
    int suOn = 0; for (auto& s : g_startup) if (s.enabled) suOn++;
    int problems = 0; for (auto& t : Sys().tips) if (t.level > 0) problems++;
    float w4 = (CW - 48) / 4, sh = 132;
    StatCard(Rc(X0, y, w4, sh), L"\xE713", L"Включено твиков", Fmt(L"%d из %d", on, av), Fmt(L"%d%% настроено", av ? on * 100 / av : 0), C(TEXT), -1);
    StatCard(Rc(X0 + (w4 + 16), y, w4, sh), L"\xE74D", L"Найдено мусора", FormatSize(g_scan.junk), L"можно очистить →", C(BLUE), P_CLEAN);
    StatCard(Rc(X0 + 2 * (w4 + 16), y, w4, sh), L"\xE71D", L"Лишние приложения", g_scan.bloat.empty() ? L"нет" : std::to_wstring(g_scan.bloat.size()),
             g_scan.bloat.empty() ? L"встроенный мусор уже удалён" : L"можно удалить →", g_scan.bloat.empty() ? C(GREEN) : C(YELLOW), P_CAT0 + CAT_APPS);
    StatCard(Rc(X0 + 3 * (w4 + 16), y, w4, sh), L"\xE7E8", L"Автозагрузка", Fmt(L"%d", suOn), Fmt(L"включено из %d программ →", (int)g_startup.size()), C(TEXT), P_STARTUP);
    y += sh + 16;

    // категории
    Text(L"Состояние по категориям", Rc(X0, y, 400, 20), 13, C(MUTED), 600, AL_LEFT, true);
    y += 28;
    float w3 = (CW - 32) / 3, ch = 78;
    for (int c = 0; c < CAT_COUNT; c++) {
        int tot = 0, ap = 0;
        for (auto& t : Tweaks()) if (InCat(t, c) && t.available) { tot++; if (t.applied) ap++; }
        float x = X0 + (c % 3) * (w3 + 16), yy = y + (c / 3) * (ch + 12);
        R r = Rc(x, yy, w3, ch);
        uint64_t id = Id(L"scat", c);
        bool click = Clickable(id, r);
        float hv = std::min(HoverAnim(id, r), 1.f);
        Card(r, hv);
        Text(CategoryIcon(c), Rc(x + 18, yy + 14, 22, 24), 15, C(BLUE), 400, AL_LEFT, true, false, F_ICON);
        Text(CategoryName(c), Rc(x + 46, yy + 14, w3 - 130, 24), 14, C(TEXT), 600, AL_LEFT, true);
        bool full = tot && ap == tot;
        Text(Fmt(L"%d / %d", ap, tot), Rc(x + w3 - 98, yy + 14, 80, 24), 13, full ? C(GREEN) : C(MUTED), 700, AL_RIGHT, true);
        Progress(Rc(x + 18, yy + 50, w3 - 36, 6), tot ? (float)ap / tot : 0.f);
        if (click) g_page = c == CAT_NET ? P_NET : P_CAT0 + c;   // у «Сети» своя страница «Интернет»
    }
    y += ((CAT_COUNT + 2) / 3) * (ch + 12) + 6;

    // приложения + игры
    float wl = (CW - 16) / 2;
    float listH = 60 + std::max(1, (int)g_scan.bloat.size()) * 26.f;
    float rowH = std::max(214.f, listH);
    Card(Rc(X0, y, wl, rowH));
    Text(L"Предустановленные приложения", Rc(X0 + 20, y + 16, wl - 40, 20), 13, C(MUTED), 600, AL_LEFT, true);
    if (g_scan.bloat.empty()) {
        Text(L"\xE73E", Rc(X0 + 20, y + 50, 20, 24), 14, C(GREEN), 400, AL_LEFT, true, false, F_ICON);
        Text(L"Лишних приложений Windows не найдено — всё уже удалено.", Rc(X0 + 46, y + 50, wl - 66, 48), 13, C(0xC5C9D6), 400, AL_LEFT, false, true);
    } else {
        float ly = y + 48;
        for (auto& b : g_scan.bloat) { Circle(X0 + 26, ly + 11, 3, C(YELLOW)); Text(b, Rc(X0 + 40, ly, wl - 60, 22), 13, C(0xD5D8E2), 400, AL_LEFT, true); ly += 26; }
    }
    float gx = X0 + wl + 16;
    R gr = Rc(gx, y, wl, rowH);
    Card(gr);
    Text(L"Игры", Rc(gx + 20, y + 16, wl - 40, 20), 13, C(MUTED), 600, AL_LEFT, true);
    FillAccent(Rc(gx + 20, y + 48, 48, 48), 12, 0.2f);
    Text(L"\xE7FC", Rc(gx + 20, y + 48, 48, 48), 20, C(ACC1), 400, AL_CENTER, true, false, F_ICON);
    if (g_fn.iniFound) {
        Text(L"Fortnite найден", Rc(gx + 82, y + 48, wl - 100, 24), 15, C(TEXT), 700, AL_LEFT, true);
        Text(g_fn.mode + L" · графика: " + g_fn.quality, Rc(gx + 82, y + 72, wl - 100, 22), 12.5f, g_fn.perfMode ? C(GREEN) : C(YELLOW), 500, AL_LEFT, true);
        Text(g_fn.perfMode ? L"Режим производительности уже включён." : L"Переход на режим производительности — главный источник прироста FPS.",
             Rc(gx + 20, y + 108, wl - 40, 44), 12.5f, C(MUTED), 400, AL_LEFT, false, true);
        if (Button(Id(L"gofn"), Rc(gx + wl - 20 - 170, y + rowH - 54, 170, 38), L"Fortnite буст", BTN_PRIMARY, true, L"\xE7FC")) g_page = P_FORTNITE;
    } else {
        Text(L"Fortnite не найден", Rc(gx + 82, y + 48, wl - 100, 24), 15, C(TEXT), 700, AL_LEFT, true);
        Text(L"Запустите игру хотя бы раз, чтобы появился файл настроек.", Rc(gx + 82, y + 72, wl - 100, 40), 12.5f, C(MUTED), 400, AL_LEFT, false, true);
    }
    y += rowH + 16;

    // проблемы
    float tipsH = 52; for (auto& t : Sys().tips) tipsH += TextH(t.text, CW - 64, 13) + 16;
    Card(Rc(X0, y, CW, tipsH));
    Text(problems ? Fmt(L"Найдено проблем: %d", problems) : L"Проблем не найдено", Rc(X0 + 20, y + 16, 400, 20), 11, problems ? C(YELLOW) : C(GREEN), 700, AL_LEFT, true);
    float ty = y + 46;
    for (auto& t : Sys().tips) {
        float th = TextH(t.text, CW - 64, 13);
        D2D1_COLOR_F col = t.level == 2 ? C(YELLOW) : t.level == 1 ? C(BLUE) : C(GREEN);
        Text(t.level == 0 ? L"\xE73E" : t.level == 2 ? L"\xE7BA" : L"\xE946", Rc(X0 + 22, ty, 18, 20), 13, col, 400, AL_LEFT, true, false, F_ICON);
        Text(t.text, Rc(X0 + 48, ty, CW - 64, th + 2), 13, C(0xD5D8E2), 400, AL_LEFT, false, true);
        ty += th + 16;
    }
    y += tipsH;
    EndScroll(y);
}

// ============================================================ режим матча: карточка на страницах игр
static float MatchCard(float y) {
    std::wstring game = MatchGame(); int low = MatchLowered();
    std::wstring d = !game.empty() ? Fmt(L"Сейчас запущена %s: приоритет понижен у фоновых процессов — %d. Вернётся, когда вы выйдете из игры.", game.c_str(), low)
                                   : L"Пока запущена игра из списка, браузеры, лаунчеры, Wallpaper Engine, облака и торренты получают пониженный приоритет, чтобы не отбирать процессор у игры. Discord, OBS и саму игру не трогаем. Работает, пока открыт FullOptimizer; после выхода из игры всё возвращается.";
    float dh = TextH(d, CW - 170, 12.5f), h = 48 + dh + 16;
    Card(Rc(X0, y, CW, h));
    Text(L"\xE7C8", Rc(X0 + 20, y + 14, 24, 24), 18, C(game.empty() ? BLUE : GREEN), 400, AL_LEFT, true, false, F_ICON);
    Text(L"Режим матча", Rc(X0 + 54, y + 14, 300, 24), 15, C(TEXT), 700, AL_LEFT, true);
    Text(d, Rc(X0 + 54, y + 42, CW - 170, dh + 4), 12.5f, C(MUTED), 400, AL_LEFT, false, true);
    if (Toggle(Id(L"matchmode"), Rc(X0 + CW - 20 - 48, y + (h - 26) / 2, 48, 26), MatchModeOn(), true)) {
        bool on = !MatchModeOn();
        SetMatchMode(on); SaveToolOpt(L"MatchMode", on);
        Log(on ? L"🎮 Режим матча включён" : L"🎮 Режим матча выключен, приоритеты возвращены");
        ShowToast(on ? L"Режим матча включён" : L"Режим матча выключен", 1);
    }
    return y + h + 16;
}

// ============================================================ игровой буст
static const wchar_t* GameCfgText(int cfg) {
    switch (cfg) {
    case GCFG_CS2: return L"Низкие шейдеры, тени, текстуры, частицы и окклюзия, без MSAA и VSync, NVIDIA Reflex включён. Динамические тени тоже станут проще. Разрешение не меняется.";
    case GCFG_APEX: return L"Без VSync, сглаживания, теней, SSAO и объёмного света, упрощённые частицы. Разрешение и FOV не меняются.";
    case GCFG_MINECRAFT: return L"Быстрая графика, без VSync, теней сущностей, облаков и сглаживания освещения, лимит 260 FPS, дальность прорисовки не больше 8 чанков.";
    case GCFG_GTA5: return L"Минимальные тени, отражения, трава, частицы, вода и шейдеры, без MSAA, TXAA, тесселяции, глубины резкости и VSync. Разрешение, текстуры и плотность населения не меняются.";
    case GCFG_ROCKET: return L"Без динамических теней, окклюзии, свечения (Bloom), размытия, глубины резкости и VSync. Разрешение и лимит FPS не меняются.";
    case GCFG_LOL: return L"Минимальные тени, эффекты и окружение, без VSync. Разрешение и качество персонажей не меняются. Клиент Riot может вернуть свои настройки — тогда примените ещё раз.";
    case GCFG_UE: return L"Стандартные уровни качества Unreal Engine ставятся на минимум (дальность и текстуры — «средне»), размытие и VSync выключаются. Это те же параметры, что в меню игры; если значение уже ниже, оно не меняется. Разрешение не трогаем.";
    }
    return L"";
}
// ============================================================ параметры запуска игр Steam
static std::map<std::wstring, std::wstring> g_steamOpts;   // appid → параметры запуска
static std::mutex g_steamMx;
static std::atomic<int> g_steamOptsState{ 0 };            // 0 — не читали, 1 — читаем, 2 — готово
static void LoadSteamOpts() {
    if (g_steamOptsState == 1) return;
    g_steamOptsState = 1;
    std::thread([] {
        auto m = SteamLaunchAll();
        { std::lock_guard<std::mutex> lk(g_steamMx); g_steamOpts = m; }
        g_steamOptsState = 2;
        if (g_hwnd) PostMessageW(g_hwnd, WM_APP_REDRAW, 0, 0);
    }).detach();
}
static std::wstring SteamOptsOf(const std::wstring& appid) {
    std::lock_guard<std::mutex> lk(g_steamMx);
    auto it = g_steamOpts.find(appid);
    return it == g_steamOpts.end() ? L"" : it->second;
}

// заготовки: для известных игр — проверенные наборы; для любой игры — общие
struct LaunchPreset { const wchar_t* appid; const wchar_t* name; const wchar_t* opts; };
static const LaunchPreset LAUNCH_PRESETS[] = {
    { L"730", L"CS2: максимум FPS", L"-high -nojoy +fps_max 0" },
    { L"730", L"CS2: для стрима (OBS)", L"-high -nojoy +fps_max 0 -allow_third_party_software" },
    { L"730", L"CS2: Vulkan", L"-vulkan -high -nojoy +fps_max 0" },
    { L"570", L"Dota 2: быстрый старт", L"-novid -nojoy -high -map dota" },
    { L"570", L"Dota 2: Vulkan", L"-vulkan -novid -nojoy -high" },
    { L"440", L"TF2: максимум FPS", L"-novid -nojoy -high +fps_max 0" },
    { L"1172470", L"Apex: без заставок", L"-novid -dev +fps_max 0" },
    { L"4000", L"Garry's Mod: быстрее", L"-novid -nojoy -high" },
    { L"550", L"Left 4 Dead 2: быстрее", L"-novid -nojoy -high" },
    { L"", L"Без заставки и геймпада", L"-novid -nojoy" },
    { L"", L"Высокий приоритет", L"-high" },
    { L"", L"Окно без рамки", L"-windowed -noborder" },
};
// отдельные параметры: включаются и выключаются кнопками; в одной группе — только один (DirectX/Vulkan, экран)
struct LaunchTok { const wchar_t* tok; const wchar_t* label; int group; };
static const LaunchTok LAUNCH_TOKS[] = {
    { L"-high", L"Высокий приоритет", 0 }, { L"-novid", L"Без заставки", 0 }, { L"-nojoy", L"Без геймпада", 0 },
    { L"+fps_max 0", L"Без лимита FPS", 0 }, { L"-fullscreen", L"Полный экран", 1 }, { L"-windowed -noborder", L"Окно без рамки", 1 },
    { L"-dx11", L"DirectX 11", 2 }, { L"-dx12", L"DirectX 12", 2 }, { L"-vulkan", L"Vulkan", 2 }, { L"-console", L"Консоль", 0 },
};
static std::wstring NormSpaces(const std::wstring& s) {
    std::wstring r; bool sp = false;
    for (wchar_t c : s) { if (c == L' ' || c == L'\t') sp = !r.empty(); else { if (sp) r += L' '; sp = false; r += c; } }
    return r;
}
static bool HasTok(const std::wstring& text, const std::wstring& tok) { return (L" " + NormSpaces(text) + L" ").find(L" " + tok + L" ") != std::wstring::npos; }
static std::wstring RemoveTok(const std::wstring& text, const std::wstring& tok) {
    std::wstring t = L" " + NormSpaces(text) + L" ", k = L" " + tok + L" ";
    for (size_t p; (p = t.find(k)) != std::wstring::npos;) t.replace(p, k.size(), L" ");
    return NormSpaces(t);
}

struct LaunchDlg { bool open = false; std::wstring appid, game, text; int shown = 0; };
static LaunchDlg g_lo;
static void OpenLaunchDlg(const GameInfo& g) {
    g_lo.open = true; g_lo.appid = g.key.substr(6); g_lo.game = g.name; g_lo.text = SteamOptsOf(g_lo.appid); g_lo.shown++;
}
static void SaveLaunchOptions() {
    std::wstring appid = g_lo.appid, game = g_lo.game, opts = NormSpaces(g_lo.text);
    g_lo.open = false;
    auto run = [appid, game, opts] {
        StartTask(L"Параметры запуска: " + game, [appid, game, opts] {
            bool was = SteamRunning();
            if (was) {
                SetBusyText(L"Закрываю Steam…");
                if (!SteamShutdown(30000)) { Log(L"✗ Steam не закрылся — параметры запуска не сохранены"); return; }
                Sleep(1500);   // Steam дописывает свои файлы уже после выхода окна
            }
            std::wstring err;
            if (SteamLaunchSet(appid, opts, err)) Log(opts.empty() ? L"✔ Параметры запуска убраны: " + game : L"✔ Параметры запуска " + game + L": " + opts);
            else Log(L"✗ " + game + L": " + err);
            { auto m = SteamLaunchAll(); std::lock_guard<std::mutex> lk(g_steamMx); g_steamOpts = m; }
            if (was) { SetBusyText(L"Запускаю Steam…"); SteamStartAsUser(); }
        });
    };
    if (SteamRunning())
        Confirm(L"Закрыть Steam?", L"Steam хранит параметры запуска у себя и перезаписывает их при выходе. FullOptimizer закроет Steam, сохранит параметры и запустит Steam снова. Запущенные игры Steam тоже закроются.",
                L"Закрыть Steam и сохранить", run);
    else run();
}
static void DrawLaunchDlg() {
    if (!g_lo.open) return;
    float a = AnimFrom(Id(L"loin", g_lo.shown), 0.f, 1.f, 18.f);
    Fill(Rc(0, 0, W, H), C(0x05060A, 0.55f * a));
    std::vector<const LaunchPreset*> pres;
    for (auto& p : LAUNCH_PRESETS) if (!*p.appid || g_lo.appid == p.appid) pres.push_back(&p);
    float pw = std::min(720.f, W - 80), px = (W - pw) / 2, iw = pw - 48;
    int prow = (int)((pres.size() + 2) / 3), trow = (int)((sizeof LAUNCH_TOKS / sizeof *LAUNCH_TOKS + 4) / 5);
    float ph = 24 + 30 + 20 + 16 + 46 + 20 + 26 + prow * 42 + 14 + 26 + trow * 42 + 10 + 40 + 16 + 44 + 24;
    float py = std::max(30.f, (H - ph) / 2) + (1 - a) * 14;
    R pr = Rc(px, py, pw, ph);
    if (in.pressed && !Hit(pr)) { g_lo.open = false; return; }   // щелчок мимо — закрыть
    Fill(pr, C(CARD), 16); Stroke(pr, Mix(C(BORDER), C(ACC1), 0.5f), 16, 1.5f);
    float x = px + 24, y = py + 24;
    Text(L"Параметры запуска", Rc(x, y, iw, 30), 19, C(TEXT), 700, AL_LEFT, true);
    y += 30;
    Text(g_lo.game + L"  ·  Steam", Rc(x, y, iw, 20), 12.5f, C(MUTED), 500, AL_LEFT, true);
    y += 20 + 16;
    {   // поле ввода: печатать можно сразу; Ctrl+Backspace — очистить
        R f = Rc(x, y, iw, 46);
        Fill(f, C(BG), 10); Stroke(f, Mix(C(BORDER), C(ACC1), 0.6f), 10, 1.5f);
        bool empty = g_lo.text.empty();
        std::wstring shown = empty ? L"например: -high -novid +fps_max 0" : g_lo.text;
        float tw = empty ? 0.f : TextW(g_lo.text, 14, 500, F_MONO);   // тем же шрифтом, что и сам текст, иначе курсор уезжает
        float maxW = iw - 32, sx = tw > maxW ? maxW - tw : 0.f;   // длинная строка — показываем хвост
        PushClip(Rc(f.left + 14, f.top, iw - 28, 46));
        Text(shown, Rc(f.left + 14 + sx, f.top, std::max(iw, tw + 40), 46), 14, C(empty ? DIM : TEXT), 500, AL_LEFT, true, false, F_MONO);
        if ((GetTickCount64() / 530) % 2 == 0) Fill(Rc(f.left + 15 + sx + tw, f.top + 13, 1.6f, 20), C(TEXT, 0.9f));
        PopClip();
        animating = true;
        y += 46 + 20;
    }
    Text(L"Заготовки — заменят строку", Rc(x, y, iw, 18), 12.5f, C(MUTED), 600, AL_LEFT, true);
    y += 26;
    {
        float cw = (iw - 2 * 8) / 3;
        for (size_t k = 0; k < pres.size(); k++) {
            R r = Rc(x + (k % 3) * (cw + 8), y + (k / 3) * 42, cw, 34);
            uint64_t id = Id(L"lopre", (int)k);
            bool c = Clickable(id, r);
            float hv = std::min(HoverAnim(id, r), 1.f);
            bool cur = NormSpaces(g_lo.text) == pres[k]->opts;
            Fill(r, cur ? Mix(C(CARD2), C(ACC1), 0.35f) : Mix(C(CARD2), Mix(C(CARD2), C(0xFFFFFF), 0.06f), hv), 9);
            Stroke(r, cur ? C(ACC1) : C(BORDER), 9);
            Text(pres[k]->name, r, 12, C(TEXT), 600, AL_CENTER, true);
            if (c) g_lo.text = pres[k]->opts;
        }
        y += prow * 42 + 14;
    }
    Text(L"Отдельные параметры — включить или убрать", Rc(x, y, iw, 18), 12.5f, C(MUTED), 600, AL_LEFT, true);
    y += 26;
    {
        const int N = (int)(sizeof LAUNCH_TOKS / sizeof *LAUNCH_TOKS);
        float cw = (iw - 4 * 8) / 5;
        for (int k = 0; k < N; k++) {
            const LaunchTok& t = LAUNCH_TOKS[k];
            R r = Rc(x + (k % 5) * (cw + 8), y + (k / 5) * 42, cw, 34);
            uint64_t id = Id(L"lotok", k);
            bool c = Clickable(id, r);
            float hv = std::min(HoverAnim(id, r), 1.f);
            bool on = HasTok(g_lo.text, t.tok);
            float s = Anim(id ^ 0x91ull, on ? 1.f : 0.f, 16.f);
            Fill(r, Mix(C(CARD2), Mix(C(CARD2), C(0xFFFFFF), 0.06f), hv), 9);
            if (s > 0.01f) FillAccent(r, 9, s);
            Text(t.label, Rc(r.left, r.top + 3, cw, 16), 11.5f, Mix(C(TEXT), OnAccent(), s), 600, AL_CENTER, true);
            Text(t.tok, Rc(r.left, r.top + 18, cw, 14), 9.5f, Mix(C(DIM), OnAccent(0.8f), s), 500, AL_CENTER, true, false, F_MONO);
            if (c) {
                std::wstring txt = g_lo.text;
                if (on) txt = RemoveTok(txt, t.tok);
                else {
                    if (t.group) for (auto& o : LAUNCH_TOKS) if (o.group == t.group) txt = RemoveTok(txt, o.tok);   // DirectX/Vulkan, экран — что-то одно
                    txt = NormSpaces(txt + L" " + t.tok);
                }
                g_lo.text = txt;
            }
        }
        y += trow * 42 + 10;
    }
    Text(L"Многие параметры понимают только игры Valve и других студий на движке Source (CS2, Dota 2, TF2, Apex). Незнакомый параметр игра просто пропустит.",
         Rc(x, y, iw, 40), 11.5f, C(MUTED), 400, AL_LEFT, false, true);
    y += 40 + 16;
    float bw = 200;
    if (Button(Id(L"losave"), Rc(px + pw - 24 - bw, y, bw, 44), L"Сохранить", BTN_PRIMARY, !g_busy, L"\xE74E", 14)) SaveLaunchOptions();
    if (Button(Id(L"locancel"), Rc(px + pw - 24 - bw - 10 - 130, y, 130, 44), L"Отмена", BTN_SECONDARY, true, nullptr, 13)) g_lo.open = false;
    if (Button(Id(L"loclear"), Rc(x, y, 150, 44), L"Очистить", BTN_GHOST, true, L"\xE894", 13)) g_lo.text.clear();
}

static void PageGames() {
    float y = PageHeader(L"Игровой буст", L"Найденные игры: высокий приоритет, мощная видеокарта и графика «Максимум FPS»");
    int boosted = 0, boostable = 0;
    for (size_t i = 0; i < g_games.size(); i++) if (!g_games[i].exe.empty()) { boostable++; if (g_gameBoost[i]) boosted++; }
    float w1 = ButtonW(L"Буст для всех игр", L"\xE945");
    if (Button(Id(L"boostall"), Rc(X1 - w1, Y0 + 8, w1, 38), L"Буст для всех игр", BTN_PRIMARY, boosted < boostable && !g_busy, L"\xE945")) {
        std::vector<int> idx;
        for (size_t i = 0; i < g_games.size(); i++) if (!g_games[i].exe.empty() && !g_gameBoost[i]) {
            GameBoostTweak(g_games[i]);
            for (int k = 0; k < (int)GameTweaks().size(); k++) if (GameTweaks()[k].id == L"game." + g_games[i].key) idx.push_back(k);
        }
        StartTask(L"Игровой буст…", [idx] {
            g_progTot = (int)idx.size();
            for (int k : idx) { auto& t = GameTweaks()[k]; SetBusyText(t.title); ApplyTweak(t); g_progCur++; }
            Log(Fmt(L"✔ Игровой буст включён для игр: %d", (int)idx.size()));
        });
    }
    float w2 = ButtonW(L"Добавить игру", L"\xE710");
    if (Button(Id(L"gameadd"), Rc(X1 - w1 - 8 - w2, Y0 + 8, w2, 38), L"Добавить игру", BTN_SECONDARY, !g_busy, L"\xE710")) {
        std::wstring exe = PickGameExe(g_hwnd), err;
        if (!exe.empty()) {
            if (AddCustomGame(exe, err)) StartTask(L"Добавляю игру…", [exe] { FindGamesWork(); Log(L"✔ Игра добавлена: " + exe.substr(exe.find_last_of(L'\\') + 1)); });
            else ShowToast(err, 2);
        }
    }
    if (Button(Id(L"gamesrescan"), Rc(X1 - w1 - w2 - 16 - 42, Y0 + 8, 42, 38), L"", BTN_GHOST, !g_busy, L"\xE72C"))
        StartTask(L"Ищу игры…", [] { FindGamesWork(); std::lock_guard<std::mutex> lk(g_pendMx); Log(Fmt(L"🔍 Найдено игр: %d", (int)g_pendGames.size())); });

    BeginScroll(Id(L"scroll", P_GAMES), Rc(X0 - 4, y, CW + 12, Y1 - y));
    {
        const wchar_t* note = L"Буст для игры = высокий приоритет процессора (игра получает CPU раньше фоновых программ) + режим «Высокая производительность» в настройках графики Windows — на ноутбуках игра гарантированно пойдёт на мощной видеокарте. Графический профиль меняет настройки в файлах самой игры, ваш файл сохраняется в копию.";
        float nh = TextH(note, CW - 76, 12.5f) + 28;
        Fill(Rc(X0, y, CW, nh), C(CARD2), 14); Stroke(Rc(X0, y, CW, nh), C(BORDER), 14);
        Text(L"\xE946", Rc(X0 + 20, y + 14, 20, 20), 15, C(BLUE), 400, AL_LEFT, true, false, F_ICON);
        Text(note, Rc(X0 + 52, y + 14, CW - 76, nh), 12.5f, C(0xD5D8E2), 400, AL_LEFT, false, true);
        y += nh + 16;
    }
    y = MatchCard(y);
    if (g_games.empty()) {
        Text(L"\xE7FC", Rc(X0, y + 20, CW, 50), 40, C(DIM), 400, AL_CENTER, true, false, F_ICON);
        Text(g_scanning ? L"Ищем игры…" : L"Игры не найдены", Rc(X0, y + 76, CW, 28), 17, C(TEXT), 700, AL_CENTER, true);
        Text(Fmt(L"Ищем в Steam (%d известных игр и любые на Unity и Unreal Engine), Epic Games, Riot, Battle.net, EA, Ubisoft, GOG, HoYoPlay, а также Roblox, Tarkov и Minecraft. Если вашей игры нет — нажмите «Добавить игру».", SteamCatalogCount()),
             Rc(X0 + 60, y + 108, CW - 120, 44), 13, C(MUTED), 400, AL_CENTER, false, true);
        EndScroll(y + 170);
        return;
    }
    int cols = std::max(1, std::min(3, (int)((CW + 16) / 380)));
    float cw = (CW - (cols - 1) * 16) / cols, ch = 212;   // третья строка — параметры запуска Steam
    for (int i = 0; i < (int)g_games.size(); i++) {
        const GameInfo& g = g_games[i];
        float x = X0 + (i % cols) * (cw + 16), yy = y + (i / cols) * (ch + 16);
        R r = Rc(x, yy, cw, ch);
        float hv = std::min(HoverAnim(Id(L"gamecard", i), r), 1.f);
        Card(r, hv * 0.6f);
        // плитка с инициалами игры
        std::wstring ini; for (wchar_t c : g.name) if (iswalnum(c) && (ini.empty() || ini.size() < 2)) { if (ini.empty() || iswupper(c) || iswdigit(c)) ini += c; }
        FillAccent(Rc(x + 20, yy + 20, 52, 52), 14);
        Text(ini, Rc(x + 20, yy + 20, 52, 52), 18, OnAccent(), 800, AL_CENTER, true);
        Text(g.name, Rc(x + 86, yy + 20, cw - 106 - (g.custom ? 40 : 0), 26), 16, C(TEXT), 700, AL_LEFT, true);
        if (g.custom && Button(Id(L"gamedel", i), Rc(x + cw - 20 - 34, yy + 18, 34, 30), L"", BTN_GHOST, !g_busy, L"\xE74D", 12.5f)) {
            GameInfo gi = g; bool boosted1 = g_gameBoost[i] != 0, cfg1 = g_gameCfg[i] == 2;
            Confirm(L"Убрать «" + g.name + L"» из списка?", L"Сама игра не удаляется. Буст и графический профиль этой игры, если включены, вернутся к исходным настройкам.", L"Убрать", [gi, boosted1, cfg1] {
                Tweak& t = GameBoostTweak(gi);
                StartTask(L"Убираю игру…", [gi, boosted1, cfg1, &t] {
                    std::wstring err;
                    if (cfg1 && !GameCfgRestore(gi, err)) { Log(L"✗ " + gi.name + L": " + err); return; }
                    if (boosted1) RevertTweak(t);
                    RemoveCustomGame(gi.exe); FindGamesWork();
                    Log(L"✔ Игра убрана из списка: " + gi.name);
                });
            });
        }
        std::wstring exeName = g.exe.empty() ? L"" : g.exe.substr(g.exe.find_last_of(L'\\') + 1);
        Text(g.source + (exeName.empty() ? L"" : L"  ·  " + exeName), Rc(x + 86, yy + 46, cw - 106, 20), 12, C(DIM), 400, AL_LEFT, true);
        LineH(x + 20, x + cw - 20, yy + 88, C(BORDER));
        // строка 1: буст
        if (!g.exe.empty()) {
            Text(L"Буст", Rc(x + 20, yy + 96, 120, 30), 14, C(TEXT), 600, AL_LEFT, true);
            Text(L"приоритет CPU + мощная видеокарта", Rc(x + 70, yy + 96, cw - 160, 30), 11.5f, C(MUTED), 400, AL_LEFT, true);
            uint64_t tid = Id(L"gboost", i);
            R tr = Rc(x + cw - 20 - 48, yy + 98, 48, 26);
            if (Toggle(tid, tr, g_gameBoost[i] != 0, !g_busy)) {
                Tweak& t = GameBoostTweak(g);
                int k = 0; for (; k < (int)GameTweaks().size(); k++) if (&GameTweaks()[k] == &t) break;
                bool on = !g_gameBoost[i];
                g_gameBoost[i] = on;
                std::wstring nm = g.name;
                StartTask((on ? L"Буст: " : L"Отключаю буст: ") + nm, [k, on, nm] {
                    if (on) ApplyTweak(GameTweaks()[k]); else RevertTweak(GameTweaks()[k]);
                    Log((on ? L"✔ Буст включён: " : L"✔ Буст выключен: ") + nm);
                });
            }
        } else Text(g.cfg == GCFG_MINECRAFT ? L"Буст недоступен: у Java-версии общий процесс javaw.exe"
                                            : L"Не найдена папка игры — нажмите «Добавить игру» и укажите её exe",
                    Rc(x + 20, yy + 96, cw - 40, 30), 12, C(DIM), 400, AL_LEFT, true);
        // строка 2: графика
        float ry = yy + 132;
        if (g.cfg == GCFG_FORTNITE) {
            Text(L"Графика", Rc(x + 20, ry, 120, 28), 14, C(TEXT), 600, AL_LEFT, true);
            float bw = ButtonW(L"Fortnite буст", L"\xE72A", 12.5f);
            if (Button(Id(L"gfn", i), Rc(x + cw - 20 - bw, ry, bw, 30), L"Fortnite буст", BTN_SECONDARY, true, L"\xE72A", 12.5f)) g_page = P_FORTNITE;
        } else if (g.cfg == GCFG_VALORANT) {
            Text(L"Графика и Vanguard", Rc(x + 20, ry, 200, 28), 14, C(TEXT), 600, AL_LEFT, true);
            float bw = ButtonW(L"Valorant буст", L"\xE72A", 12.5f);
            if (Button(Id(L"gvl", i), Rc(x + cw - 20 - bw, ry, bw, 30), L"Valorant буст", BTN_SECONDARY, true, L"\xE72A", 12.5f)) g_page = P_VALORANT;
        } else if (g.cfg == GCFG_UE && !g_gameCfg[i]) {
            Text(L"Графику настройте в игре: стандартного файла Unreal Engine нет", Rc(x + 20, ry, cw - 40, 28), 12, C(DIM), 400, AL_LEFT, true);
        } else if (g.cfg != GCFG_NONE) {
            bool avail = g_gameCfg[i] != 0, applied = g_gameCfg[i] == 2;
            Text(L"Графика «Максимум FPS»", Rc(x + 20, ry, cw - 200, 28), 14, C(TEXT), 600, AL_LEFT, true);
            if (!avail) Text(L"запустите игру один раз", Rc(x + cw - 220, ry, 200, 28), 12, C(DIM), 400, AL_RIGHT, true);
            else if (applied) {
                if (Button(Id(L"gcfgrev", i), Rc(x + cw - 20 - 120, ry, 120, 30), L"Вернуть", BTN_GHOST, !g_busy, L"\xE7A7", 12.5f)) {
                    std::wstring err;
                    if (GameCfgRestore(g, err)) { g_gameCfg[i] = 1; Log(L"↺ Настройки графики восстановлены: " + g.name); ShowToast(L"Графика " + g.name + L" восстановлена"); }
                    else ShowToast(err, 2);
                }
                Badge(x + cw - 20 - 120 - 10 - TextW(L"применено", 11, 600) - 14, ry + 5, L"применено", C(0x6FE3B0), C(0x16352A));
            } else if (Button(Id(L"gcfg", i), Rc(x + cw - 20 - 120, ry, 120, 30), L"Применить", BTN_PRIMARY, !g_busy, L"\xE945", 12.5f)) {
                GameInfo gi = g;
                Confirm(L"Графика «Максимум FPS» для " + g.name, std::wstring(GameCfgText(g.cfg)) + L"\n\nВаш файл настроек сохранится в копию, кнопка «Вернуть» восстановит его.",
                        L"Применить", [gi] {
                            std::wstring err;
                            if (GameCfgApply(gi, err)) { Log(L"✔ Графика «Максимум FPS»: " + gi.name); ShowToast(L"Графика «Максимум FPS» для " + gi.name + L" применена"); RefreshGames(); }
                            else ShowToast(err, 2);
                        });
            }
        } else Text(L"Графику настройте в самой игре — готового профиля для неё нет", Rc(x + 20, ry, cw - 40, 28), 12, C(DIM), 400, AL_LEFT, true);
        // строка 3: параметры запуска (только игры Steam)
        float ly = yy + 170;
        LineH(x + 20, x + cw - 20, ly - 6, C(BORDER, 0.6f));
        if (g.key.compare(0, 6, L"steam.") == 0) {
            if (g_steamOptsState == 0) LoadSteamOpts();
            std::wstring o = SteamOptsOf(g.key.substr(6));
            Text(L"Запуск", Rc(x + 20, ly, 70, 30), 14, C(TEXT), 600, AL_LEFT, true);
            Text(o.empty() ? std::wstring(L"без параметров") : o, Rc(x + 84, ly, cw - 84 - 20 - 130, 30), 11.5f, C(o.empty() ? DIM : BLUE), 500, AL_LEFT, true, false, o.empty() ? F_TEXT : F_MONO);
            if (Button(Id(L"glaunch", i), Rc(x + cw - 20 - 120, ly, 120, 30), L"Изменить", BTN_SECONDARY, !g_busy, L"\xE70F", 12.5f)) OpenLaunchDlg(g);
        } else Text(L"Параметры запуска — только у игр Steam", Rc(x + 20, ly, cw - 40, 30), 12, C(DIM), 400, AL_LEFT, true);
    }
    y += ((int)(g_games.size() + cols - 1) / cols) * (ch + 16);
    EndScroll(y);
}

static void PageFortnite() {
    float y = PageHeader(L"Fortnite буст", L"Режим производительности и настройки на максимум FPS");
    if (Button(Id(L"fnback"), Rc(X1 - 190, Y0 + 8, 190, 38), L"Все игры", BTN_GHOST, true, L"\xE72B")) g_page = P_GAMES;
    auto& f = g_fn;
    BeginScroll(Id(L"scroll", P_FORTNITE), Rc(X0 - 4, y, CW + 12, Y1 - y));
    if (!f.iniFound) {
        Card(Rc(X0, y, CW, 120));
        Text(L"Fortnite не найден", Rc(X0 + 24, y + 22, CW - 48, 28), 18, C(TEXT), 700, AL_LEFT, true);
        Text(L"Файл настроек появляется после первого запуска игры: " + f.iniPath, Rc(X0 + 24, y + 56, CW - 48, 44), 13, C(MUTED), 400, AL_LEFT, false, true);
        EndScroll(y + 120);
        return;
    }
    // --- hero: прогноз
    float heroH = f.perfMode ? 100.f : 150.f;
    R hero = Rc(X0, y, CW, heroH);
    HeroCard(hero, 18);
    Stroke(hero, C(0xFFFFFF, 0.06f), 18);
    if (!f.perfMode) {
        Text(L"×2–3", Rc(X0 + 28, y + 26, 220, 64), 52, C(0xFFFFFF), 800, AL_LEFT, true);
        Text(L"FPS — ориентир после перехода", Rc(X0 + 30, y + 92, 260, 20), 12.5f, C(0xC9CCF0), 500, AL_LEFT, true);
        Text(L"на режим производительности", Rc(X0 + 30, y + 110, 260, 20), 12.5f, C(0xC9CCF0), 500, AL_LEFT, true);
        Text(L"Сейчас Fortnite работает на " + f.mode + L" с графикой «" + f.quality + L"». Режим производительности — облегчённый рендер, сделанный Epic специально для слабых ПК и соревновательной игры: именно он даёт прирост в десятки и сотни FPS. Твики Windows добавляют ещё несколько процентов и ровнее кадры.",
             Rc(X0 + 300, y + 24, CW - 330, 110), 13, C(0xDDE0F5), 400, AL_LEFT, false, true);
    } else {
        Text(L"\xE73E", Rc(X0 + 28, y + 20, 60, 60), 40, C(GREEN), 400, AL_LEFT, true, false, F_ICON);
        Text(L"Режим производительности уже включён", Rc(X0 + 100, y + 18, CW - 130, 32), 21, C(0xFFFFFF), 700, AL_LEFT, true);
        Text(L"Дальше FPS ограничивают процессор и память. Проверьте лимит FPS и системные твики ниже.", Rc(X0 + 100, y + 54, CW - 130, 36), 13, C(0xDDE0F5), 400, AL_LEFT, false, true);
    }
    y += heroH + 16;

    // --- текущие настройки
    float wl = CW * 0.44f, wr = CW - wl - 16;
    float rowsH = 46 + 9 * 30 + 12;
    Card(Rc(X0, y, wl, rowsH));
    Text(L"Текущие настройки Fortnite", Rc(X0 + 20, y + 16, wl - 40, 20), 13, C(MUTED), 600, AL_LEFT, true);
    auto row = [&](float ry, const std::wstring& k, const std::wstring& v, bool good) {
        Text(k, Rc(X0 + 20, ry, 190, 26), 12.5f, C(MUTED), 400, AL_LEFT, true);
        Text(v, Rc(X0 + 200, ry, wl - 244, 26), 12.5f, good ? C(TEXT) : C(YELLOW), 600, AL_RIGHT, true);
        Text(good ? L"\xE73E" : L"\xE7BA", Rc(X0 + wl - 38, ry, 18, 26), 11, good ? C(GREEN) : C(YELLOW), 400, AL_LEFT, true, false, F_ICON);
    };
    float ry = y + 44;
    row(ry, L"Режим отрисовки", f.mode, f.perfMode); ry += 30;
    row(ry, L"Качество графики", f.quality, f.qualityAvg <= 0.6f); ry += 30;
    row(ry, L"Тени", f.shadow <= 0 ? L"выкл" : Fmt(L"уровень %d", f.shadow), f.shadow <= 0); ry += 30;
    row(ry, L"Nanite / трассировка лучей", (f.nanite ? std::wstring(L"Nanite вкл") : L"Nanite выкл") + (f.rayTracing ? L", RT вкл" : L""), !f.nanite && !f.rayTracing); ry += 30;
    row(ry, L"Лимит FPS", f.fpsLimit, !f.fpsCapped || f.lateGame); ry += 30;
    row(ry, L"Вертикальная синхронизация", f.vsync ? L"вкл" : L"выкл", !f.vsync); ry += 30;
    row(ry, L"Режим экрана", f.window, f.fullscreen); ry += 30;
    row(ry, L"Ускорение мыши", f.mouseAccel ? L"вкл" : L"выкл", !f.mouseAccel); ry += 30;
    row(ry, L"Разрешение", f.resolution, true);

    // --- действия
    float ax = X0 + wl + 16;
    Card(Rc(ax, y, wr, rowsH));
    Text(L"Действия", Rc(ax + 20, y + 16, wr - 40, 20), 13, C(MUTED), 600, AL_LEFT, true);
    float ay = y + 46;
    // 1 профиль
    Text(L"Профиль «Максимум FPS»", Rc(ax + 20, ay, wr - 40, 22), 14.5f, C(TEXT), 600, AL_LEFT, true);
    std::wstring d1 = L"Режим производительности, тени/эффекты/сглаживание выкл, дальность высокая (видно врагов), без VSync и лимита FPS, полный экран, без ускорения мыши, счётчик FPS. Исходный файл сохраняется в копию.";
    float h1 = TextH(d1, wr - 40, 12);
    Text(d1, Rc(ax + 20, ay + 24, wr - 40, h1 + 2), 12, C(MUTED), 400, AL_LEFT, false, true);
    ay += 24 + h1 + 10;
    std::wstring lbl = f.running ? L"Закройте Fortnite" : L"Применить профиль";
    if (Button(Id(L"fnapply"), Rc(ax + 20, ay, ButtonW(lbl, L"\xE945"), 38), lbl, BTN_PRIMARY, !f.running && !g_busy, L"\xE945")) {
        Confirm(L"Профиль «Максимум FPS» для Fortnite",
                L"В файле настроек Fortnite будут включены режим производительности и низкие настройки графики. Ваш текущий файл сохранится в копию — кнопка «Вернуть мои настройки» восстановит его.\n\nРазрешение и бинды клавиш не меняются.",
                L"Применить", [] {
                    std::wstring err;
                    if (FortniteApplyMax(err)) { Log(L"✔ Fortnite: профиль «Максимум FPS» применён. Запустите игру и проверьте FPS"); g_fn = FortniteScan(); }
                    else Log(L"✗ Fortnite: " + err);
                });
    }
    if (f.backup) {
        float bw = ButtonW(L"Вернуть мои настройки", L"\xE7A7");
        if (Button(Id(L"fnrestore"), Rc(ax + wr - 20 - bw, ay, bw, 38), L"Вернуть мои настройки", BTN_GHOST, !f.running && !g_busy, L"\xE7A7")) {
            std::wstring err;
            if (FortniteRestore(err)) { Log(L"↺ Fortnite: исходные настройки восстановлены"); g_fn = FortniteScan(); } else Log(L"✗ Fortnite: " + err);
        }
    }
    ay += 56;
    LineH(ax + 20, ax + wr - 20, ay - 8, C(BORDER));
    // 2 системные твики
    int on = 0, tot = 0; auto todo = FortniteTweakIdx(&on, &tot);
    Text(L"Системные твики для Fortnite", Rc(ax + 20, ay + 4, wr - 40, 22), 14.5f, C(TEXT), 600, AL_LEFT, true);
    Text(Fmt(L"Схема питания, приоритет игры, Game DVR, MMCSS, USB, ускорение мыши и др. Включено %d из %d.", on, tot),
         Rc(ax + 20, ay + 28, wr - 40, 36), 12, C(MUTED), 400, AL_LEFT, false, true);
    std::wstring l2 = todo.empty() ? L"Всё уже включено" : Fmt(L"Применить (%d)", (int)todo.size());
    if (Button(Id(L"fntweaks"), Rc(ax + 20, ay + 68, ButtonW(l2, L"\xE713"), 36), l2, BTN_SECONDARY, !todo.empty() && !g_busy, L"\xE713"))
        StartTask(L"Твики для Fortnite…", [todo] { ApplyList(todo, true); });
    y += rowsH + 16;

    // --- Late Game: финальные зоны
    {
        static const int CAPS[] = { 0, 120, 144, 165, 180, 240, 360 };
        static int cap = -1;
        int hz = std::max(Sys().monHz, Sys().monMaxHz);
        if (cap < 0) { cap = 120; for (int c : CAPS) if (c && c <= hz) cap = c; }
        float lw = CW * 0.56f, tw = CW - lw - 60, tx = X0 + lw + 40;
        std::wstring d = L"В финальных зонах десятки игроков, построек и эффектов собираются в одном месте. FPS там обычно упирается в процессор и память, поэтому профиль убирает всё, что их нагружает: дальность, текстуры, трава, освещение и отражения — на минимум, плюс режим производительности. Игроков и постройки рядом по-прежнему видно, вдали картинка станет беднее.";
        const wchar_t* capHint = L"Лимит FPS делает кадры ровнее: вместо скачков 240 → 110 будет стабильное число. Выберите то, которое ПК почти держит в конце матча.";
        std::vector<std::wstring> tips = {
            L"Настройки игры → Видео → 3D-модели (Meshes): «Низкое» — только в самой игре, на финальные зоны влияет заметно",
            L"Настройки игры → запись повторов (Replays): выключить все — запись нагружает процессор и диск",
            L"Epic Games Launcher → Fortnite → Параметры: снять «Текстуры высокого разрешения»",
            L"Первые матчи после обновления игры или драйвера подтормаживают: собираются шейдеры, это пройдёт" };
        if (Sys().gpu.find(L"NVIDIA") != std::wstring::npos || Sys().gpu.find(L"GeForce") != std::wstring::npos)
            tips.insert(tips.begin() + 1, L"Настройки игры → Видео → NVIDIA Reflex: «Вкл + ускорение» — меньше задержка, когда FPS проседает");
        if (Sys().ramModules == 1) tips.insert(tips.begin(), L"У вас одна планка ОЗУ. Вторая такая же включит двухканальный режим — для просадок это полезнее любых настроек");
        float dh = TextH(d, lw - 20, 12.5f), ch = TextH(capHint, lw - 20, 12), tipsH = 0;
        for (auto& t : tips) tipsH += TextH(t, tw - 20, 12.5f) + 9;
        // чипы могут не влезть в одну строку
        auto chips = [&](float cy, bool draw) {
            float cx = X0 + 20, yy = cy;
            for (int c : CAPS) {
                std::wstring l = c ? std::to_wstring(c) : std::wstring(L"Без лимита");
                float w = TextW(l, 12.5f, 600) + 28;
                if (cx + w > X0 + lw) { cx = X0 + 20; yy += 38; }
                if (draw && Chip(Id(L"fncap", c), cx, yy, l, cap == c, w)) cap = c;
                cx += w + 6;
            }
            return yy + 32;
        };
        float head = 50, chipsH = chips(0, false), leftH = head + dh + 14 + chipsH + 8 + ch + 16 + 38, cardH = std::max(leftH, head + 26 + tipsH) + 20;
        Card(Rc(X0, y, CW, cardH));
        Text(L"LATE GAME", Rc(X0 + 20, y + 14, 130, 26), 17, C(TEXT), 800, AL_LEFT, true);
        Text(L"меньше просадок в финальных зонах", Rc(X0 + 24 + TextW(L"LATE GAME", 17, 800), y + 15, lw - 140, 26), 12.5f, C(MUTED), 400, AL_LEFT, true);
        if (f.lateGame) Badge(X0 + CW - 20 - TextW(L"профиль включён", 11, 600) - 14, y + 16, L"профиль включён", C(0x6FE3B0), C(0x16352A));
        float ly = y + head;
        Text(d, Rc(X0 + 20, ly, lw - 20, dh + 4), 12.5f, C(0xD5D8E2), 400, AL_LEFT, false, true); ly += dh + 14;
        ly = chips(ly, true) + 8;
        Text(capHint, Rc(X0 + 20, ly, lw - 20, ch + 4), 12, C(MUTED), 400, AL_LEFT, false, true); ly += ch + 16;
        std::wstring lb = f.running ? L"Закройте Fortnite" : L"Включить Late Game";
        if (Button(Id(L"fnlate"), Rc(X0 + 20, ly, ButtonW(lb, L"\xE945"), 38), lb, BTN_PRIMARY, !f.running && !g_busy, L"\xE945")) {
            int c = cap;
            Confirm(L"Профиль Late Game для Fortnite",
                    L"Режим производительности, минимум дальности, текстур, травы, освещения и отражений. Лимит FPS: " + (c ? std::to_wstring(c) : std::wstring(L"без ограничения")) +
                    L".\n\nВаш файл сохранится в копию — кнопка «Вернуть мои настройки» восстановит его. Разрешение и бинды не меняются. Вернуться к обычному профилю можно кнопкой «Применить профиль».",
                    L"Включить", [c] {
                        std::wstring err;
                        if (FortniteApplyLate(c, err)) { Log(L"✔ Fortnite: профиль Late Game включён"); ShowToast(L"Профиль Late Game включён"); g_fn = FortniteScan(); }
                        else { Log(L"✗ Fortnite: " + err); ShowToast(err, 2); }
                    });
        }
        float ty = y + head;
        Text(L"Сделайте сами — программа это не меняет", Rc(tx, ty, tw, 20), 13, C(MUTED), 600, AL_LEFT, true); ty += 26;
        for (auto& t : tips) {
            float h = TextH(t, tw - 20, 12.5f);
            Circle(tx + 5, ty + 9, 3, C(BLUE));
            Text(t, Rc(tx + 20, ty, tw - 20, h + 4), 12.5f, C(0xD5D8E2), 400, AL_LEFT, false, true);
            ty += h + 9;
        }
        y += cardH + 16;
    }
    y = MatchCard(y);

    // --- откуда FPS
    struct Src { std::wstring what; const wchar_t* gain; uint32_t col; };
    const Src src[] = {
        { L"Режим производительности вместо DirectX 12", L"×2–3", GREEN },
        { L"Тени, глобальное освещение, отражения, Nanite — выкл", L"+30–60%", GREEN },
        { L"XMP/EXPO в BIOS (программа проверяет это при сканировании)", L"+10–20%", BLUE },
        { Sys().monHz > 0 ? Fmt(L"Лимит FPS и VSync выкл (с G-Sync/FreeSync лучше лимит чуть ниже %d Гц)", Sys().monHz) : std::wstring(L"Лимит FPS и VSync выкл"), L"снимает потолок", BLUE },
        { L"Твики Windows (питание, приоритеты, Game DVR)", L"+0–5%, ровнее кадры", MUTED },
        { L"«Очистка RAM», чистка реестра, «ускорители»", L"0", RED },
    };
    float sh = 50 + 6 * 34 + 10;
    Card(Rc(X0, y, CW, sh));
    Text(L"Откуда берутся FPS на самом деле", Rc(X0 + 20, y + 16, 500, 20), 13, C(MUTED), 600, AL_LEFT, true);
    float sy = y + 46;
    for (auto& s : src) {
        Circle(X0 + 26, sy + 13, 3.5f, C(s.col));
        Text(s.what, Rc(X0 + 40, sy, CW - 260, 26), 13, C(0xD5D8E2), 400, AL_LEFT, true);
        Text(s.gain, Rc(X0 + CW - 220, sy, 200, 26), 13, C(s.col), 700, AL_RIGHT, true);
        sy += 34;
    }
    y += sh;
    EndScroll(y);
}

// ============================================================ замер FPS
static std::mutex g_fpsMx;                       // g_runs, g_auto
static std::vector<FpsRun> g_runs;
static std::vector<FpsAuto> g_auto;
static bool g_fpsLoaded = false, g_fpsKey = false;
static std::atomic<bool> g_fpsStop{ false };
std::atomic<int> g_fpsPhase{ 0 };         // 0 — ничего, 1 — отсчёт, 2 — замер, 3 — автопроверка
static std::atomic<int> g_fpsCount{ 0 }, g_fpsPct{ 0 }, g_fpsLive{ 0 };
static int g_fpsTab = 0, g_fpsLen = 60;
static std::wstring g_fpsGame;                   // какую игру показываем (exe)
static std::set<std::wstring> g_autoOff = { L"perf.incthr", L"perf.dechold", L"perf.latencyhint" };   // по умолчанию — только основные;        // твики, снятые с автопроверки
static const int HK_FPS = 41;
static void FpsLoad() {
    if (g_fpsLoaded) return;
    g_fpsLoaded = true;
    { std::lock_guard<std::mutex> lk(g_fpsMx); g_runs = FpsLoadRuns(); g_auto = FpsLoadAuto(); }
    if (g_hwnd) g_fpsKey = RegisterHotKey(g_hwnd, HK_FPS, MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, VK_F8) != 0;   // действует, пока открыта программа
}
static unsigned long long NowFt() { FILETIME f; GetSystemTimeAsFileTime(&f); return ((unsigned long long)f.dwHighDateTime << 32) | f.dwLowDateTime; }
static std::wstring FtStr(unsigned long long t) { FILETIME f{ (DWORD)t, (DWORD)(t >> 32) }; SYSTEMTIME u, l; FileTimeToSystemTime(&f, &u); SystemTimeToTzSpecificLocalTime(nullptr, &u, &l); return Fmt(L"%02d.%02d %02d:%02d", l.wDay, l.wMonth, l.wHour, l.wMinute); }
// найти игру: после отсчёта она должна быть на экране. Звук — чтобы было понятно прямо из игры
static DWORD FpsPickGame(bool count, std::wstring& exe, std::wstring& title, std::wstring& err) {
    if (!FpsEngine(err)) return 0;
    if (count) { g_fpsPhase = 1; for (int k = 7; k > 0; k--) { if (g_fpsStop) { err = L"остановлено"; return 0; } g_fpsCount = k; SetBusyText(Fmt(L"Переключитесь в игру: замер через %d", k)); Sleep(1000); } }
    DWORD pid = FpsForeground(exe, title);
    if (!pid) { err = L"на экране нет игры — переключитесь в неё, пока идёт отсчёт"; return 0; }
    for (int k = 0; k < 30 && FpsNow(pid) < 5; k++) Sleep(100);
    if (FpsNow(pid) < 5) { err = title + L" не выводит кадры — откройте игру, а не меню лаунчера"; return 0; }
    return pid;
}
static void FpsStart(bool count) {
    if (g_busy) return;
    FpsLoad(); g_fpsStop = false; g_fpsPct = 0; int len = g_fpsLen; auto set = FpsTweakSet();
    StartTask(L"Замер FPS…", [count, len, set] {
        std::wstring exe, title, err; DWORD pid = FpsPickGame(count, exe, title, err); FpsRun r; bool ok = false;
        if (pid) {
            g_fpsPhase = 2; Beep(880, 120); SetBusyText(L"Замер FPS: " + title);
            ok = FpsMeasure(pid, len, r, g_fpsStop, [&](int ms) { g_fpsPct = ms / (len * 10); if (ms % 500 == 0) { g_fpsLive = (int)(FpsNow(pid) + 0.5); if (g_hwnd) PostMessageW(g_hwnd, WM_APP_REDRAW, 0, 0); } }, err, false);
        }
        g_fpsPhase = 0;
        if (ok) {
            r.exe = exe; r.title = title; r.when = NowFt(); r.boot = FpsBootId(); r.tweaks = set; r.hz = Sys().monHz;
            { std::lock_guard<std::mutex> lk(g_fpsMx); g_runs.push_back(r); FpsSaveRuns(g_runs); g_fpsGame = exe; }
            Beep(1175, 120); Beep(1568, 160);
            Log(Fmt(L"✔ %s: средний FPS %.0f, 1%% low %.0f", title.c_str(), r.avg, r.low1));
        } else { Beep(330, 300); Log(L"✗ Замер FPS: " + err); }
    });
}
static void FpsStartAuto(std::vector<int> idx) {
    FpsLoad(); g_fpsStop = false; g_fpsPct = 0;
    StartTask(L"Автопроверка твиков…", [idx] {
        std::wstring exe, title, err; DWORD pid = FpsPickGame(true, exe, title, err); int done = 0;
        if (pid) {
            g_fpsPhase = 3; Beep(880, 120);
            for (size_t k = 0; k < idx.size() && !g_fpsStop; k++) {
                SetBusyText(L"Проверяю: " + Tweaks()[idx[k]].title); FpsAuto a; err.clear();
                bool ok = FpsAutoTest(idx[k], pid, a, g_fpsStop, [&](int p) { g_fpsPct = (int)((k * 100 + p) / idx.size()); g_fpsLive = (int)(FpsNow(pid) + 0.5); if (g_hwnd) PostMessageW(g_hwnd, WM_APP_REDRAW, 0, 0); }, err, 6, 10, false);
                if (!ok) { Log(L"  " + Tweaks()[idx[k]].title + L": " + err); if (err.find(L"свёрнута") != std::wstring::npos) break; continue; }
                a.title = title; a.when = NowFt(); done++;
                std::lock_guard<std::mutex> lk(g_fpsMx); g_auto.erase(std::remove_if(g_auto.begin(), g_auto.end(), [&](const FpsAuto& x) { return x.id == a.id; }), g_auto.end()); g_auto.push_back(a); FpsSaveAuto(g_auto);
            }
        }
        g_fpsPhase = 0;
        if (done) { Beep(1175, 120); Beep(1568, 160); Log(Fmt(L"✔ Автопроверка закончена, твиков проверено: %d", done)); } else { Beep(330, 300); Log(L"✗ Автопроверка: " + err); }
    });
}
static void VerdictLook(int v, const wchar_t*& icon, uint32_t& col) { icon = v == FV_BETTER ? L"\xE73E" : v == FV_WORSE ? L"\xE711" : v == FV_MIXED ? L"\xE7BA" : L"\xE738"; col = v == FV_BETTER ? GREEN : v == FV_WORSE ? RED : v == FV_MIXED ? YELLOW : MUTED; }
static std::wstring Pct(double p) { return Fmt(p >= 0 ? L"+%.1f%%" : L"−%.1f%%", std::fabs(p)); }
static Tweak* TweakById(const std::wstring& id) { for (auto& t : Tweaks()) if (t.id == id) return &t; return nullptr; }
static int TweakIndex(const std::wstring& id) { for (int i = 0; i < (int)Tweaks().size(); i++) if (Tweaks()[i].id == id) return i; return -1; }

static float FpsRunning(float y) {   // карточка во время замера
    Card(Rc(X0, y, CW, 150));
    float f = g_fpsPhase == 1 ? (7 - g_fpsCount) / 7.f : g_fpsPct / 100.f;
    Ring(X0 + 78, y + 75, 42, 8, Anim(Id(L"fpsring"), f, 10.f));
    Text(g_fpsPhase == 1 ? std::to_wstring(g_fpsCount) : Fmt(L"%d%%", (int)g_fpsPct), Rc(X0 + 28, y + 57, 100, 36), 22, C(TEXT), 700, AL_CENTER, true);
    Text(g_fpsPhase == 1 ? L"Переключитесь в игру" : g_fpsPhase == 3 ? L"Идёт автопроверка" : L"Идёт замер", Rc(X0 + 150, y + 30, CW - 420, 30), 20, C(TEXT), 600, AL_LEFT, true);
    Text(g_fpsPhase == 1 ? L"Alt+Tab в игру. Начало и конец замера будут слышны по звуку." : g_fpsPhase == 3 ? BusyText() + Fmt(L"  ·  сейчас %d FPS. Оставайтесь на одном месте и не сворачивайте игру.", (int)g_fpsLive) : Fmt(L"Сейчас %d FPS. Играйте как обычно и не сворачивайте игру.", (int)g_fpsLive),
         Rc(X0 + 150, y + 64, CW - 420, 50), 13, C(MUTED), 400, AL_LEFT, false, true);
    if (Button(Id(L"fpsstop"), Rc(X0 + CW - 20 - 170, y + 54, 170, 42), L"Остановить", BTN_SECONDARY, !g_fpsStop, L"\xE711")) g_fpsStop = true;
    return y + 166;
}
static void FpsBar(float x, float y, float w, const wchar_t* name, const FpsDelta& d, bool capped) {
    float mx = (float)std::max(d.before, d.after); if (mx <= 0) mx = 1;
    float bw = w - 150 - 70 - 130;
    Text(name, Rc(x, y, 150, 44), 13, C(TEXT), 600, AL_LEFT, true);
    for (int k = 0; k < 2; k++) {
        double v = k ? d.after : d.before; float yy = y + 4 + k * 20; R tr = Rc(x + 150 + 44, yy + 3, bw - 44, 10);
        Text(k ? L"после" : L"до", Rc(x + 150, yy - 2, 42, 20), 11.5f, C(MUTED), 400, AL_LEFT, true);
        Fill(tr, C(TRACK), 5); R f = tr; f.right = tr.left + (tr.right - tr.left) * (float)(v / mx); Fill(f, k ? C(ACC1) : C(MUTED, 0.6f), 5);
        Text(Fmt(L"%.0f", v), Rc(x + 150 + bw + 8, yy - 3, 60, 20), 13, C(TEXT), 600, AL_LEFT, true);
    }
    uint32_t col = capped ? MUTED : d.sign > 0 ? GREEN : d.sign < 0 ? RED : MUTED;
    Text(Pct(d.pct), Rc(x + w - 130, y + 2, 130, 22), 16, C(col), 700, AL_RIGHT, true);
    Text(Fmt(L"погрешность ±%.1f%%", d.noise), Rc(x + w - 150, y + 24, 150, 18), 11.5f, C(DIM), 400, AL_RIGHT, true);
}
static float FpsCompareView(float y, const std::vector<FpsRun>& runs) {
    // игры, которые замеряли: последняя — первой
    std::vector<std::pair<std::wstring, std::wstring>> games; for (size_t i = runs.size(); i-- > 0;) { bool has = false; for (auto& g : games) if (IEq(g.first, runs[i].exe)) has = true; if (!has) games.push_back({ runs[i].exe, runs[i].title }); }
    bool known = false; for (auto& g : games) if (IEq(g.first, g_fpsGame)) known = true; if (!known) g_fpsGame = games[0].first;
    if (games.size() > 1) { float cx = X0, w = 0; for (int i = 0; i < (int)games.size() && i < 6; i++) { if (Chip(Id(L"fpsgame", i), cx, y, games[i].second, IEq(games[i].first, g_fpsGame), w)) g_fpsGame = games[i].first; cx += w + 8; if (cx > X1 - 120) break; } y += 44; }
    auto c = FpsMakeCompare(runs, g_fpsGame);
    if (!c.pair) {
        Card(Rc(X0, y, CW, 112));
        Text(Fmt(L"Замер «до» готов: средний FPS %.0f, 1%% low %.0f", c.after.avg, c.after.low1), Rc(X0 + 24, y + 20, CW - 48, 28), 18, C(TEXT), 600, AL_LEFT, true);
        Text(c.nAfter < 3 ? Fmt(L"Замеров: %d. Сделайте ещё %d в том же месте игры, чтобы вывод был точным. Потом включите или выключите твики, при необходимости перезагрузитесь и замерьте снова.", c.nAfter, 3 - c.nAfter)
                          : std::wstring(L"Теперь включите или выключите твики, при необходимости перезагрузите ПК и замерьте снова в том же месте. Программа сама поймёт, что изменилось."), Rc(X0 + 24, y + 54, CW - 48, 44), 13, C(MUTED), 400, AL_LEFT, false, true);
        return y + 128;
    }
    // --- вывод
    const wchar_t* ic; uint32_t col; VerdictLook(c.verdict, ic, col); bool blocked = c.pending == (int)c.changed.size() && c.pending > 0;
    std::wstring t, d;
    if (blocked) { ic = L"\xE777"; col = YELLOW; t = L"Сначала перезагрузите ПК"; d = L"Изменённые твики начнут работать только после перезагрузки. Перезагрузитесь и замерьте ещё раз."; }
    else if (c.capped) { ic = L"\xE946"; col = YELLOW; t = L"FPS упирается в лимит"; d = Fmt(L"И до, и после получается около %d — это частота монитора. Выключите VSync и лимит FPS в игре, иначе разницу не увидеть.", c.after.hz); }
    else if (c.verdict == FV_BETTER) { t = L"Стало лучше — оставляйте"; d = L"Прирост больше погрешности замеров, твики помогают."; }
    else if (c.verdict == FV_WORSE) { t = L"Стало хуже — лучше вернуть"; d = L"Потеря больше погрешности замеров."; }
    else if (c.verdict == FV_MIXED) { t = L"Спорный результат"; d = c.avg.sign > 0 ? L"Средний FPS вырос, но просадки стали глубже. Для плавности важнее 1% low." : L"Средний FPS ниже, зато просадки меньше. Если игра стала плавнее, можно оставить."; }
    else { t = L"Всё норм: разницы нет"; d = L"Изменение меньше обычного разброса FPS. Твики не мешают, но и прироста в этой игре не дают."; }
    if (c.rough && !blocked) d += Fmt(L" Оценка грубая: замеров до — %d, после — %d. Сделайте хотя бы по 3.", c.nBefore, c.nAfter);
    float dh = TextH(d, CW - 130, 13), h = 62 + dh + 24 + 3 * 54 + 130;
    Card(Rc(X0, y, CW, h));
    Circle(X0 + 46, y + 44, 22, C(col, 0.16f)); Text(ic, Rc(X0 + 24, y + 22, 44, 44), 19, C(col), 400, AL_CENTER, true, false, F_ICON);
    Text(t, Rc(X0 + 86, y + 20, CW - 120, 30), 20, C(TEXT), 600, AL_LEFT, true);
    Text(d, Rc(X0 + 86, y + 54, CW - 130, dh + 2), 13, C(MUTED), 400, AL_LEFT, false, true);
    float by = y + 62 + dh + 20;
    FpsBar(X0 + 24, by, CW - 48, L"Средний FPS", c.avg, c.capped); by += 54;
    FpsBar(X0 + 24, by, CW - 48, L"1% low (просадки)", c.low1, c.capped); by += 54;
    FpsBar(X0 + 24, by, CW - 48, L"0.1% low (фризы)", c.low01, c.capped); by += 54;
    {   // ход последнего замера «до» и «после»
        float mx = 1; for (float v : c.before.series) mx = std::max(mx, v); for (float v : c.after.series) mx = std::max(mx, v);
        Text(L"FPS во время последних замеров", Rc(X0 + 24, by, 300, 18), 12, C(MUTED), 400, AL_LEFT, true);
        Circle(X1 - 150, by + 9, 4, C(MUTED)); Text(L"до", Rc(X1 - 140, by, 40, 18), 12, C(MUTED), 400, AL_LEFT, true); Circle(X1 - 90, by + 9, 4, C(ACC1)); Text(L"после", Rc(X1 - 80, by, 60, 18), 12, C(MUTED), 400, AL_LEFT, true);
        AreaGraphCached(Id(L"fpsgraph"), c.after.when ^ (c.before.when << 1) ^ ACC1, Rc(X0 + 24, by + 24, CW - 48, 84), c.after.series, mx * 1.1f, C(ACC1), (int)std::max<size_t>(2, std::max(c.after.series.size(), c.before.series.size())), &c.before.series, C(MUTED));
    }
    y += h + 16;
    // --- что с каждым твиком
    Text(Fmt(L"Что изменилось между замерами: %d", (int)c.changed.size()), Rc(X0 + 4, y, CW, 22), 13, C(MUTED), 600, AL_LEFT, true);
    std::vector<FpsChange> back;
    for (auto& x : c.changed) { Tweak* tw = TweakById(x.id); if (tw && tw->applied == x.on && !x.pending) back.push_back(x); }
    if (!blocked && !c.capped && c.verdict == FV_WORSE && !back.empty()) {
        float w = ButtonW(L"Вернуть как было", L"\xE7A7");
        if (Button(Id(L"fpsback"), Rc(X1 - w, y - 8, w, 34), L"Вернуть как было", BTN_PRIMARY, !g_busy, L"\xE7A7"))
            Confirm(L"Вернуть твики как было?", Fmt(L"Твиков: %d. Они вернутся к состоянию, которое было при замере «до».", (int)back.size()), L"Вернуть", [back] { g_sel.clear(); for (auto& x : back) { int i = TweakIndex(x.id); if (i >= 0) SelSet(i, !x.on); } ApplySelection(); });
    }
    y += 32;
    for (auto& x : c.changed) {
        Tweak* tw = TweakById(x.id); std::wstring name = tw ? tw->title : x.id, rec; uint32_t rc2 = MUTED; bool risky = tw && tw->risk != RISK_SAFE;
        if (x.pending) { rec = L"ждёт перезагрузки"; rc2 = YELLOW; }
        else if (c.capped) rec = L"не видно из-за лимита FPS";
        else if (c.verdict == FV_BETTER) { rec = x.on ? L"оставить включённым" : L"оставить выключенным"; rc2 = GREEN; }
        else if (c.verdict == FV_WORSE) { rec = x.on ? L"лучше выключить" : L"лучше включить обратно"; rc2 = RED; }
        else if (c.verdict == FV_MIXED) { rec = L"проверьте отдельно"; rc2 = YELLOW; }
        else if (x.on && risky) { rec = L"можно выключить: риск есть, пользы не видно"; rc2 = YELLOW; }
        else rec = L"всё норм, можно оставить";
        Card(Rc(X0, y, CW, 50)); Text(x.on ? L"\xE710" : L"\xE738", Rc(X0 + 18, y, 20, 50), 12, C(x.on ? GREEN : MUTED), 400, AL_LEFT, true, false, F_ICON);
        Text(name, Rc(X0 + 48, y, CW - 420, 50), 13.5f, C(TEXT), 600, AL_LEFT, true);
        Text(rec, Rc(X0 + CW - 360, y, 342, 50), 13, C(rc2), 600, AL_RIGHT, true);
        y += 56;
    }
    if (c.changed.size() > 1 && !blocked) { const wchar_t* n = L"Изменено несколько твиков сразу, поэтому вывод — общий для всех. Чтобы узнать, какой именно помогает или мешает, меняйте по одному."; Text(n, Rc(X0 + 4, y + 2, CW - 8, 36), 12.5f, C(MUTED), 400, AL_LEFT, false, true); y += 34; }
    return y + 12;
}
static float FpsAutoView(float y) {
    std::vector<FpsAuto> res; { std::lock_guard<std::mutex> lk(g_fpsMx); res = g_auto; }
    auto all = FpsAutoTweaks(); std::vector<int> go; for (int i : all) if (!g_autoOff.count(Tweaks()[i].id)) go.push_back(i);
    Card(Rc(X0, y, CW, 128));
    Text(L"Программа сама включает и выключает твики и меряет FPS", Rc(X0 + 24, y + 18, CW - 290, 28), 17, C(TEXT), 600, AL_LEFT, true);
    Text(L"Зайдите в игру и встаньте там, где ничего не меняется: стрельбище или пустая карта. Каждый твик проверяется 12 раз по 10 секунд вперемешку, поэтому случайные скачки FPS не мешают. В конце всё вернётся как было. Сюда входят только твики, которые действуют сразу; остальные проверяйте режимом «До и после».",
         Rc(X0 + 24, y + 50, CW - 290, 70), 12.5f, C(MUTED), 400, AL_LEFT, false, true);
    if (Button(Id(L"autogo"), Rc(X1 - 20 - 220, y + 42, 220, 44), Fmt(L"Проверить (%d мин)", ((int)go.size() * 23 + 9) / 10), BTN_PRIMARY, !go.empty() && !g_busy && !Sys().onBattery, L"\xE768", 14)) FpsStartAuto(go);
    y += 144;
    if (Sys().onBattery) { Text(L"Ноутбук работает от батареи — подключите зарядку: проверяются настройки питания от сети.", Rc(X0 + 4, y - 4, CW, 22), 13, C(YELLOW), 600, AL_LEFT, true); y += 28; }
    for (int i : all) {
        Tweak& t = Tweaks()[i]; const FpsAuto* a = nullptr; for (auto& x : res) if (x.id == t.id) a = &x;
        float h = a ? 108.f : 62.f; R r = Rc(X0, y, CW, h); uint64_t id = Id(L"autot", i); bool sel = !g_autoOff.count(t.id);
        R b = Rc(X0 + 18, y + 20, 22, 22); bool cl = !g_busy && Clickable(id, Rc(X0, y, CW - 220, h)); float s = Anim(id ^ 0x91ull, sel ? 1.f : 0.f, 16.f);
        Card(r, std::min(HoverAnim(id, r), 1.f));
        Stroke(b, Mix(C(DIM), C(ACC1), s), 6, 1.5f); if (s > 0.01f) { FillAccent(b, 6, s); Text(L"\xE73E", b, 11, OnAccent(s), 400, AL_CENTER, true, false, F_ICON); }
        Text(t.title, Rc(X0 + 56, y + 10, CW - 400, 22), 14, C(TEXT), 600, AL_LEFT, true);
        Text(t.applied ? L"сейчас включён" : L"сейчас выключен", Rc(X0 + 56, y + 32, 300, 20), 12, C(MUTED), 400, AL_LEFT, true);
        if (a) {
            const wchar_t* ic; uint32_t col; VerdictLook(a->verdict, ic, col);
            bool want = a->verdict == FV_BETTER ? true : a->verdict == FV_WORSE ? false : t.applied;
            std::wstring v = a->verdict == FV_BETTER ? (t.applied ? L"помогает — оставить" : L"помогает — включить") : a->verdict == FV_WORSE ? (t.applied ? L"мешает — выключить" : L"мешает — не включать") : a->verdict == FV_MIXED ? L"спорно — решайте по ощущениям" : t.applied && t.risk != RISK_SAFE ? L"разницы нет — можно выключить" : L"разницы нет — всё норм";
            Text(v, Rc(X0 + CW - 340, y + 10, 322, 22), 14, C(col), 600, AL_RIGHT, true);
            if (want != t.applied) { if (Button(Id(L"autofix", i), Rc(X0 + CW - 18 - 130, y + 60, 130, 34), want ? L"Включить" : L"Выключить", BTN_PRIMARY, !g_busy, nullptr, 12.5f)) { g_sel.clear(); SelSet(i, want); ApplySelection(); } }
            else Text(a->title + L" · " + FtStr(a->when), Rc(X0 + CW - 340, y + 34, 322, 18), 12, C(DIM), 400, AL_RIGHT, true);
            auto cell = [&](float x, const wchar_t* n, const FpsDelta& d) { Text(n, Rc(x, y + 60, 110, 18), 12, C(MUTED), 400, AL_LEFT, true); Text(Fmt(L"%.0f → %.0f", d.before, d.after), Rc(x, y + 78, 120, 20), 13.5f, C(TEXT), 600, AL_LEFT, true); Text(Pct(d.pct) + Fmt(L" (±%.1f%%)", d.noise), Rc(x + 110, y + 78, 150, 20), 13, C(std::fabs(d.pct) <= d.noise ? MUTED : d.pct > 0 ? GREEN : RED), 600, AL_LEFT, true); };
            cell(X0 + 56, L"Средний FPS", a->avg); cell(X0 + 350, L"1% low", a->low1);
        }
        if (cl) { if (sel) g_autoOff.insert(t.id); else g_autoOff.erase(t.id); }
        y += h + 8;
    }
    return y;
}
static void PageFps() {
    FpsLoad();
    float y = PageHeader(L"Замер FPS", L"Что на самом деле дают твики в вашей игре");
    std::vector<FpsRun> runs; { std::lock_guard<std::mutex> lk(g_fpsMx); runs = g_runs; }
    bool active = g_fpsPhase > 0;
    { float cx = X0, w = 0; if (Chip(Id(L"fpstab", 0), cx, y, L"До и после", g_fpsTab == 0, w)) g_fpsTab = 0; cx += w + 8; if (Chip(Id(L"fpstab", 1), cx, y, L"Автопроверка", g_fpsTab == 1, w)) g_fpsTab = 1; }
    if (g_fpsTab == 0 && !active) {
        float w = 0, cx = X1 - 230; static const int LEN[] = { 30, 60, 120 };
        if (Button(Id(L"fpsgo"), Rc(X1 - 214, y - 3, 214, 38), L"Начать замер", BTN_PRIMARY, !g_busy, L"\xE768")) FpsStart(true);
        for (int k = 2; k >= 0; k--) { std::wstring l = Fmt(L"%d с", LEN[k]); w = TextW(l, 12.5f, 600) + 28; cx -= w; if (Chip(Id(L"fpslen", k), cx, y, l, g_fpsLen == LEN[k], w)) g_fpsLen = LEN[k]; cx -= 6; }
    }
    y += 48;
    BeginScroll(Id(L"scroll", P_FPS), Rc(X0 - 4, y, CW + 12, Y1 - y));
    if (active) y = FpsRunning(y);
    if (g_fpsTab == 1) y = FpsAutoView(y);
    else {
        if (runs.empty() && !active) {
            Card(Rc(X0, y, CW, 236));
            Text(L"Как проверить твики", Rc(X0 + 24, y + 20, CW - 48, 28), 18, C(TEXT), 600, AL_LEFT, true);
            const wchar_t* ST[] = { L"Запустите игру и нажмите «Начать замер». За 7 секунд переключитесь в игру. Или нажмите Ctrl+Shift+F8 прямо в игре.", L"Сделайте 3 замера в одном и том же месте: FPS всегда немного скачет, по одному замеру легко ошибиться.",
                                    L"Включите или выключите твики. Если нужно, перезагрузите компьютер.", L"Замерьте ещё 3 раза там же. Программа сравнит и скажет, что оставить, а что выключить." };
            for (int k = 0; k < 4; k++) { float yy = y + 62 + k * 40; Circle(X0 + 38, yy + 13, 13, C(ACC1, 0.18f)); Text(std::to_wstring(k + 1), Rc(X0 + 25, yy, 26, 26), 13, C(ACC1), 700, AL_CENTER, true); Text(ST[k], Rc(X0 + 66, yy - 4, CW - 100, 36), 13, C(0xD5D8E2), 400, AL_LEFT, true, true); }
            y += 252;
        }
        if (!runs.empty()) y = FpsCompareView(y, runs);
        if (!runs.empty()) {
            Text(L"Все замеры", Rc(X0 + 4, y + 4, 300, 22), 13, C(MUTED), 600, AL_LEFT, true);
            float w = ButtonW(L"Очистить", nullptr, 12.5f);
            if (Button(Id(L"fpsclear"), Rc(X1 - w, y - 2, w, 32), L"Очистить", BTN_GHOST, !g_busy, nullptr, 12.5f)) Confirm(L"Удалить замеры этой игры?", L"Сравнение начнётся заново.", L"Удалить", [] { std::lock_guard<std::mutex> lk(g_fpsMx); g_runs.erase(std::remove_if(g_runs.begin(), g_runs.end(), [](const FpsRun& r) { return IEq(r.exe, g_fpsGame); }), g_runs.end()); FpsSaveRuns(g_runs); });
            y += 34; int shown = 0;
            for (size_t i = runs.size(); i-- > 0 && shown < 20;) {
                auto& r = runs[i]; if (!IEq(r.exe, g_fpsGame)) continue; shown++;
                Card(Rc(X0, y, CW, 44)); bool cur = r.tweaks == runs.back().tweaks;
                Text(FtStr(r.when), Rc(X0 + 18, y, 110, 44), 12.5f, C(MUTED), 500, AL_LEFT, true); Text(r.title, Rc(X0 + 130, y, CW - 640, 44), 13, C(TEXT), 600, AL_LEFT, true);
                Text(Fmt(L"%.0f", r.avg), Rc(X1 - 480, y, 70, 44), 14, C(TEXT), 700, AL_RIGHT, true); Text(L"FPS", Rc(X1 - 404, y, 34, 44), 12, C(MUTED), 400, AL_LEFT, true);
                Text(Fmt(L"1%% low %.0f", r.low1), Rc(X1 - 360, y, 90, 44), 12.5f, C(MUTED), 500, AL_LEFT, true); Text(Fmt(L"%.0f с", r.sec), Rc(X1 - 260, y, 50, 44), 12.5f, C(MUTED), 400, AL_LEFT, true);
                Text(Fmt(L"твиков %d", (int)r.tweaks.size()), Rc(X1 - 200, y, 110, 44), 12.5f, C(cur ? ACC1 : MUTED), 500, AL_LEFT, true);
                if (Button(Id(L"fpsdel", (int)i), Rc(X1 - 44, y + 6, 34, 32), L"", BTN_GHOST, !g_busy, L"\xE711", 11)) { std::lock_guard<std::mutex> lk(g_fpsMx); if (i < g_runs.size() && g_runs[i].when == r.when) { g_runs.erase(g_runs.begin() + i); FpsSaveRuns(g_runs); } }
                y += 50;
            }
        }
    }
    EndScroll(y);
}

// ============================================================ удаление программ
static std::mutex g_unMx;                       // g_progs, g_left
static std::vector<Program> g_progs;
static std::vector<Leftover> g_left;
static std::atomic<int> g_unLoad{ 0 };          // 0 — не читали, 1 — читаем, 2 — готово
static std::atomic<int> g_unPhase{ 0 };         // 0 — список, 1 — работает деинсталлятор, 2 — остатки
static std::atomic<bool> g_unStop{ false }, g_unSizeStop{ false };
static Program g_unProg;
static int g_unSort = 0;                        // 0 — по имени, 1 — по размеру, 2 — новые, 3 — компоненты
static void LoadPrograms() {
    if (g_unLoad == 1) return;
    g_unLoad = 1;
    std::thread([] {
        auto v = EnumPrograms();
        { std::lock_guard<std::mutex> lk(g_unMx); g_progs = v; }
        g_unLoad = 2; if (g_hwnd) PostMessageW(g_hwnd, WM_APP_REDRAW, 0, 0);
        for (auto& p : v) {   // размер многие программы не записывают — считаем папку
            if (p.size || p.location.empty() || p.component || g_unSizeStop) continue;
            uint64_t s = FolderSize(p.location, &g_unSizeStop);
            { std::lock_guard<std::mutex> lk(g_unMx); for (auto& q : g_progs) if (q.root == p.root && q.key == p.key) q.size = s; }
            if (g_hwnd) PostMessageW(g_hwnd, WM_APP_REDRAW, 0, 0);
        }
    }).detach();
}
static void ScanLeft(const Program& p) {
    SetBusyText(L"Ищу остатки: " + p.name);
    auto v = FindLeftovers(p);
    { std::lock_guard<std::mutex> lk(g_unMx); g_left = v; }
    g_unPhase = 2;
    Log(v.empty() ? L"✔ " + p.name + L": остатков не найдено" : Fmt(L"🔍 %s: найдено остатков — %d", p.name.c_str(), (int)v.size()));
}
static void StartUninstall(const Program& p, bool force) {
    g_unProg = p; g_unStop = false; if (!force) g_unPhase = 1;
    StartTask((force ? L"Ищу остатки: " : L"Удаляю: ") + p.name, [p, force] {
        if (force) { ScanLeft(p); return; }
        std::wstring err; int r = RunUninstaller(p, g_unStop, err);
        if (r == 1 || (r == 0 && g_unStop && !ProgramInstalled(p))) { Log(L"✔ Программа удалена: " + p.name); ScanLeft(p); }
        else { g_unPhase = 0; Log(r < 0 ? L"✗ " + p.name + L": " + err : L"✗ " + p.name + L" осталась в системе: удаление отменено или не закончено"); }
        g_unLoad = 0;
    });
}
static void PageLeftovers() {
    std::vector<Leftover> left; { std::lock_guard<std::mutex> lk(g_unMx); left = g_left; }
    float y = PageHeader(L"Остатки программы", g_unProg.name);
    int sel = 0; uint64_t size = 0, data = 0; for (auto& l : left) { if (l.sel) { sel++; size += l.size; if (l.data) data++; } }
    float w1 = ButtonW(L"Готово", L"\xE73E");
    if (Button(Id(L"undone"), Rc(X1 - w1, Y0 + 8, w1, 38), L"Готово", left.empty() ? BTN_PRIMARY : BTN_SECONDARY, !g_busy, L"\xE73E")) { g_unPhase = 0; g_unLoad = 0; ResetScroll(Id(L"scroll", P_UNINST)); return; }
    if (!left.empty()) {
        std::wstring t = sel ? Fmt(L"Удалить (%d)", sel) + (size ? L" · " + FormatSize(size) : L"") : std::wstring(L"Удалить");
        float w2 = ButtonW(t, L"\xE74D");
        float w3 = ButtonW(L"Выбрать всё", nullptr);
        if (sel < (int)left.size() && Button(Id(L"unall"), Rc(X1 - w1 - w2 - 16 - w3, Y0 + 8, w3, 38), L"Выбрать всё", BTN_GHOST, !g_busy, nullptr)) { std::lock_guard<std::mutex> lk(g_unMx); for (auto& l : g_left) l.sel = true; }
        if (Button(Id(L"undel"), Rc(X1 - w1 - 8 - w2, Y0 + 8, w2, 38), t, BTN_PRIMARY, sel > 0 && !g_busy, L"\xE74D"))
            Confirm(L"Удалить остатки?", Fmt(L"Будет удалено: %d. Папки и файлы попадут в корзину, копия реестра сохранится — всё можно вернуть.", sel) +
                    (data ? L"\n\nСреди выбранного есть настройки и сохранения. Если программа или игра ещё понадобится, снимите с них галочки." : L""), L"Удалить", [] {
                StartTask(L"Удаляю остатки…", [] {
                    std::vector<Leftover> v; { std::lock_guard<std::mutex> lk(g_unMx); v = g_left; }
                    SYSTEMTIME st; GetLocalTime(&st); std::wstring n; for (wchar_t c : g_unProg.name) n += wcschr(L"\\/:*?\"<>|", c) ? L'_' : c; if (n.size() > 60) n.resize(60);
                    std::wstring dir = UninstallBackupDir() + L"\\" + n + Fmt(L" %04d-%02d-%02d %02d-%02d-%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond); CreateDirectoryW(dir.c_str(), nullptr);
                    int ok = 0, bad = 0; uint64_t freed = 0; std::vector<Leftover> rest; g_progTot = 0; for (auto& l : v) if (l.sel) g_progTot++;
                    for (int i = 0; i < (int)v.size(); i++) {
                        if (!v[i].sel) { rest.push_back(v[i]); continue; }
                        std::wstring err; if (RemoveLeftover(v[i], dir, i, err)) { ok++; freed += v[i].size; } else { bad++; Log(L"  " + v[i].path + L": " + err); v[i].sel = false; v[i].note = err; rest.push_back(v[i]); }
                        g_progCur++;
                    }
                    RemoveDirectoryW(dir.c_str());   // пустая папка копий не нужна; с файлами не удалится
                    { std::lock_guard<std::mutex> lk(g_unMx); g_left = rest; }
                    Log(Fmt(L"%s Остатки удалены: %d%s%s", bad ? L"✗" : L"✔", ok, freed ? (L", освобождено " + FormatSize(freed)).c_str() : L"", bad ? Fmt(L", не удалось: %d", bad).c_str() : L""));
                });
            });
    }
    BeginScroll(Id(L"scroll", P_UNINST), Rc(X0 - 4, y, CW + 12, Y1 - y));
    if (left.empty()) {
        Text(L"\xE73E", Rc(X0, y + 40, CW, 50), 38, C(GREEN), 400, AL_CENTER, true, false, F_ICON);
        Text(L"Ничего не осталось", Rc(X0, y + 100, CW, 28), 18, C(TEXT), 600, AL_CENTER, true);
        Text(L"Ни файлов, ни записей в реестре от этой программы больше нет.", Rc(X0, y + 130, CW, 24), 13, C(MUTED), 400, AL_CENTER, true);
        EndScroll(y + 170); return;
    }
    static const wchar_t* HEAD[] = { L"Файлы и папки", L"Настройки и сохранения — удаляйте, если программа больше не нужна", L"Реестр, автозагрузка и службы" };
    for (int g = 0; g < 3; g++) {
        bool first = true;
        for (int i = 0; i < (int)left.size(); i++) {
            auto& l = left[i]; int lg = l.data ? 1 : l.kind == LF_DIR || l.kind == LF_FILE ? 0 : 2; if (lg != g) continue;
            if (first) { Text(HEAD[g], Rc(X0 + 4, y + 4, CW, 22), 13, C(MUTED), 600, AL_LEFT, true); y += 32; first = false; }
            R r = Rc(X0, y, CW, 54); uint64_t id = Id(L"left", i);
            bool c = !g_busy && Clickable(id, r); float hv = std::min(HoverAnim(id, r), 1.f), s = Anim(id ^ 0x91ull, l.sel ? 1.f : 0.f, 16.f);
            Card(r, hv);
            R b = Rc(X0 + 18, y + 16, 22, 22); Stroke(b, Mix(C(DIM), C(ACC1), s), 6, 1.5f);
            if (s > 0.01f) { FillAccent(b, 6, s); Text(L"\xE73E", b, 11, OnAccent(s), 400, AL_CENTER, true, false, F_ICON); }
            const wchar_t* ic = l.kind == LF_DIR ? L"\xE8B7" : l.kind == LF_FILE ? L"\xE8A5" : l.kind == LF_SERVICE ? L"\xE912" : l.kind == LF_TASK ? L"\xE823" : L"\xE74C";
            Text(ic, Rc(X0 + 54, y, 24, 54), 15, C(MUTED), 400, AL_LEFT, true, false, F_ICON);
            std::wstring path = l.kind == LF_KEY || l.kind == LF_VALUE ? (l.root == HKEY_CURRENT_USER ? L"HKCU\\" : L"HKLM\\") + l.path + (l.value.empty() ? L"" : L" → " + l.value) : l.path;
            Text(path, Rc(X0 + 86, y + 8, CW - 230, 20), 12.5f, C(TEXT), 500, AL_LEFT, true, false, F_MONO);
            Text(l.note, Rc(X0 + 86, y + 28, CW - 230, 18), 12, C(MUTED), 400, AL_LEFT, true);
            if (l.size) Text(FormatSize(l.size), Rc(X0 + CW - 130, y, 112, 54), 12.5f, C(MUTED), 600, AL_RIGHT, true);
            if (c) { std::lock_guard<std::mutex> lk(g_unMx); if (i < (int)g_left.size()) g_left[i].sel = !g_left[i].sel; }
            y += 60;
        }
        if (!first) y += 8;
    }
    EndScroll(y);
}
static void PageUninstall() {
    if (g_unPhase == 2) { PageLeftovers(); return; }
    if (g_unLoad == 0 && !g_busy) LoadPrograms();
    std::vector<Program> v; { std::lock_guard<std::mutex> lk(g_unMx); v = g_progs; }
    float y = PageHeader(L"Удаление программ", L"Удаляет программу и находит то, что она оставила: папки, ярлыки, записи в реестре");
    float w1 = ButtonW(L"Копии реестра", L"\xE8B7");
    if (Button(Id(L"unbak"), Rc(X1 - w1, Y0 + 8, w1, 38), L"Копии реестра", BTN_GHOST, true, L"\xE8B7")) OpenTarget(UninstallBackupDir());
    if (g_unPhase == 1) {
        Card(Rc(X0, y, CW, 180));
        Spinner(X0 + 44, y + 52, 14);
        Text(L"Удаляется: " + g_unProg.name, Rc(X0 + 80, y + 28, CW - 110, 28), 18, C(TEXT), 600, AL_LEFT, true);
        Text(g_unProg.steam.empty() ? L"Следуйте окну деинсталлятора. Когда он закончит, программа сама найдёт остатки."
                                    : L"Подтвердите удаление в окне Steam. Когда игра удалится, программа сама найдёт остатки.", Rc(X0 + 80, y + 60, CW - 110, 40), 13, C(MUTED), 400, AL_LEFT, false, true);
        if (Button(Id(L"unskip"), Rc(X0 + 80, y + 116, 230, 40), L"Не ждать деинсталлятор", BTN_SECONDARY, !g_unStop, nullptr, 13)) g_unStop = true;
        return;
    }
    SearchBox(Rc(X0, y, CW, 42), L"Поиск: название или издатель…");
    y += 54;
    int comp = 0; uint64_t total = 0; for (auto& p : v) { if (p.component) comp++; else total += p.size; }
    {
        float cx = X0, w = 0; const std::wstring L[] = { L"По имени", L"Сначала большие", L"Сначала новые", Fmt(L"Компоненты  %d", comp) };
        for (int i = 0; i < 4; i++) { if (Chip(Id(L"unsort", i), cx, y, L[i], g_unSort == i, w)) { g_unSort = i; ResetScroll(Id(L"scroll", P_UNINST)); } cx += w + 8; }
        Text(g_unLoad == 2 ? Fmt(L"Программ: %d · %s", (int)v.size() - comp, FormatSize(total).c_str()) : L"Читаю список…", Rc(X1 - 260, y, 256, 32), 12.5f, C(MUTED), 500, AL_RIGHT, true);
        y += 46;
    }
    if (g_unSort == 1) std::stable_sort(v.begin(), v.end(), [](const Program& a, const Program& b) { return a.size > b.size; });
    if (g_unSort == 2) std::stable_sort(v.begin(), v.end(), [](const Program& a, const Program& b) { return a.date > b.date; });
    std::wstring q = LowerW(g_search);
    BeginScroll(Id(L"scroll", P_UNINST), Rc(X0 - 4, y, CW + 12, Y1 - y));
    if (g_unSort == 3) {
        const wchar_t* n = L"Это общие компоненты: Visual C++, .NET, драйверы. Без них могут перестать запускаться игры и программы. Удаляйте, только если точно знаете зачем.";
        float nh = TextH(n, CW - 76, 12.5f) + 28; R nr = Rc(X0, y, CW, nh); Fill(nr, C(0x2A2314), 14); Stroke(nr, C(0x4A3B1C), 14);
        Text(L"\xE7BA", Rc(X0 + 20, y + 14, 20, 20), 15, C(YELLOW), 400, AL_LEFT, true, false, F_ICON); Text(n, Rc(X0 + 52, y + 14, CW - 76, nh), 12.5f, C(0xE0D6C0), 400, AL_LEFT, false, true); y += nh + 10;
    }
    int shown = 0;
    for (auto& p : v) {
        bool hit = q.empty() || LowerW(p.name).find(q) != std::wstring::npos || LowerW(p.publisher).find(q) != std::wstring::npos;
        if (!hit || (q.empty() && p.component != (g_unSort == 3))) continue;
        shown++;
        int key = (int)std::hash<std::wstring>{}(p.key);
        R r = Rc(X0, y, CW, 62); uint64_t id = Id(L"prog", key); float hv = std::min(HoverAnim(id, r), 1.f);
        Card(r, hv);
        std::wstring ini; for (wchar_t c : p.name) if (iswalnum(c)) { ini = towupper(c); break; }
        Fill(Rc(X0 + 16, y + 12, 38, 38), C(p.component ? YELLOW : ACC1, 0.14f), 10); Text(ini, Rc(X0 + 16, y + 12, 38, 38), 16, C(p.component ? YELLOW : ACC1), 700, AL_CENTER, true);
        float tw = CW - 70 - 330;
        Text(p.name, Rc(X0 + 70, y + 10, tw, 22), 14, C(TEXT), 600, AL_LEFT, true);
        std::wstring s = p.publisher; if (!p.version.empty()) s += (s.empty() ? L"" : L"  ·  ") + p.version; if (p.date) s += (s.empty() ? L"" : L"  ·  ") + Fmt(L"%02d.%02d.%04d", p.date % 100, p.date / 100 % 100, p.date / 10000);
        if (p.broken) s = L"деинсталлятор программы потерян — можно убрать остатки";
        Text(s, Rc(X0 + 70, y + 32, tw, 20), 12, C(p.broken ? YELLOW : MUTED), 400, AL_LEFT, true);
        if (p.size) Text(FormatSize(p.size), Rc(X0 + CW - 310, y, 130, 62), 13, C(p.size > (10ull << 30) ? TEXT : MUTED), 600, AL_RIGHT, true);
        Program pr = p;
        if (p.broken) { if (Button(Id(L"unforce", key), Rc(X0 + CW - 16 - 140, y + 13, 140, 36), L"Найти остатки", BTN_SECONDARY, !g_busy, nullptr, 12.5f)) { g_search.clear(); StartUninstall(pr, true); } }
        else if (Button(Id(L"undo", key), Rc(X0 + CW - 16 - 110, y + 13, 110, 36), L"Удалить", BTN_DANGER, !g_busy, nullptr, 12.5f))
            Confirm(L"Удалить «" + p.name + L"»?", (p.component ? std::wstring(L"Внимание: это общий компонент. Без него могут перестать запускаться другие программы и игры.\n\n") : std::wstring()) +
                    (p.steam.empty() ? L"Откроется деинсталлятор программы. После него покажем, что осталось на диске и в реестре, — удалять ли это, решите вы." : L"Steam попросит подтвердить удаление. После него покажем, что осталось на диске и в реестре."),
                    L"Удалить", [pr] { g_search.clear(); StartUninstall(pr, false); }, true);
        y += 68;
    }
    if (!shown && g_unLoad == 2) { Text(L"Ничего не найдено", Rc(X0, y + 40, CW, 28), 16, C(TEXT), 600, AL_CENTER, true); y += 90; }
    EndScroll(y);
}

// ============================================================ VALORANT
static const std::vector<const wchar_t*> VAL_TWEAKS = {   // всё, что ускоряет игру и не мешает Vanguard: exp.vbs и exp.hyperv сюда нельзя
    L"perf.plan", L"perf.parking", L"perf.throttle", L"perf.boost", L"perf.epp", L"perf.priosep", L"perf.usb", L"perf.aspm", L"perf.bgapps", L"perf.edge",
    L"games.mode", L"games.dvr", L"games.mmcss", L"games.noreboot", L"gpu.windowed", L"input.accel" };
// сеть для игр: задержка важнее экономии энергии; подходит и для «Интернета»
static const std::vector<const wchar_t*> NET_GAME_TWEAKS = {
    L"net.dop2p", L"net.bgdl", L"net.nagle", L"net.nicpower", L"net.intmod", L"net.rsc", L"net.flow", L"net.uso", L"net.wifi", L"net.dscp" };
static std::vector<int> TweakIdx(const std::vector<const wchar_t*>& ids, int* on = nullptr, int* total = nullptr) {
    std::vector<int> r; int a = 0, t = 0;
    for (auto id : ids) for (int i = 0; i < (int)Tweaks().size(); i++) {
        auto& tw = Tweaks()[i];
        if (tw.id != id || !tw.available || (tw.desktopOnly && Sys().laptop)) continue;
        t++; if (tw.applied) a++; else r.push_back(i);
    }
    if (on) *on = a; if (total) *total = t;
    return r;
}

static void PageValorant() {
    float y = PageHeader(L"Valorant буст", L"Жёсткий профиль на максимум FPS, система, сеть и проверка Vanguard");
    if (Button(Id(L"vlback"), Rc(X1 - 190, Y0 + 8, 190, 38), L"Все игры", BTN_GHOST, true, L"\xE72B")) g_page = P_GAMES;
    static ValorantInfo v; static VanguardInfo g; static ULONGLONG at = 0; static bool wasBusy = false;
    if (!at || GetTickCount64() - at > 2000 || wasBusy != g_busy) { v = ValorantScan(); g = VanguardScan(); at = GetTickCount64(); wasBusy = g_busy; }
    const GameInfo* game = nullptr; int gi = -1;
    for (int i = 0; i < (int)g_games.size(); i++) if (g_games[i].cfg == GCFG_VALORANT) { game = &g_games[i]; gi = i; break; }

    BeginScroll(Id(L"scroll", P_VALORANT), Rc(X0 - 4, y, CW + 12, Y1 - y));
    if (!v.found) {
        Card(Rc(X0, y, CW, 104));
        Text(game ? L"Запустите VALORANT один раз" : L"VALORANT не найден", Rc(X0 + 24, y + 20, CW - 48, 28), 18, C(TEXT), 600, AL_LEFT, true);
        Text(L"Файл настроек графики появляется после первого входа в игру. Системную часть можно включить в разделах твиков.", Rc(X0 + 24, y + 54, CW - 48, 40), 13, C(MUTED), 400, AL_LEFT, false, true);
        EndScroll(y + 104);
        return;
    }
    // --- текущие настройки
    float wl = CW * 0.44f, wr = CW - wl - 16;
    const float rowsH = 46 + 10 * 30 + 12;
    Card(Rc(X0, y, wl, rowsH));
    Text(L"Текущие настройки", Rc(X0 + 20, y + 16, wl - 40, 20), 13, C(MUTED), 600, AL_LEFT, true);
    float ry = y + 44;
    auto row = [&](const std::wstring& k, const std::wstring& val, int good) {   // good: 1 — хорошо, 0 — можно лучше, −1 — просто сведения
        Text(k, Rc(X0 + 20, ry, 200, 26), 12.5f, C(MUTED), 400, AL_LEFT, true);
        Text(val, Rc(X0 + 200, ry, wl - 244, 26), 12.5f, good == 0 ? C(YELLOW) : C(TEXT), 600, AL_RIGHT, true);
        if (good >= 0) Text(good ? L"\xE73E" : L"\xE7BA", Rc(X0 + wl - 38, ry, 18, 26), 11, good ? C(GREEN) : C(YELLOW), 400, AL_LEFT, true, false, F_ICON);
        ry += 30;
    };
    auto lvl = [](int q) -> std::wstring { return q < 0 ? L"по умолчанию" : q == 0 ? L"низкое" : q == 1 ? L"среднее" : L"высокое"; };
    row(L"Материалы", lvl(v.material), v.material == 0);
    row(L"Текстуры", lvl(v.texture), v.texture == 0);
    row(L"Детализация", lvl(v.detail), v.detail == 0);
    row(L"Сглаживание", v.aa < 0 ? L"по умолчанию" : v.aa ? L"включено" : L"выкл", v.aa == 0);
    row(L"Анизотропная фильтрация", v.aniso < 0 ? std::wstring(L"по умолчанию") : Fmt(L"%dx", v.aniso), v.aniso >= 0 && v.aniso <= 1);
    row(L"Тени", v.shadows < 0 ? L"по умолчанию" : v.shadows ? L"включены" : L"выкл", v.shadows == 0);
    row(L"Вертикальная синхронизация", v.vsync ? L"вкл" : L"выкл", !v.vsync);
    row(L"Лимит FPS в файле", v.fpsCap ? Fmt(L"%d", v.fpsCap) : std::wstring(L"нет"), !v.fpsCap);
    row(L"Режим экрана", v.fullscreen ? L"полный экран" : L"в окне", v.fullscreen);
    row(L"Разрешение", v.resolution, -1);

    // --- жёсткая оптимизация
    float ax = X0 + wl + 16, ay = y + 16;
    R act = Rc(ax, y, wr, rowsH);
    HeroCard(act, 16);
    int on = 0, tot = 0, nOn = 0, nTot = 0;
    auto todo = TweakIdx(VAL_TWEAKS, &on, &tot), netTodo = TweakIdx(NET_GAME_TWEAKS, &nOn, &nTot);
    bool boost = gi >= 0 && gi < (int)g_gameBoost.size() && g_gameBoost[gi];
    bool boostable = game && !game->exe.empty();
    bool all = v.minimal && todo.empty() && netTodo.empty() && (boost || !boostable);
    Text(all ? L"Всё выжато: оптимизация включена" : L"Жёсткая оптимизация", Rc(ax + 20, ay, wr - 40, 30), 19, C(TEXT), 600, AL_LEFT, true);
    ay += 36;
    auto item = [&](const std::wstring& t, const std::wstring& st, bool ok) {
        Text(ok ? L"\xE73E" : L"\xE76C", Rc(ax + 20, ay, 18, 24), 11, C(ok ? GREEN : MUTED), 400, AL_LEFT, true, false, F_ICON);
        Text(t, Rc(ax + 42, ay, wr - 180, 24), 13, C(TEXT), 500, AL_LEFT, true);
        Text(st, Rc(ax + wr - 150, ay, 130, 24), 12.5f, C(ok ? GREEN : MUTED), 600, AL_RIGHT, true);
        ay += 28;
    };
    item(L"Графика игры на абсолютном минимуме", v.minimal ? L"готово" : L"не включена", v.minimal);
    item(L"Приоритет процессора и мощная видеокарта", boost ? L"готово" : boostable ? L"не включено" : L"игра не найдена", boost);
    item(L"Питание, планировщик, мышь, фон", Fmt(L"%d из %d", on, tot), todo.empty());
    item(L"Сеть: меньше задержка и разброс пинга", Fmt(L"%d из %d", nOn, nTot), netTodo.empty());
    ay += 6;
    std::wstring d = v.backup && !v.minimal
        ? L"Игра вернула часть своих настроек (например, из облака Riot). Примените ещё раз; если вернёт снова — выставьте низкую графику в меню игры."
        : Fmt(L"Картинка станет заметно проще, противники видны как раньше. Разрешение, прицел, чувствительность и клавиши не меняются. Копия настроек сохраняется, аккаунтов Riot на этом ПК: %d.", v.accounts);
    float dh = TextH(d, wr - 40, 12.5f);
    Text(d, Rc(ax + 20, ay, wr - 40, dh + 2), 12.5f, C(MUTED), 400, AL_LEFT, false, true);
    float by = y + rowsH - 20 - 42;
    std::wstring lbl = v.running ? L"Закройте VALORANT" : all ? L"Уже включено" : L"Включить всё";
    if (Button(Id(L"vlhard"), Rc(ax + 20, by, 190, 42), lbl, BTN_PRIMARY, !v.running && !all && !g_busy, L"\xE945", 14)) {
        int bk = -1;
        if (boostable && !boost) { Tweak& t = GameBoostTweak(*game); for (int k = 0; k < (int)GameTweaks().size(); k++) if (&GameTweaks()[k] == &t) bk = k; }
        std::vector<int> sys = todo; sys.insert(sys.end(), netTodo.begin(), netTodo.end());
        Confirm(L"Жёсткая оптимизация для VALORANT",
                Fmt(L"Графика игры станет минимальной, игра получит высокий приоритет, включатся твики Windows и сети: %d.\n\nНа ноутбуке от батареи твики питания сильнее её расходуют. Сеть может на секунду пропасть. После применения перезагрузите компьютер.\n\nКаждый твик можно выключить в его разделе, графику — вернуть кнопкой.", (int)sys.size()),
                L"Включить", [sys, bk] {
                    StartTask(L"Оптимизация VALORANT…", [sys, bk] {
                        int ch = 0; std::wstring err;
                        bool ok = ValorantApply(ch, err);
                        Log(ok ? Fmt(L"→ VALORANT: изменено настроек графики — %d", ch) : L"✗ VALORANT: " + err);
                        if (bk >= 0) ApplyTweak(GameTweaks()[bk]);
                        ApplyList(sys, true);
                        Log(ok ? L"✔ VALORANT оптимизирован — перезагрузите компьютер и проверьте FPS" : L"✗ Твики включены, но графика VALORANT не изменена: " + err);
                    });
                });
    }
    if (v.backup && Button(Id(L"vlrestore"), Rc(ax + wr - 20 - ButtonW(L"Вернуть графику", L"\xE7A7"), by + 2, ButtonW(L"Вернуть графику", L"\xE7A7"), 38), L"Вернуть графику", BTN_GHOST, !v.running && !g_busy, L"\xE7A7")) {
        std::wstring err;
        if (ValorantRestore(err)) { Log(L"↺ VALORANT: настройки графики возвращены"); ShowToast(L"Графика VALORANT возвращена"); } else ShowToast(err, 2);
        at = 0;
    }
    y += rowsH + 16;

    // --- Vanguard
    int vbs = -1;   // наши твики, которые отключают нужную Vanguard защиту
    for (int i = 0; i < (int)Tweaks().size(); i++) if ((Tweaks()[i].id == L"exp.vbs" || Tweaks()[i].id == L"exp.hyperv") && Tweaks()[i].applied) vbs = i;
    const wchar_t* vnote = vbs >= 0
        ? L"Включён твик, который отключает целостность памяти. На части компьютеров Vanguard из-за этого не пустит в игру (ошибка VAN). Верните защиту и перезагрузите ПК."
        : L"Vanguard — античит Riot. На части компьютеров он требует эти защиты и без них показывает ошибку VAN. Поэтому жёсткая оптимизация их не трогает, хотя без целостности памяти FPS бывает чуть выше.";
    float nh = TextH(vnote, CW - 40, 12.5f), vh = 50 + nh + 14 + 58 + (vbs >= 0 ? 52 : 0) + 8;
    Card(Rc(X0, y, CW, vh));
    if (vbs >= 0) Stroke(Rc(X0, y, CW, vh), C(YELLOW, 0.7f), 16);
    Text(L"Vanguard: запустится ли игра", Rc(X0 + 20, y + 14, CW - 40, 24), 15, C(TEXT), 600, AL_LEFT, true);
    Text(vnote, Rc(X0 + 20, y + 44, CW - 40, nh + 2), 12.5f, C(MUTED), 400, AL_LEFT, false, true);
    float cy = y + 50 + nh + 14, cwid = (CW - 40) / 4;
    auto cell = [&](int k, const wchar_t* name, int st, const wchar_t* yes, const wchar_t* no) {
        float x = X0 + 20 + k * cwid;
        Text(name, Rc(x, cy, cwid - 10, 20), 12, C(MUTED), 400, AL_LEFT, true);
        Text(st < 0 ? L"не удалось узнать" : st ? yes : no, Rc(x, cy + 20, cwid - 10, 24), 14, C(st < 0 ? DIM : st ? GREEN : YELLOW), 600, AL_LEFT, true);
    };
    cell(0, L"Драйвер Vanguard", g.installed ? (g.driverRunning ? 1 : 0) : 0, L"работает", g.installed ? L"не запущен — перезагрузите ПК" : L"не установлен");
    cell(1, L"TPM 2.0", g.tpm2, L"включён", L"нет или выключен в BIOS");
    cell(2, L"Secure Boot", g.secureBoot, L"включён", L"выключен в BIOS");
    cell(3, L"Целостность памяти", g.hvci, L"включена", L"выключена");
    if (vbs >= 0 && Button(Id(L"vlvbs"), Rc(X0 + 20, cy + 58, 200, 38), L"Вернуть защиту", BTN_SECONDARY, !g_busy, L"\xE7A7")) {
        int i = vbs; StartTask(L"Возвращаю защиту…", [i] { RevertTweak(Tweaks()[i]); g_needReboot = true; Log(L"✔ Защита возвращена — перезагрузите компьютер"); });
    }
    y += vh + 16;

    // --- что сделать в самой игре
    std::vector<std::wstring> tips;
    if (Sys().gpu.find(L"NVIDIA") != std::wstring::npos) tips.push_back(L"Видео → Общие → NVIDIA Reflex: «Вкл. + ускорение» — меньше задержка мыши");
    tips.push_back(L"Видео → Качество графики: выключите виньетку, свечение, искажение и тени от своего оружия; многопоточный рендеринг — включите");
    tips.push_back(L"Видео → Общие: все лимиты FPS выключите. Если кадры скачут, поставьте лимит чуть ниже того, что ПК держит в бою");
    if (Sys().monHz > 0 && Sys().monMaxHz > Sys().monHz) tips.push_back(Fmt(L"Монитор работает на %d Гц, а умеет %d — исправьте в «Возможных проблемах»", Sys().monHz, Sys().monMaxHz));
    if (Sys().ramModules == 1) tips.push_back(L"У вас одна планка ОЗУ. VALORANT упирается в процессор и память, вторая такая же планка заметно поднимет минимальный FPS");
    tips.push_back(L"Проверьте результат на стрельбище: Alt+Tab и фоновые видео снижают FPS сильнее любых настроек");
    float th = 50; for (auto& t : tips) th += TextH(t, CW - 60, 13) + 10;
    Card(Rc(X0, y, CW, th + 6));
    Text(L"Сделайте в самой игре — программа это не меняет", Rc(X0 + 20, y + 14, CW - 40, 22), 13, C(MUTED), 600, AL_LEFT, true);
    float ty = y + 46;
    for (auto& t : tips) {
        float h = TextH(t, CW - 60, 13);
        Circle(X0 + 25, ty + 9, 3, C(ACC1));
        Text(t, Rc(X0 + 40, ty, CW - 60, h + 4), 13, C(0xD5D8E2), 400, AL_LEFT, false, true);
        ty += h + 10;
    }
    y += th + 22;
    y = MatchCard(y);
    EndScroll(y);
}

// ============================================================ интернет
static std::mutex g_netMx;
static SpeedResult g_speed;
static bool g_speedDone = false;
static double g_speedNow = 0;
static std::atomic<bool> g_speedRun{ false }, g_dnsRun{ false };
static std::vector<int> g_netDnsLat;
static std::vector<NetConn> g_conns;
static std::wstring g_curDns;
static std::atomic<ULONGLONG> g_connT{ 0 };

static void NetCardTitle(float x, float y, const wchar_t* icon, const std::wstring& title) {
    FillAccent(Rc(x + 20, y + 18, 38, 38), 11, 0.18f);
    Text(icon, Rc(x + 20, y + 18, 38, 38), 16, C(ACC1), 400, AL_CENTER, true, false, F_ICON);
    Text(title, Rc(x + 70, y + 18, 400, 38), 15.5f, C(TEXT), 700, AL_LEFT, true);
}

static void PageNet() {
    float y = PageHeader(L"Интернет", L"Подключение, скорость, пинг, DNS и сетевые твики");
    std::vector<int> idx; int tot = 0, ap = 0;
    for (int i = 0; i < (int)Tweaks().size(); i++) { auto& t = Tweaks()[i]; if (t.cat != CAT_NET) continue; idx.push_back(i); if (t.available) { tot++; if (t.applied) ap++; } }
    float w1 = ButtonW(L"Оптимизировать интернет", L"\xE945");
    if (Button(Id(L"netopt"), Rc(X1 - w1, Y0 + 8, w1, 38), L"Оптимизировать интернет", BTN_PRIMARY, !g_busy, L"\xE945")) {
        // рекомендуемые и безопасные твики; спорные (Nagle, offload и т.п.) оставляем на выбор пользователя
        std::vector<int> l; for (int i : idx) { auto& t = Tweaks()[i]; if (t.available && (IsRecommended(t) || t.risk == RISK_SAFE)) l.push_back(i); }
        SelectedToast(SelectMany(l));
    }
    float w0 = ButtonW(L"Максимум для игр", L"\xE7FC");
    int ngOn = 0, ngTot = 0; auto ng = TweakIdx(NET_GAME_TWEAKS, &ngOn, &ngTot);
    if (Button(Id(L"netgame"), Rc(X1 - w1 - 8 - w0, Y0 + 8, w0, 38), L"Максимум для игр", BTN_SECONDARY, !g_busy && !ng.empty(), L"\xE7FC"))
        Confirm(L"Максимум для игр", Fmt(L"Включится %d из %d сетевых твиков: пакеты обрабатываются сразу, без пачек и экономии энергии, трафик игр получает приоритет, обновления не забивают канал.\n\nМеньше задержка и разброс пинга, чуть выше нагрузка на процессор. Расстояние до сервера и проблемы провайдера твики не исправят. Нужна перезагрузка.", (int)ng.size(), ngTot),
                L"Включить", [ng] { for (int i : ng) g_sel.erase(i); StartTask(L"Сеть для игр…", [ng] { ApplyList(ng, true); Log(Fmt(L"✔ Сеть настроена для игр: твиков — %d. Перезагрузите компьютер", (int)ng.size())); }); });
    w1 += w0 + 8;
    int pend = SelInCat(CAT_NET);
    Text(pend ? Fmt(L"Включено %d из %d · выбрано %d", ap, tot, pend) : Fmt(L"Включено %d из %d", ap, tot), Rc(X1 - w1 - 270, Y0 + 8, 258, 38), 12.5f, C(MUTED), 500, AL_RIGHT, true);

    if (GetTickCount64() - g_connT > 3000) { g_conns = ActiveConnections(); g_curDns = CurrentDns(); g_connT = GetTickCount64(); }
    SpeedResult sp; bool spDone; double spNow; std::vector<int> lat;
    { std::lock_guard<std::mutex> lk(g_netMx); sp = g_speed; spDone = g_speedDone; spNow = g_speedNow; lat = g_netDnsLat; }

    BeginScroll(Id(L"scroll", P_NET), Rc(X0 - 4, y, CW + 12, Y1 - y));
    // --- подключение + тест скорости
    float wl = (CW - 16) * 0.48f, wr = CW - 16 - wl, ch = 236;
    {
        Card(Rc(X0, y, wl, ch));
        const NetConn* c = nullptr; for (auto& x : g_conns) if (!x.virt) { c = &x; break; }
        if (!c && !g_conns.empty()) c = &g_conns[0];
        NetCardTitle(X0, y, c && c->wifi ? L"\xE701" : L"\xE839", L"Подключение");
        float ry = y + 72;
        auto kv = [&](const std::wstring& k, const std::wstring& v, uint32_t col) {
            Text(k, Rc(X0 + 20, ry, 130, 24), 12.5f, C(MUTED), 400, AL_LEFT, true);
            Text(v, Rc(X0 + 150, ry, wl - 170, 24), 12.5f, C(col), 600, AL_LEFT, true);
            ry += 27;
        };
        if (!c) { Text(L"Нет подключения к интернету", Rc(X0 + 20, ry, wl - 40, 24), 14, C(RED), 600, AL_LEFT, true); }
        else {
            kv(L"Тип", c->wifi ? L"Wi‑Fi" : c->ethernet ? L"Кабель (Ethernet)" : L"Другое", c->wifi ? YELLOW : TEXT);
            kv(L"Адаптер", c->name, TEXT);
            kv(L"Скорость порта", c->speed ? (c->speed >= 1000000000ull ? Fmt(L"%.1f Гбит/с", c->speed / 1e9) : Fmt(L"%d Мбит/с", (int)(c->speed / 1000000))) : L"—",
               c->ethernet && c->speed && c->speed <= 100000000ull ? YELLOW : TEXT);
            int dp = DnsPresetMatch(g_curDns);
            kv(L"DNS", (g_curDns.empty() ? L"—" : g_curDns) + (dp ? L"  (" + std::wstring(DnsPresetName(dp)) + L")" : L""), TEXT);
            int vpn = 0; for (auto& x : g_conns) if (x.virt) vpn++;
            if (vpn) kv(L"VPN / виртуальные", Fmt(L"%d — могут добавлять пинг", vpn), YELLOW);
            std::wstring hint = c->wifi ? L"Для игр кабель стабильнее Wi‑Fi: меньше скачков пинга." : c->ethernet && c->speed && c->speed <= 100000000ull ? L"Порт на 100 Мбит/с — обычно виноват кабель или порт роутера." : L"";
            if (!hint.empty()) Text(hint, Rc(X0 + 20, y + ch - 36, wl - 40, 22), 12, C(YELLOW), 500, AL_LEFT, true);
        }
    }
    {
        float x = X0 + wl + 16;
        Card(Rc(x, y, wr, ch));
        NetCardTitle(x, y, L"\xEC4A", L"Тест скорости");
        if (Button(Id(L"speedgo"), Rc(x + wr - 20 - 170, y + 18, 170, 36), g_speedRun ? L"Измеряем…" : L"Запустить", BTN_PRIMARY, !g_busy, L"\xE768", 13))
            StartTask(L"Тест скорости…", [] {
                g_speedRun = true; g_progTot = 100;
                { std::lock_guard<std::mutex> lk(g_netMx); g_speedNow = 0; }
                auto r = SpeedTest([](double m, int pct) { g_progCur = pct; { std::lock_guard<std::mutex> lk(g_netMx); g_speedNow = m; } SetBusyText(Fmt(L"Тест скорости: %.0f Мбит/с", m)); });
                { std::lock_guard<std::mutex> lk(g_netMx); g_speed = r; g_speedDone = true; }
                g_speedRun = false;
                if (r.err.empty()) Log(Fmt(L"✔ Скорость загрузки %.0f Мбит/с, пинг %d мс, разброс %d мс", r.mbps, r.ping, r.jitter));
                else Log(L"✗ Тест скорости: " + r.err);
            });
        double show = g_speedRun ? spNow : sp.mbps;
        Text(spDone || g_speedRun ? Fmt(show >= 100 ? L"%.0f" : L"%.1f", show) : L"—", Rc(x + 20, y + 72, 200, 60), 46, C(TEXT), 800, AL_LEFT, true);
        Text(L"Мбит/с — загрузка", Rc(x + 22, y + 132, 200, 20), 12, C(MUTED), 500, AL_LEFT, true);
        float sx = x + 230, sw = wr - 250;
        auto stat = [&](float yy, const std::wstring& k, const std::wstring& v, uint32_t col) {
            Text(k, Rc(sx, yy, sw * 0.5f, 24), 12.5f, C(MUTED), 400, AL_LEFT, true);
            Text(v, Rc(sx + sw * 0.5f, yy, sw * 0.5f, 24), 13, C(col), 700, AL_RIGHT, true);
        };
        if (spDone && sp.err.empty() && !g_speedRun) {
            stat(y + 76, L"Пинг", sp.ping >= 0 ? Fmt(L"%d мс", sp.ping) : L"—", sp.ping < 0 ? RED : sp.ping < 30 ? GREEN : sp.ping < 70 ? YELLOW : RED);
            stat(y + 102, L"Разброс пинга", sp.jitter >= 0 ? Fmt(L"%d мс", sp.jitter) : L"—", sp.jitter < 0 ? DIM : sp.jitter <= 5 ? GREEN : sp.jitter <= 15 ? YELLOW : RED);
            stat(y + 128, L"Потери", Fmt(L"%d%%", sp.loss), sp.loss ? RED : GREEN);
            std::wstring verdict = sp.loss ? L"Есть потери пакетов — в играх будут «телепорты». Проверьте кабель/Wi‑Fi и роутер."
                                 : sp.jitter > 15 ? L"Пинг сильно скачет: обычно это Wi‑Fi или загрузка в фоне (торрент, обновления, стрим)."
                                 : sp.ping >= 70 ? L"Пинг до ближайшего сервера высокий — проблема на стороне провайдера или маршрута."
                                 : L"Соединение стабильное, для игр подходит.";
            Text(verdict, Rc(x + 20, y + 162, wr - 40, 40), 12, C(0xD5D8E2), 400, AL_LEFT, false, true);
        } else if (spDone && !sp.err.empty() && !g_speedRun) Text(sp.err, Rc(x + 20, y + 162, wr - 40, 40), 12.5f, C(RED), 500, AL_LEFT, false, true);
        else Text(L"Скачиваем до 25 МБ с сервера Cloudflare и меряем пинг. Данные о вас не отправляются. Результат может отличаться от speedtest.net — там другой сервер.",
                  Rc(x + 20, y + 162, wr - 40, 54), 12, C(MUTED), 400, AL_LEFT, false, true);
    }
    y += ch + 16;

    // --- DNS
    {
        int cur = DnsPresetMatch(g_curDns), best = lat.empty() ? -1 : FastestDns(lat);
        float rowsH = DnsPresetCount() * 36.f, h = 100 + rowsH + 6;
        Card(Rc(X0, y, CW, h));
        NetCardTitle(X0, y, L"\xE774", L"DNS-сервер");
        Text(L"DNS превращает адреса сайтов в IP. Быстрый DNS ускоряет открытие сайтов и запуск лаунчеров, но на пинг в игре не влияет.",
             Rc(X0 + 20, y + 62, CW - 40, 24), 12.5f, C(MUTED), 400, AL_LEFT, true);
        float bw1 = ButtonW(L"Замерить", L"\xE9D9", 13), bw2 = ButtonW(L"Поставить самый быстрый", L"\xE945", 13);
        if (Button(Id(L"dnsmeasure"), Rc(X1 - 20 - bw2 - 8 - bw1, y + 18, bw1, 36), g_dnsRun ? L"Замеряем…" : L"Замерить", BTN_SECONDARY, !g_busy, L"\xE9D9", 13))
            StartTask(L"Замер DNS…", [] { g_dnsRun = true; auto l = DnsLatency(); { std::lock_guard<std::mutex> lk(g_netMx); g_netDnsLat = l; } g_dnsRun = false; Log(L"✔ Задержка DNS-серверов измерена"); });
        if (Button(Id(L"dnsbest"), Rc(X1 - 20 - bw2, y + 18, bw2, 36), L"Поставить самый быстрый", BTN_PRIMARY, !g_busy && best > 0 && best != cur, L"\xE945", 13)) {
            int b = best;
            StartTask(L"Меняю DNS…", [b] { std::wstring err; if (SetDnsPreset(b, err)) Log(std::wstring(L"✔ DNS: ") + DnsPresetName(b)); else Log(L"✗ DNS: " + err); g_connT = 0; });
        }
        float ry = y + 96;
        for (int i = 0; i < DnsPresetCount(); i++) {
            if (i) LineH(X0 + 20, X1 - 20, ry - 2, C(BORDER, 0.6f));
            Text(DnsPresetName(i), Rc(X0 + 20, ry, 280, 32), 13, C(TEXT), 600, AL_LEFT, true);
            if (i == cur) Badge(X0 + 20 + TextW(DnsPresetName(i), 13, 600) + 10, ry + 7, L"сейчас", C(0x6FE3B0), C(0x16352A));
            if (i == best) Badge(X0 + 380, ry + 7, L"самый быстрый", C(AccText()), C(AccTint()));
            int ms = i < (int)lat.size() ? lat[i] : -1;
            Text(i == 0 ? L"серверы провайдера" : ms >= 0 ? Fmt(L"%d мс", ms) : lat.empty() ? L"—" : L"нет ответа", Rc(X1 - 20 - 120 - 200, ry, 190, 32), 12.5f,
                 i == 0 || ms < 0 ? C(DIM) : ms < 20 ? C(GREEN) : ms < 50 ? C(YELLOW) : C(RED), 600, AL_RIGHT, true);
            if (i != cur && Button(Id(L"dnsset", i), Rc(X1 - 20 - 110, ry + 1, 110, 30), L"Выбрать", BTN_GHOST, !g_busy, nullptr, 12.5f))
                StartTask(L"Меняю DNS…", [i] { std::wstring err; if (SetDnsPreset(i, err)) Log(std::wstring(L"✔ DNS: ") + DnsPresetName(i)); else Log(L"✗ DNS: " + err); g_connT = 0; });
            ry += 36;
        }
        y += h + 16;
    }

    // --- быстрые исправления
    {
        float h = 128;
        Card(Rc(X0, y, CW, h));
        NetCardTitle(X0, y, L"\xE90F", L"Если интернет глючит");
        float bx = X0 + 20, by = y + 72;
        auto btn = [&](const wchar_t* id, const std::wstring& label, const wchar_t* icon, std::function<void()> fn) {
            float w = ButtonW(label, icon, 13);
            if (Button(Id(id), Rc(bx, by, w, 36), label, BTN_SECONDARY, !g_busy, icon, 13)) fn();
            bx += w + 10;
        };
        btn(L"netflush", L"Сбросить DNS-кэш", L"\xE72C", [] { StartTask(L"Сброс DNS-кэша…", [] { RunHidden(L"ipconfig.exe /flushdns"); Log(L"✔ DNS-кэш сброшен"); }); });
        btn(L"netrenew", L"Обновить IP-адрес", L"\xE895", [] {
            Confirm(L"Обновить IP-адрес?", L"Интернет пропадёт на несколько секунд, пока роутер выдаёт адрес заново. Помогает, если пишет «Без доступа к интернету» или сеть «Неопознанная».", L"Обновить",
                    [] { StartTask(L"Обновляю IP-адрес…", [] { RunHidden(L"ipconfig.exe /release", nullptr, 30000); RunHidden(L"ipconfig.exe /renew", nullptr, 60000); RunHidden(L"ipconfig.exe /flushdns"); g_connT = 0; Log(L"✔ IP-адрес обновлён"); }); });
        });
        btn(L"netreset", L"Полный сброс сети", L"\xE7A7", [] {
            Confirm(L"Сбросить сетевые настройки?", L"Будут сброшены Winsock и TCP/IP — помогает, когда интернет есть только в части программ или после вирусов и «ускорителей». Статические IP и настройки VPN-адаптеров, возможно, придётся задать заново. Нужна перезагрузка.",
                    L"Сбросить", [] { StartTask(L"Сброс сети…", [] { RunHidden(L"netsh.exe winsock reset"); RunHidden(L"netsh.exe int ip reset"); RunHidden(L"ipconfig.exe /flushdns"); g_needReboot = true; Log(L"✔ Сеть сброшена — перезагрузите компьютер"); }); }, true);
        });
        btn(L"netdiag", L"Пинг до игровых серверов", L"\xE9D9", [] { g_page = P_DIAG; });
        y += h + 16;
    }

    // --- твики
    {
        const wchar_t* note = L"Скорость тарифа задаёт провайдер — ни одна программа её не увеличит. Твики ниже убирают то, что мешает: фоновые загрузки обновлений, энергосбережение сетевой карты, задержки обработки пакетов. "
                              L"«Оптимизировать интернет» отмечает рекомендуемые и безопасные; спорные (помечены «умеренно») включайте, если есть скачки пинга. Применяются кнопкой «Применить» слева внизу.";
        float nh = TextH(note, CW - 76, 12.5f) + 28;
        R nr = Rc(X0, y, CW, nh);
        Fill(nr, C(CARD2), 14); Stroke(nr, C(BORDER), 14);
        Text(L"\xE946", Rc(X0 + 20, y + 14, 20, 20), 15, C(BLUE), 400, AL_LEFT, true, false, F_ICON);
        Text(note, Rc(X0 + 52, y + 14, CW - 76, nh), 12.5f, C(0xD5D8E2), 400, AL_LEFT, false, true);
        y += nh + 12;
    }
    for (int i : idx) y += DrawTweakRow(i, y, CW);
    EndScroll(y);
}

// ============================================================ возможные проблемы
static void RunProblemFix(const Problem& p) {
    if (p.kind == FIX_PAGE) {
        g_page = p.target == L"clean" ? P_CLEAN : p.target == L"startup" ? P_STARTUP : p.target == L"fortnite" ? P_FORTNITE : P_NET;
        return;
    }
    if (p.kind == FIX_OPEN) {
        size_t b = p.target.find(L'|');
        if (b == std::wstring::npos) OpenTarget(p.target); else OpenTarget(p.target.substr(0, b), L"\"" + p.target.substr(b + 1) + L"\"");
        return;
    }
    if (p.kind != FIX_TASK || !p.fix) return;
    auto go = [p] {
        StartTask(L"Исправляю: " + p.title, [p] {
            std::wstring err;
            bool ok = p.fix(err);
            if (ok && p.reboot) g_needReboot = true;
            FindProblemsWork();
            Log(ok ? L"✔ Исправлено: " + p.title + (p.reboot ? L" (после перезагрузки)" : L"") : L"✗ " + p.title + L": " + err);
        });
    };
    if (p.confirm) Confirm(p.title, p.desc, p.fixLabel, go); else go();
}

static void PageProblems() {
    float y = PageHeader(L"Возможные проблемы", L"Что мешает компьютеру работать быстро и стабильно — и как это исправить");
    int fixable = 0, important = 0;
    for (auto& p : g_problems) { if (p.kind == FIX_TASK && !p.confirm) fixable++; if (p.level == 2) important++; }
    std::wstring l1 = fixable ? Fmt(L"Исправить всё (%d)", fixable) : L"Исправить всё";
    float w1 = ButtonW(l1, L"\xE90F"), w2 = ButtonW(L"Проверить снова", L"\xE72C");
    if (Button(Id(L"pbfixall"), Rc(X1 - w1, Y0 + 8, w1, 38), l1, BTN_PRIMARY, fixable && !g_busy, L"\xE90F")) {
        std::vector<Problem> l; std::wstring list; bool reboot = false;
        for (auto& p : g_problems) if (p.kind == FIX_TASK && !p.confirm) { l.push_back(p); list += L"• " + p.title + L"\n"; reboot |= p.reboot; }
        Confirm(L"Исправить автоматически?", list + (reboot ? L"\nЧасть исправлений заработает после перезагрузки." : L"") + L"\nПроблемы, где нужно ваше решение (перезагрузка, прокси, службы), исправляются отдельно своими кнопками.",
                L"Исправить", [l] {
                    StartTask(L"Исправляю проблемы…", [l] {
                        g_progTot = (int)l.size(); int ok = 0;
                        for (auto& p : l) {
                            SetBusyText(L"Исправляю: " + p.title);
                            std::wstring err;
                            if (p.fix(err)) { ok++; Log(L"✔ " + p.title); if (p.reboot) g_needReboot = true; } else Log(L"✗ " + p.title + L": " + err);
                            g_progCur++;
                        }
                        RefreshTweakStates(); FindProblemsWork();
                        Log(Fmt(L"✔ Исправлено проблем: %d из %d", ok, (int)l.size()));
                    });
                });
    }
    if (Button(Id(L"pbrecheck"), Rc(X1 - w1 - 8 - w2, Y0 + 8, w2, 38), L"Проверить снова", BTN_SECONDARY, !g_busy, L"\xE72C"))
        StartTask(L"Ищу проблемы…", [] {
            RefreshTweakStates(); FindProblemsWork();
            int n; { std::lock_guard<std::mutex> lk(g_pendMx); n = (int)g_pendProblems.size(); }
            Log(n ? Fmt(L"🔍 Найдено возможных проблем: %d", n) : L"🔍 Проблем не найдено");
        });
    if (g_problemsChecked && !g_problems.empty())
        Text(Fmt(L"Важных: %d · желательно исправить: %d", important, (int)g_problems.size() - important), Rc(X1 - w1 - w2 - 16 - 330, Y0 + 8, 318, 38), 12.5f, C(MUTED), 500, AL_RIGHT, true);

    BeginScroll(Id(L"scroll", P_PROBLEMS), Rc(X0 - 4, y, CW + 12, Y1 - y));
    if (!g_problemsChecked) {
        Spinner(X0 + CW / 2, y + 60, 12);
        Text(L"Проверяем компьютер…", Rc(X0, y + 84, CW, 28), 15, C(MUTED), 500, AL_CENTER, true);
        EndScroll(y + 130); return;
    }
    if (g_problems.empty()) {
        Text(L"\xE73E", Rc(X0, y + 30, CW, 50), 40, C(GREEN), 400, AL_CENTER, true, false, F_ICON);
        Text(L"Проблем не найдено", Rc(X0, y + 86, CW, 28), 18, C(TEXT), 700, AL_CENTER, true);
        Text(L"Проверены: частота монитора, память, драйверы и устройства, место на диске, файл подкачки, буферы ввода, схема питания, службы обновлений, подключение, прокси, hosts, настройки TCP, защита и состояние дисков.",
             Rc(X0 + 80, y + 120, CW - 160, 50), 13, C(MUTED), 400, AL_CENTER, false, true);
        EndScroll(y + 190); return;
    }
    for (int i = 0; i < (int)g_problems.size(); i++) {
        const Problem& p = g_problems[i];
        const wchar_t* ic = p.kind == FIX_TASK ? L"\xE90F" : p.kind == FIX_PAGE ? L"\xE72A" : L"\xE8A7";
        float bwid = p.kind == FIX_NONE ? 0.f : ButtonW(p.fixLabel, ic, 12.5f);
        float tw = CW - 56 - 24 - (p.kind == FIX_NONE ? 150 : bwid + 24);
        float dh = TextH(p.desc, tw, 12.5f), h = 16 + 24 + 6 + dh + 18;
        uint32_t col = p.level == 2 ? YELLOW : BLUE;
        Card(Rc(X0, y, CW, h));
        Fill(Rc(X0, y + 14, 3, h - 28), C(col), 1.5f);
        Text(p.level == 2 ? L"\xE7BA" : L"\xE946", Rc(X0 + 22, y + 16, 24, 24), 16, C(col), 400, AL_LEFT, true, false, F_ICON);
        Text(p.title, Rc(X0 + 56, y + 16, tw, 24), 14.5f, C(TEXT), 600, AL_LEFT, true);
        Text(p.desc, Rc(X0 + 56, y + 44, tw, dh + 2), 12.5f, C(MUTED), 400, AL_LEFT, false, true);
        if (p.kind != FIX_NONE) {
            if (Button(Id(L"pbfix", i), Rc(X1 - 20 - bwid, y + h / 2 - 18, bwid, 36), p.fixLabel, p.kind == FIX_TASK ? BTN_PRIMARY : BTN_SECONDARY, !g_busy, ic, 12.5f)) {
                Problem cp = p; RunProblemFix(cp);
            }
        } else Badge(X1 - 20 - TextW(L"только вручную", 11, 600) - 14, y + h / 2 - 10, L"только вручную", C(MUTED), C(TRACK));
        y += h + 10;
    }
    EndScroll(y);
}

// ============================================================ онбординг: новичок или профи
static int LoadMode() { DWORD v = 0; RegReadDword(HKEY_CURRENT_USER, L"Software\\PCOptimizer", L"Mode", v); return (int)v; }
static void SaveMode(int m) { RegWriteDword(HKEY_CURRENT_USER, L"Software\\PCOptimizer", L"Mode", (DWORD)m); }

struct QOpt { const wchar_t* icon; const wchar_t* title; const wchar_t* sub; };
struct Question { const wchar_t* text; const wchar_t* hint; bool multi; std::vector<QOpt> opts; int exclusive; };
enum { Q_USE, Q_PC, Q_GAMES, Q_PRIO, Q_USES, Q_APPS, Q_LEVEL, Q_COUNT };
enum { G_FORTNITE, G_CS2, G_VALORANT, G_DOTA, G_APEX, G_MINECRAFT, G_GTA, G_OTHER, G_NONE };
enum { U_XBOX, U_PRINTER, U_SEARCH, U_WSL, U_XBOXVOICE, U_NONE };

static const std::vector<Question>& Questions() {
    static const std::vector<Question> q = {
        { L"Для чего вы чаще всего используете компьютер?", L"Так мы поймём, что важнее оптимизировать", false, {
            { L"\xE7FC", L"Игры", L"Главное — FPS и быстрый отклик" },
            { L"\xE714", L"Игры и стримы", L"OBS, запись, Discord во время игры" },
            { L"\xE8A5", L"Работа и учёба", L"Браузер, документы, видеозвонки" },
            { L"\xE80F", L"Всё понемногу", L"Игры, фильмы, интернет" } }, -1 },
        { L"Какой у вас компьютер?", L"", false, {
            { L"\xE7F4", L"Настольный ПК", L"Системный блок и монитор" },
            { L"\xE7F8", L"Ноутбук", L"Сохраним время работы от батареи" } }, -1 },
        { L"В какие игры вы играете?", L"Можно выбрать несколько", true, {
            { L"\xE7FC", L"Fortnite", L"" }, { L"\xE7FC", L"CS2", L"" }, { L"\xE7FC", L"Valorant", L"" },
            { L"\xE7FC", L"Dota 2", L"" }, { L"\xE7FC", L"Apex Legends", L"" }, { L"\xE7FC", L"Minecraft", L"" },
            { L"\xE7FC", L"GTA V", L"" }, { L"\xE7FC", L"Другие игры", L"" }, { L"\xE711", L"Не играю", L"" } }, G_NONE },
        { L"Что для вас важнее в играх?", L"От этого зависят настройки графики в самих играх", false, {
            { L"\xE945", L"Максимум FPS", L"Картинка проще, зато очень плавно" },
            { L"\xE9D9", L"Баланс", L"Хороший FPS и нормальная графика" },
            { L"\xE790", L"Красивая картинка", L"Графику в играх не трогаем" } }, -1 },
        { L"Чем из этого вы пользуетесь?", L"Это мы точно не будем отключать", true, {
            { L"\xE7FC", L"Xbox / Game Pass", L"Приложение Xbox и игры по подписке" },
            { L"\xE749", L"Принтер", L"Печать документов и «Печать в PDF»" },
            { L"\xE721", L"Поиск файлов Windows", L"Поиск по содержимому в проводнике" },
            { L"\xE756", L"WSL, Docker, эмуляторы", L"BlueStacks, LDPlayer, виртуальные машины" },
            { L"\xE720", L"Голосовой чат Xbox", L"Пати в приложении Xbox" },
            { L"\xE711", L"Ничем из этого", L"" } }, U_NONE },
        { L"Удалить встроенный мусор Windows?", L"Новости, Solitaire, Clipchamp, Cortana, «Советы» и другие приложения, которые почти никто не открывает", false, {
            { L"\xE74D", L"Да, удалить", L"Вернуть можно из Microsoft Store" },
            { L"\xE711", L"Нет, оставить", L"Приложения останутся как есть" } }, -1 },
        { L"Насколько смело оптимизировать?", L"Любой вариант можно откатить одной кнопкой", false, {
            { L"\xE72E", L"Осторожно", L"Только самые безопасные настройки" },
            { L"\xE73E", L"Рекомендуемо", L"Проверенный набор — лучший выбор" },
            { L"\xE945", L"Максимально", L"Плюс продвинутые твики ради каждого кадра" } }, -1 },
    };
    return q;
}

struct Answers { int single[Q_COUNT]; std::set<int> multi[Q_COUNT]; };
static Answers g_ans;
static int g_q = 0, g_qShow = 0, g_qDir = 1;
static ULONGLONG g_advanceAt = 0;

static void ResetAnswers() {
    for (int i = 0; i < Q_COUNT; i++) { g_ans.single[i] = -1; g_ans.multi[i].clear(); }
    g_ans.single[Q_PC] = Sys().laptop ? 1 : 0;
    g_q = 0; g_qShow++; g_qDir = 1; g_advanceAt = 0;
}
static bool PlaysGames() { return !g_ans.multi[Q_GAMES].empty() && !g_ans.multi[Q_GAMES].count(G_NONE); }
static int NextQ(int q) { q++; if (q == Q_PRIO && !PlaysGames()) q++; return q; }
static int PrevQ(int q) { q--; if (q == Q_PRIO && !PlaysGames()) q--; return q; }
static void AdvanceQ() {
    int n = NextQ(g_q);
    if (n >= Q_COUNT) { g_ob = OB_PLAN; return; }
    g_q = n; g_qDir = 1; g_qShow++;
}

// ---- план по ответам
struct Plan { std::vector<int> tweaks; bool fortnite = false; int apps = 0; };
static int TweakIndex(const wchar_t* id) {
    for (int i = 0; i < (int)Tweaks().size(); i++) if (Tweaks()[i].id == id) return i;
    return -1;
}
static Plan BuildPlan() {
    Plan p; auto& A = g_ans;
    bool laptop = A.single[Q_PC] == 1;
    int level = A.single[Q_LEVEL] < 0 ? 1 : A.single[Q_LEVEL];
    auto uses = [&](int u) { return A.multi[Q_USES].count(u) > 0; };
    std::set<int> added;
    auto add = [&](int i) {
        if (i < 0 || added.count(i)) return false;
        auto& t = Tweaks()[i];
        if (!t.available || t.applied || (t.desktopOnly && laptop)) return false;
        added.insert(i); p.tweaks.push_back(i); return true;
    };
    for (int i = 0; i < (int)Tweaks().size(); i++) {
        auto& t = Tweaks()[i];
        if (t.cat == CAT_EXPERT || !t.rec) continue;
        if (t.cat == CAT_APPS) { if (A.single[Q_APPS] == 0 && add(i)) p.apps++; continue; }
        if (level == 0 && t.risk != RISK_SAFE) continue;
        add(i);
    }
    if (PlaysGames() && level >= 1) add(TweakIndex(L"games.prio"));
    if (level == 2) {
        for (auto id : { L"perf.boost", L"perf.priosep", L"net.nicpower", L"exp.dyntick", L"exp.msi", L"svc.pca", L"svc.trkwks", L"svc.wpc", L"svc.payments" })
            add(TweakIndex(id));
        if (Sys().ramTotal >= (15ull << 30)) add(TweakIndex(L"mem.pagingexec"));
        const std::wstring& g = Sys().gpu;
        if (g.find(L"RTX") != std::wstring::npos || g.find(L"RX 6") != std::wstring::npos || g.find(L"RX 7") != std::wstring::npos ||
            g.find(L"RX 9") != std::wstring::npos || g.find(L"Arc") != std::wstring::npos) add(TweakIndex(L"gpu.hags"));
        if (!uses(U_PRINTER)) add(TweakIndex(L"svc.print"));
        if (!uses(U_XBOX) && !uses(U_XBOXVOICE)) { add(TweakIndex(L"svc.xbox")); add(TweakIndex(L"svc.iphlp")); }
    }
    if (A.multi[Q_GAMES].count(G_FORTNITE) && g_fn.iniFound && !g_fn.perfMode && A.single[Q_PRIO] == 0) p.fortnite = true;
    return p;
}

struct ObResult { int tweaks = 0; uint64_t freed = 0; bool fnPlanned = false, fnDone = false; std::wstring fnErr; };
static ObResult g_obRes;
static void RunPlan(Plan p) {
    std::vector<int> cl;
    for (int i = 0; i < (int)Cleaners().size(); i++) if (Cleaners()[i].sel) cl.push_back(i);
    g_ob = OB_RUN;
    StartTask(L"Создаю точку восстановления…", [p, cl] {
        ObResult r; r.fnPlanned = p.fortnite;
        g_progTot = (int)(p.tweaks.size() + cl.size() + (p.fortnite ? 2 : 1)); g_progCur = 0;
        Log(L"═══ Оптимизация по опросу ═══");
        CreateRestorePoint(); g_progCur++;
        for (int i : p.tweaks) {
            Tweak& t = Tweaks()[i];
            SetBusyText(L"Применяю: " + t.title); Log(L"→ " + t.title);
            ApplyTweak(t); r.tweaks++; g_progCur++;
        }
        for (int i : cl) {
            Cleaner& c = Cleaners()[i];
            SetBusyText(L"Очистка: " + c.title); r.freed += RunCleaner(c); g_progCur++;
        }
        if (p.fortnite) {
            SetBusyText(L"Настраиваю Fortnite…");
            r.fnDone = FortniteApplyMax(r.fnErr);
            Log(r.fnDone ? L"✔ Fortnite: профиль «Максимум FPS» применён" : L"✗ Fortnite: " + r.fnErr);
            g_progCur++;
        }
        Log(Fmt(L"✔ Готово: применено твиков — %d, освобождено — %s", r.tweaks, FormatSize(r.freed).c_str()));
        g_needReboot = true;
        g_obRes = r;
    });
}

// ---- отрисовка
static void ObBackground() {
    Fill(Rc(0, 0, W, H), C(BG));
    Glow(W * 0.16f, H * 0.08f, 560, ACC1, 0.20f);
    Glow(W * 0.92f, H * 0.98f, 600, ACC2, 0.12f);
    FillBrand(Rc(28, 16, 30, 30), 9);
    Text(L"\xE945", Rc(28, 16, 30, 30), 14, C(0xFFFFFF), 400, AL_CENTER, true, false, F_ICON);
    Text(L"FullOptimizer", Rc(68, 16, 200, 30), 14, C(TEXT), 700, AL_LEFT, true);
    WindowButtons();
}

static bool ModeCard(int k, float x, float y, float w, float h, const wchar_t* icon, const wchar_t* title, const wchar_t* desc,
                     std::initializer_list<const wchar_t*> bullets, const wchar_t* footer) {
    uint64_t id = Id(L"modecard", k);
    bool click = Clickable(id, Rc(x, y, w, h));
    float hv = std::min(HoverAnim(id, Rc(x, y, w, h)), 1.f);
    uint32_t acc = k == 0 ? ACC1 : ACC2;
    R r = Rc(x, y - 6 * hv, w, h);
    if (hv > 0.01f) Glow(x + w / 2, r.top + h / 2, w * 0.75f, acc, 0.14f * hv);
    Fill(r, Mix(C(CARD), C(0x1C2133), hv), 22);
    Stroke(r, Mix(C(BORDER), C(acc), hv), 22, 1 + hv);
    FillAccent(Rc(x + 32, r.top + 32, 62, 62), 18);
    Text(icon, Rc(x + 32, r.top + 32, 62, 62), 26, C(0xFFFFFF), 400, AL_CENTER, true, false, F_ICON);
    Text(title, Rc(x + 32, r.top + 112, w - 64, 38), 26, C(TEXT), 800, AL_LEFT, true);
    Text(desc, Rc(x + 32, r.top + 154, w - 64, 60), 14, C(0xC5C9D6), 400, AL_LEFT, false, true);
    float by = r.top + 222;
    for (auto b : bullets) {
        Text(L"\xE73E", Rc(x + 32, by, 18, 24), 12, C(AccText()), 400, AL_LEFT, true, false, F_ICON);
        Text(b, Rc(x + 56, by, w - 88, 24), 13.5f, C(0xA8AEC0), 400, AL_LEFT, true);
        by += 28;
    }
    Text(footer, Rc(x + 32, r.bottom - 54, w - 64, 26), 15, Mix(C(AccText()), C(0xFFFFFF), hv), 700, AL_LEFT, true);
    Text(L"\xE72A", Rc(x + w - 62, r.bottom - 54, 30, 26), 15 + 2 * hv, Mix(C(AccText()), C(0xFFFFFF), hv), 400, AL_RIGHT, true, false, F_ICON);
    return click;
}

static void ObChoose() {
    ObBackground();
    float t = AnimFrom(Id(L"obin"), 0, 1, 7);
    float y = 110 + (1 - t) * 24;
    FillBrand(Rc(W / 2 - 38, y, 76, 76), 22);
    Text(L"\xE945", Rc(W / 2 - 38, y, 76, 76), 34, C(0xFFFFFF), 400, AL_CENTER, true, false, F_ICON);
    Text(L"Добро пожаловать в FullOptimizer", Rc(0, y + 98, W, 50), 36, C(TEXT, t), 800, AL_CENTER, true);
    Text(L"Как вы хотите настроить компьютер?", Rc(0, y + 150, W, 26), 17, C(MUTED, t), 400, AL_CENTER, true);
    float cw = 450, ch = 380, gap = 30, x0 = (W - 2 * cw - gap) / 2, cy = y + 210;
    if (ModeCard(0, x0, cy, cw, ch, L"\xE7BE", L"Я новичок",
                 L"Ответьте на несколько простых вопросов — программа сама подберёт безопасные настройки под ваш ПК и игры.",
                 { L"Без сложных терминов", L"Только проверенные твики", L"Всё можно откатить одной кнопкой" }, L"Начать опрос")) {
        g_mode = 1; SaveMode(1); ResetAnswers(); g_ob = OB_QUIZ;
    }
    if (ModeCard(1, x0 + cw + gap, cy, cw, ch, L"\xE943", L"Я профи",
                 L"Полный доступ ко всем твикам, экспериментальным настройкам, автозагрузке и инструментам.",
                 { L"Ручное управление каждым из 150+ твиков", L"bcdedit, VBS, MSI-режим и другое", L"Подробный журнал всех действий" }, L"Открыть панель")) {
        g_mode = 2; SaveMode(2); g_ob = OB_NONE; g_page = P_SCAN;
    }
    Text(L"Режим можно поменять в любой момент — внизу бокового меню", Rc(0, cy + ch + 26, W, 22), 12.5f, C(DIM), 400, AL_CENTER, true);
    {   // подпись создателя
        std::wstring s = APP_NAME L" " APP_VERSION L"  ·  создатель " APP_AUTHOR L"  ·  github.com/Denuver";
        float sw = TextW(s, 12, 500);
        R lr = Rc((W - sw) / 2, H - 40, sw, 22);
        uint64_t lid = Id(L"oblink");
        bool lc = Clickable(lid, lr);
        float lh = std::min(HoverAnim(lid, lr), 1.f);
        Text(s, lr, 12, Mix(C(DIM), C(BLUE), lh), 500, AL_CENTER, true);
        if (lc) OpenTarget(APP_GITHUB);
    }
}

static bool OptionCard(uint64_t id, R r, const QOpt& o, bool selected, bool multi) {
    bool click = Clickable(id, r);
    float hv = std::min(HoverAnim(id, r), 1.f);
    float s = Anim(id ^ 0x5151ull, selected ? 1.f : 0.f, 16.f);
    R rr = Rc(r.left, r.top - 3 * hv, r.right - r.left, r.bottom - r.top);
    float h = rr.bottom - rr.top;
    Fill(rr, Mix(Mix(C(CARD), C(CARD2), hv), C(AccTint()), s), 16);
    Stroke(rr, Mix(Mix(C(BORDER), C(0x3A4058), hv), C(ACC1), s), 16, 1 + s);
    bool hasSub = o.sub && *o.sub;
    float ib = hasSub ? 46 : 36;
    FillAccent(Rc(rr.left + 20, rr.top + (h - ib) / 2, ib, ib), 12, 0.16f + 0.84f * s);
    Text(o.icon, Rc(rr.left + 20, rr.top + (h - ib) / 2, ib, ib), hasSub ? 18 : 15, Mix(C(ACC1), OnAccent(), s), 400, AL_CENTER, true, false, F_ICON);
    float tx = rr.left + 20 + ib + 16, tw = rr.right - tx - 50;
    if (hasSub) {
        Text(o.title, Rc(tx, rr.top + h / 2 - 24, tw, 24), 16, C(TEXT), 700, AL_LEFT, true);
        Text(o.sub, Rc(tx, rr.top + h / 2 + 2, tw, 22), 12.5f, C(MUTED), 400, AL_LEFT, true);
    } else Text(o.title, Rc(tx, rr.top, tw, h), 15, C(TEXT), 600, AL_LEFT, true);
    float ix = rr.right - 38, iy = rr.top + h / 2;
    if (multi) {
        R b = Rc(ix - 11, iy - 11, 22, 22);
        Stroke(b, Mix(C(0x4A5068), C(ACC1), s), 6, 1.5f);
        if (s > 0.01f) { FillAccent(b, 6, s); Text(L"\xE73E", b, 11, OnAccent(s), 400, AL_CENTER, true, false, F_ICON); }
    } else {
        Circle(ix, iy, 11, Mix(C(0x4A5068), C(ACC1), s));
        Circle(ix, iy, 9.5f, Mix(C(CARD), C(AccTint()), s));
        if (s > 0.01f) Circle(ix, iy, 5.5f * s, C(0xFFFFFF));
    }
    return click;
}

static void ObQuiz() {
    ObBackground();
    const Question& Q = Questions()[g_q];
    float cw = 920, x0 = (W - cw) / 2;
    // прогресс
    int shown = 0, total = PlaysGames() || g_ans.multi[Q_GAMES].empty() ? Q_COUNT : Q_COUNT - 1;
    for (int i = 0; i <= g_q; i++) if (!(i == Q_PRIO && !PlaysGames())) shown++;
    Text(Fmt(L"Вопрос %d из %d", shown, total), Rc(x0, 84, 300, 20), 12.5f, C(MUTED), 600, AL_LEFT, true);
    float segW = (cw - (total - 1) * 8) / total;
    for (int i = 0; i < total; i++) {
        R s = Rc(x0 + i * (segW + 8), 110, segW, 6);
        Fill(s, C(TRACK), 3);
        float f = Anim(Id(L"seg", i), i < shown ? 1.f : 0.f, 10.f);
        if (f > 0.01f) FillAccent(Rc(s.left, s.top, segW * f, 6), 3);
    }
    float t = AnimFrom(Id(L"qin", g_qShow), 0, 1, 11);
    float dx = (1 - t) * 50 * g_qDir;
    rt->SetTransform(D2D1::Matrix3x2F::Translation(dx, 0));
    Text(Q.text, Rc(x0, 150, cw, 46), 31, C(TEXT, t), 800, AL_LEFT, true);
    std::wstring hint = Q.hint;
    if (g_q == Q_PC) hint = std::wstring(L"Мы определили: ") + (Sys().laptop ? L"ноутбук" : L"настольный ПК") + L" — проверьте";
    Text(hint, Rc(x0, 198, cw, 44), 15, C(MUTED, t), 400, AL_LEFT, false, true);

    int n = (int)Q.opts.size();
    int cols = (n == 3 || n >= 5) ? 3 : 2;
    bool hasSub = Q.opts[0].sub && *Q.opts[0].sub;
    float ow = (cw - (cols - 1) * 16) / cols, oh = hasSub ? 104 : 66;
    float oy = 262;
    for (int k = 0; k < n; k++) {
        R r = Rc(x0 + (k % cols) * (ow + 16), oy + (k / cols) * (oh + 14), ow, oh);
        bool sel = Q.multi ? g_ans.multi[g_q].count(k) > 0 : g_ans.single[g_q] == k;
        if (OptionCard(Id(L"opt", g_q * 100 + k), r, Q.opts[k], sel, Q.multi) && !g_advanceAt) {
            if (Q.multi) {
                auto& s = g_ans.multi[g_q];
                if (k == Q.exclusive) { s.clear(); s.insert(k); }
                else { s.erase(Q.exclusive); if (s.count(k)) s.erase(k); else s.insert(k); }
            } else { g_ans.single[g_q] = k; g_advanceAt = GetTickCount64() + 320; }
        }
    }
    rt->SetTransform(D2D1::Matrix3x2F::Identity());

    float by = H - 112;
    if (g_q > 0 && Button(Id(L"qback"), Rc(x0, by, 150, 48), L"Назад", BTN_GHOST, true, L"\xE72B", 14)) { g_q = PrevQ(g_q); g_qDir = -1; g_qShow++; g_advanceAt = 0; }
    if (g_q == 0 && Button(Id(L"qback0"), Rc(x0, by, 150, 48), L"Назад", BTN_GHOST, true, L"\xE72B", 14)) g_ob = OB_CHOOSE;
    bool answered = Q.multi ? !g_ans.multi[g_q].empty() : g_ans.single[g_q] >= 0;
    std::wstring nx = NextQ(g_q) >= Q_COUNT ? L"Показать план" : L"Далее";
    if (Button(Id(L"qnext"), Rc(x0 + cw - 210, by, 210, 48), nx, BTN_PRIMARY, answered && !g_advanceAt, L"\xE72A", 14)) AdvanceQ();
    if (g_advanceAt) { if (GetTickCount64() >= g_advanceAt) { g_advanceAt = 0; AdvanceQ(); } animating = true; }
}

static void ObPlan() {
    ObBackground();
    float cw = 1080, x0 = (W - cw) / 2;
    if (g_scanning) {
        Spinner(W / 2, H / 2 - 20, 16);
        Text(L"Заканчиваем сканирование ПК…", Rc(0, H / 2 + 10, W, 30), 16, C(MUTED), 500, AL_CENTER, true);
        return;
    }
    Plan p = BuildPlan();
    float t = AnimFrom(Id(L"planin"), 0, 1, 8);
    Text(L"Ваш план оптимизации", Rc(x0, 76, cw, 46), 31, C(TEXT, t), 800, AL_LEFT, true);
    Text(L"Подобрано по вашим ответам. Исходные значения сохраняются — всё можно вернуть.", Rc(x0, 122, cw, 24), 14.5f, C(MUTED, t), 400, AL_LEFT, true);
    float top = 166, bottom = H - 128, lw = 660, rw = cw - lw - 20;

    // --- список шагов
    Card(Rc(x0, top, lw, bottom - top));
    BeginScroll(Id(L"planscroll"), Rc(x0 + 2, top + 4, lw - 4, bottom - top - 8));
    float y = top + 22;
    auto step = [&](const wchar_t* icon, uint32_t col, const std::wstring& title, const std::wstring& sub) {
        float sh = sub.empty() ? 0 : TextH(sub, lw - 110, 12.5f);
        Circle(x0 + 40, y + 16, 17, C(col, 0.16f));
        Text(icon, Rc(x0 + 23, y, 34, 32), 14, C(col), 400, AL_CENTER, true, false, F_ICON);
        Text(title, Rc(x0 + 72, y + 2, lw - 100, 26), 15, C(TEXT), 700, AL_LEFT, true);
        if (!sub.empty()) Text(sub, Rc(x0 + 72, y + 28, lw - 110, sh + 2), 12.5f, C(MUTED), 400, AL_LEFT, false, true);
        y += 34 + sh + 16;
    };
    step(L"\xE81C", BLUE, L"Точка восстановления", L"Снимок системы на случай, если что-то пойдёт не так");
    for (int c = 0; c < CAT_COUNT; c++) {
        if (c == CAT_APPS) continue;
        std::vector<std::wstring> names;
        for (int i : p.tweaks) if (Tweaks()[i].cat == c) names.push_back(Tweaks()[i].title);
        if (names.empty()) continue;
        std::wstring s;
        for (size_t k = 0; k < names.size() && k < 4; k++) s += (k ? L" · " : L"") + names[k];
        if (names.size() > 4) s += Fmt(L" и ещё %d", (int)names.size() - 4);
        step(CategoryIcon(c), GREEN, Fmt(L"%s — %d", CategoryName(c), (int)names.size()), s);
    }
    if (p.apps) {
        std::wstring s; int k = 0;
        for (int i : p.tweaks) if (Tweaks()[i].cat == CAT_APPS) { if (k < 5) s += (k ? L", " : L"") + Tweaks()[i].title.substr(9); k++; }
        if (k > 5) s += Fmt(L" и ещё %d", k - 5);
        step(L"\xE71D", YELLOW, Fmt(L"Удаление приложений — %d", p.apps), s);
    }
    step(L"\xE74D", BLUE, L"Очистка мусора", L"Около " + FormatSize(g_scan.junk) + L": временные файлы, кэш обновлений, отчёты об ошибках");
    if (p.fortnite) step(L"\xE7FC", 0xB3A2FF, L"Fortnite: профиль «Максимум FPS»", L"Режим производительности, низкие тени и эффекты, без VSync и лимита FPS. Ваши настройки сохранятся в копию.");
    if (p.tweaks.empty() && !p.fortnite)
        step(L"\xE73E", GREEN, L"Твики уже настроены", L"Всё, что подходит под ваши ответы, на этом ПК уже включено. Останется только очистка.");
    EndScroll(y);

    // --- что изменится
    float rx = x0 + lw + 20;
    R rr = Rc(rx, top, rw, bottom - top);
    HeroCard(rr, 18);
    Stroke(rr, C(0xFFFFFF, 0.06f), 18);
    Text(L"Что изменится", Rc(rx + 26, top + 22, rw - 52, 20), 11, C(0xC9CCF0), 700, AL_LEFT, true);
    int total = (int)p.tweaks.size() + (p.fortnite ? 1 : 0) + 2;
    Text(std::to_wstring(total), Rc(rx + 26, top + 46, 120, 64), 54, C(0xFFFFFF), 800, AL_LEFT, true);
    Text(L"изменений", Rc(rx + 26 + TextW(std::to_wstring(total), 54, 800) + 10, top + 72, 160, 30), 15, C(0xC9CCF0), 500, AL_LEFT, true);
    std::vector<std::wstring> lines;
    if (p.fortnite) lines.push_back(L"Fortnite: в 2–3 раза больше FPS за счёт режима производительности");
    else if (g_ans.multi[Q_GAMES].count(G_FORTNITE) && g_fn.perfMode) lines.push_back(L"Fortnite: режим производительности уже включён");
    lines.push_back(L"Windows: меньше фоновой нагрузки и ровнее кадры (+0–5%)");
    if (p.apps) lines.push_back(Fmt(L"Минус %d лишних приложений", p.apps));
    lines.push_back(L"Освободится около " + FormatSize(g_scan.junk));
    if (g_ans.single[Q_PC] == 1) lines.push_back(L"Энергосбережение ноутбука не трогаем");
    float ly = top + 128;
    for (auto& l : lines) {
        float lh = TextH(l, rw - 80, 13.5f);
        Text(L"\xE73E", Rc(rx + 26, ly, 20, 22), 12, C(GREEN), 400, AL_LEFT, true, false, F_ICON);
        Text(l, Rc(rx + 52, ly, rw - 80, lh + 2), 13.5f, C(0xE8EAF5), 400, AL_LEFT, false, true);
        ly += lh + 12;
    }
    bool manual = false;
    for (auto& tp : Sys().tips) if (tp.level == 2 && tp.text.find(L"Fortnite") == std::wstring::npos) {
        if (!manual) { ly += 8; Text(L"Сделайте вручную", Rc(rx + 26, ly, rw - 52, 20), 11, C(YELLOW), 700, AL_LEFT, true); ly += 26; manual = true; }
        float lh = TextH(tp.text, rw - 52, 12.5f);
        Text(tp.text, Rc(rx + 26, ly, rw - 52, lh + 2), 12.5f, C(0xE0D6C0), 400, AL_LEFT, false, true);
        ly += lh + 10;
    }

    float by = H - 100;
    if (Button(Id(L"planback"), Rc(x0, by, 210, 50), L"Изменить ответы", BTN_GHOST, !g_busy, L"\xE72B", 14)) { g_ob = OB_QUIZ; g_qDir = -1; g_qShow++; }
    float pw = 260, sw = ButtonW(L"Открыть полную панель", nullptr, 14);
    if (Button(Id(L"planpanel"), Rc(x0 + cw - pw - 12 - sw, by, sw, 50), L"Открыть полную панель", BTN_SECONDARY, !g_busy, nullptr, 14)) { g_ob = OB_NONE; g_page = P_HOME; }
    if (Button(Id(L"planrun"), Rc(x0 + cw - pw, by, pw, 50), L"Оптимизировать", BTN_PRIMARY, !g_busy, L"\xE945", 16)) RunPlan(p);
}

static void ObRun() {
    ObBackground();
    float cx = W / 2, cy = 320;
    float f = g_progTot ? (float)g_progCur / g_progTot : 0.f;
    float fa = Anim(Id(L"obrun"), f, 6.f);
    Glow(cx, cy, 260, ACC1, 0.10f);
    Ring(cx, cy, 124, 14, fa);
    Text(Fmt(L"%d%%", (int)(fa * 100 + 0.5f)), Rc(cx - 120, cy - 40, 240, 60), 50, C(TEXT), 800, AL_CENTER, true);
    Text(L"оптимизация", Rc(cx - 120, cy + 22, 240, 24), 14, C(MUTED), 500, AL_CENTER, true);
    Text(BusyText(), Rc(80, cy + 170, W - 160, 30), 17, C(TEXT), 600, AL_CENTER, true);
    Text(L"Не выключайте компьютер. Обычно это занимает меньше минуты.", Rc(0, cy + 204, W, 22), 13.5f, C(MUTED), 400, AL_CENTER, true);
    auto lines = LogSnapshot();
    float lw = 760, lx = (W - lw) / 2, ly = cy + 250;
    Card(Rc(lx, ly, lw, 150));
    float yy = ly + 16;
    for (size_t i = lines.size() > 5 ? lines.size() - 5 : 0; i < lines.size(); i++) {
        Text(lines[i], Rc(lx + 20, yy, lw - 40, 22), 12, C(i + 1 == lines.size() ? TEXT : 0x7A8094), 400, AL_LEFT, true, false, F_MONO);
        yy += 24;
    }
}

static void ObDone() {
    ObBackground();
    float t = AnimFrom(Id(L"obdone"), 0, 1, 4.5f);
    float cx = W / 2, cy = 230;
    Glow(cx, cy, 240, GREEN, 0.10f * t);
    Ring(cx, cy, 86, 12, t);
    Text(L"\xE73E", Rc(cx - 60, cy - 60, 120, 120), 46, C(0xFFFFFF, t), 400, AL_CENTER, true, false, F_ICON);
    Text(L"Готово!", Rc(0, cy + 112, W, 54), 40, C(TEXT), 800, AL_CENTER, true);
    Text(L"Компьютер оптимизирован под ваши ответы", Rc(0, cy + 166, W, 26), 16, C(MUTED), 400, AL_CENTER, true);
    auto& r = g_obRes;
    float sw = 240, gap = 18, sx = (W - 3 * sw - 2 * gap) / 2, sy = cy + 216;
    auto stat = [&](int i, const std::wstring& v, const std::wstring& k, D2D1_COLOR_F col) {
        float x = sx + i * (sw + gap);
        Card(Rc(x, sy, sw, 104));
        Text(v, Rc(x, sy + 18, sw, 42), 28, col, 800, AL_CENTER, true);
        Text(k, Rc(x, sy + 62, sw, 22), 13, C(MUTED), 500, AL_CENTER, true);
    };
    stat(0, std::to_wstring(r.tweaks), L"твиков применено", C(TEXT));
    stat(1, FormatSize(r.freed), L"освобождено места", C(BLUE));
    stat(2, r.fnDone ? L"Макс. FPS" : r.fnPlanned ? L"ошибка" : L"—", L"Fortnite", r.fnDone ? C(GREEN) : r.fnPlanned ? C(YELLOW) : C(DIM));
    float ty = sy + 128;
    if (!r.fnErr.empty()) { Text(L"Fortnite: " + r.fnErr, Rc(0, ty, W, 22), 13, C(YELLOW), 500, AL_CENTER, true); ty += 28; }
    Text(L"Перезагрузите компьютер, чтобы все изменения вступили в силу.", Rc(0, ty, W, 24), 14, C(0xE0D6C0), 500, AL_CENTER, true);
    if (r.fnDone) Text(L"После перезагрузки запустите Fortnite — счётчик FPS будет в углу экрана.", Rc(0, ty + 26, W, 22), 13, C(MUTED), 400, AL_CENTER, true);
    float by = H - 120, bw1 = 260, bw2 = ButtonW(L"Перейти в программу", nullptr, 14);
    float bx = (W - bw1 - 14 - bw2) / 2;
    if (Button(Id(L"donereboot"), Rc(bx, by, bw1, 52), L"Перезагрузить сейчас", BTN_PRIMARY, true, L"\xE777", 15))
        Confirm(L"Перезагрузить компьютер?", L"Сохраните открытые документы — компьютер перезагрузится через 5 секунд.", L"Перезагрузить",
                [] { RunHidden(L"shutdown.exe /r /t 5"); });
    if (Button(Id(L"donego"), Rc(bx + bw1 + 14, by, bw2, 52), L"Перейти в программу", BTN_SECONDARY, true, nullptr, 14)) { g_ob = OB_NONE; g_page = P_HOME; }
}

static void DrawOnboarding() {
    switch (g_ob) {
    case OB_CHOOSE: ObChoose(); break;
    case OB_QUIZ:   ObQuiz(); break;
    case OB_PLAN:   ObPlan(); break;
    case OB_RUN:    ObRun(); break;
    case OB_DONE:   ObDone(); break;
    }
}

// ============================================================ модальное окно
// ============================================================ быстрый поиск Ctrl+K (2.9)
// Ищет разом по разделам, твикам, инструментам, программам магазина и действиям; Enter — открыть, Esc — закрыть.
enum PalKind { PK_PAGE, PK_ACTION, PK_TOOL, PK_TWEAK, PK_PKG };
struct PalItem { int kind = 0, ref = 0, score = 0; std::wstring title, sub; const wchar_t* icon = L""; };
struct PalPage { int page; const wchar_t* icon; const wchar_t* title; const wchar_t* keys; };
static const PalPage PAL_PAGES[] = {
    { P_HOME, L"\xE80F", L"Главная", L"дом здоровье оценка оптимизация" },
    { P_MONITOR, L"\xE9D2", L"Монитор", L"нагрузка графики процессы диспетчер задач что грузит видеокарта сеть" },
    { P_SCAN, L"\xE721", L"Сканирование", L"проверка анализ" },
    { P_PROBLEMS, L"\xE7BA", L"Возможные проблемы", L"ошибки исправить герцы xmp" },
    { P_GAMES, L"\xE7FC", L"Игровой буст", L"игры fps" },
    { P_FPS, L"\xE9D9", L"Замер FPS", L"тест бенчмарк до после сравнить твики кадры автопроверка" },
    { P_FORTNITE, L"\xE7FC", L"Fortnite", L"фортнайт" },
    { P_VALORANT, L"\xE7FC", L"Valorant буст", L"валорант vanguard riot античит" },
    { P_NET, L"\xE774", L"Интернет", L"сеть dns скорость пинг wi-fi" },
    { P_CLEAN, L"\xE74D", L"Очистка", L"мусор кэш temp место диск" },
    { P_STARTUP, L"\xE7E8", L"Автозагрузка", L"автозапуск запуск windows" },
    { P_INSTALL, L"\xE896", L"Магазин программ", L"установить winget обновления программы" },
    { P_TOOLS, L"\xE90F", L"Инструменты", L"утилиты" },
    { P_UNINST, L"\xE738", L"Удаление программ", L"деинсталлятор удалить приложение остатки реестр uninstall" },
    { P_DIAG, L"\xE9D9", L"Диагностика", L"пинг большие файлы диски smart здоровье ssd температура износ" },
    { P_THEME, L"\xE790", L"Оформление", L"тема цвет масштаб новый год снег" },
    { P_LOG, L"\xE8A5", L"Журнал", L"лог история" },
    { P_INFO, L"\xE946", L"Важно знать", L"справка помощь" },
};
static int PalScore(const std::wstring& title, const std::wstring& hay, const std::wstring& q) {
    if (q.empty()) return 1;
    std::wstring t = LowerW(title), h = LowerW(hay);
    int sc = 0;
    size_t pos = 0;
    while (pos < q.size()) {
        size_t e = q.find(L' ', pos); if (e == std::wstring::npos) e = q.size();
        std::wstring w = q.substr(pos, e - pos);
        pos = e + 1;
        if (w.empty()) continue;
        if (t.compare(0, w.size(), w) == 0) sc += 30;               // название начинается с запроса
        else if (t.find(L" " + w) != std::wstring::npos || t.find(L"«" + w) != std::wstring::npos) sc += 20;   // с начала слова
        else if (t.find(w) != std::wstring::npos) sc += 12;
        else if (h.find(w) != std::wstring::npos) sc += 4;           // в описании или ключевых словах
        else return 0;
    }
    if (t == q) sc += 50;
    return sc;
}
static const std::vector<PalItem>& PalResults() {
    static std::vector<PalItem> res;
    static std::wstring lastQ = L"\x1";
    static int lastShown = -1;
    if (lastQ == g_palQ && lastShown == g_palShown) return res;
    lastQ = g_palQ; lastShown = g_palShown;
    res.clear();
    std::wstring q = LowerW(g_palQ);
    while (!q.empty() && q.back() == L' ') q.pop_back();
    auto add = [&](int kind, int ref, const std::wstring& title, const std::wstring& sub, const wchar_t* icon, const std::wstring& keys) {
        int sc = PalScore(title, sub + L" " + keys, q);
        if (!sc) return;
        PalItem it; it.kind = kind; it.ref = ref; it.title = title; it.sub = sub; it.icon = icon; it.score = sc;
        res.push_back(it);
    };
    for (auto& p : PAL_PAGES) add(PK_PAGE, p.page, p.title, L"Раздел", p.icon, p.keys);
    for (int c = 0; c < CAT_COUNT; c++) {
        if (c == CAT_NET || (g_mode == 1 && c == CAT_EXPERT)) continue;
        add(PK_PAGE, P_CAT0 + c, CategoryName(c), L"Раздел твиков", CategoryIcon(c), CategoryDesc(c));
    }
    add(PK_ACTION, 0, L"Полная оптимизация", L"Точка восстановления, рекомендуемые твики и очистка", L"\xE945", L"оптимизировать всё один клик ускорить");
    add(PK_ACTION, 1, L"Сканировать заново", L"Проверить твики, мусор, автозагрузку и игры", L"\xE721", L"скан проверка");
    add(PK_ACTION, 2, g_sideCollapsed ? L"Развернуть меню" : L"Свернуть меню", L"Боковое меню: значки или полные названия", L"\xE76B", L"боковая панель компактно");
    if (!q.empty()) {   // без запроса — только разделы и действия, иначе список огромный
        for (int i = 0; i < (int)(sizeof TOOLS / sizeof TOOLS[0]); i++)
            add(PK_TOOL, i, TOOLS[i].title, TOOLS[i].desc, TOOLS[i].icon, TOOLS[i].keys ? TOOLS[i].keys : L"");
        for (int i = 0; i < (int)Tweaks().size(); i++) {
            auto& t = Tweaks()[i];
            if (g_mode == 1 && t.cat == CAT_EXPERT) continue;
            add(PK_TWEAK, i, t.title, t.desc, CategoryIcon(t.cat), CategoryName(t.cat));
        }
        auto& pk = Packages();
        for (int i = 0; i < (int)pk.size(); i++) add(PK_PKG, i, pk[i].name, pk[i].desc, L"\xE896", pk[i].id);
        std::stable_sort(res.begin(), res.end(), [](const PalItem& a, const PalItem& b) { return a.score != b.score ? a.score > b.score : a.kind < b.kind; });
        if (res.size() > 60) res.resize(60);
    }
    return res;
}
static const wchar_t* PalKindName(const PalItem& it) {
    switch (it.kind) {
    case PK_PAGE: return L"раздел";
    case PK_ACTION: return L"действие";
    case PK_TOOL: return L"инструмент";
    case PK_TWEAK: return CategoryName(Tweaks()[it.ref].cat);
    default: return L"магазин";
    }
}
static void PalExec(const PalItem& it) {
    g_palOpen = false;
    switch (it.kind) {
    case PK_PAGE: if (g_page != it.ref) g_search.clear(); g_page = it.ref; break;
    case PK_TWEAK: {
        auto& t = Tweaks()[it.ref];
        g_search.clear();
        g_page = t.cat == CAT_NET ? P_NET : P_CAT0 + t.cat;
        g_focusTweak = it.ref; g_focusPending = true; g_focusAt = GetTickCount64();
        break;
    }
    case PK_TOOL: g_page = P_TOOLS; g_search = TOOLS[it.ref].title; ResetScroll(Id(L"scroll", P_TOOLS)); break;
    case PK_PKG: ShowStore(-1); g_search = Packages()[it.ref].name; break;
    case PK_ACTION:
        if (it.ref == 0) {
            int ap = 0, tot = RecTotal(ap);
            Confirm(L"Полная оптимизация",
                    Fmt(L"Будет создана точка восстановления, применено %d рекомендуемых твиков и очищен мусор (отмеченное во вкладке «Очистка»).\n\nВсе изменения можно откатить кнопкой «Откатить всё».", tot - ap),
                    L"Оптимизировать", DoFullOptimize);
        } else if (it.ref == 1) StartScan();
        else if (it.ref == 2) { g_sideCollapsed = !g_sideCollapsed; SaveSettings(); }
        break;
    }
}
static bool g_palEnter = false;   // Enter нажат — выполнить выбранное в следующем кадре
static void DrawPalette() {
    if (!g_palOpen) return;
    float a = AnimFrom(Id(L"palin", g_palShown), 0.f, 1.f, 18.f);
    Fill(Rc(0, 0, W, H), C(0x05060A, 0.55f * a));
    const auto& items = PalResults();
    int n = (int)items.size();
    if (g_palSel >= n) g_palSel = n - 1;
    if (g_palSel < 0) g_palSel = 0;
    if (g_palEnter) { g_palEnter = false; if (n) { PalItem it = items[g_palSel]; PalExec(it); return; } }
    const int ROWS = 8; const float RH = 48;
    int rows = std::min(ROWS, n);
    float pw = std::min(700.f, W - 80), px = (W - pw) / 2, py = 72 + (1 - a) * 14;
    float ph = 58 + (n ? rows * RH + 12 : 64) + 34;
    R pr = Rc(px, py, pw, ph);
    if (in.pressed && !Hit(pr)) { g_palOpen = false; return; }   // щелчок мимо окна — закрыть
    Fill(Rc(px - 1, py + 3, pw + 2, ph + 6), C(0x000000, 0.25f * a), 18);
    Fill(pr, C(CARD), 16);
    Stroke(pr, Mix(C(BORDER), C(ACC1), 0.55f), 16, 1.5f);
    // строка ввода
    Text(L"\xE721", Rc(px + 22, py, 20, 58), 15, C(ACC1), 400, AL_LEFT, true, false, F_ICON);
    bool empty = g_palQ.empty();
    Text(empty ? L"Что найти? Например: очистка, dns, мышь, discord, таймер" : g_palQ, Rc(px + 52, py, pw - 140, 58), 15.5f, C(empty ? DIM : TEXT), 500, AL_LEFT, true);
    if ((GetTickCount64() / 530) % 2 == 0) {   // мигающий курсор
        float cx = px + 52 + (empty ? 0.f : std::min(TextW(g_palQ, 15.5f, 500), pw - 150));
        Fill(Rc(cx + 1, py + 19, 1.6f, 20), C(TEXT, 0.9f));
    }
    animating = true;
    R esc = Rc(px + pw - 62, py + 19, 44, 20);
    Fill(esc, C(0xFFFFFF, 0.06f), 5);
    Text(L"Esc", esc, 11, C(MUTED), 600, AL_CENTER, true);
    Fill(Rc(px + 16, py + 57, pw - 32, 1), C(BORDER));
    // результаты: окно из ROWS строк едет вслед за выбранной
    static int first = 0;
    if (g_palSel < first) first = g_palSel;
    if (g_palSel >= first + ROWS) first = g_palSel - ROWS + 1;
    if (first > std::max(0, n - ROWS)) first = std::max(0, n - ROWS);
    float ry = py + 64;
    if (!n) Text(L"Ничего не нашлось — попробуйте другое слово", Rc(px, ry, pw, 56), 13, C(MUTED), 400, AL_CENTER, true);
    static float lastMx = -1, lastMy = -1;
    bool moved = in.mx != lastMx || in.my != lastMy;
    lastMx = in.mx; lastMy = in.my;
    for (int i = first; i < first + rows && i < n; i++) {
        const PalItem& it = items[i];
        R r = Rc(px + 8, ry, pw - 16, RH - 2);
        uint64_t id = Id(L"palrow", i);
        bool click = Clickable(id, r);
        if (moved && Hit(r)) g_palSel = i;
        bool sel = i == g_palSel;
        if (sel) Fill(r, C(ACC1, 0.16f), 10);
        R ic = Rc(r.left + 10, r.top + 8, 30, 30);
        if (sel) FillAccent(ic, 9); else Fill(ic, C(0xFFFFFF, 0.06f), 9);
        Text(it.icon, ic, 13, C(sel ? 0xFFFFFF : MUTED), 400, AL_CENTER, true, false, F_ICON);
        std::wstring kind = PalKindName(it);
        float kw = TextW(kind, 11, 600) + 16;
        Text(it.title, Rc(ic.right + 12, r.top + 5, pw - 100 - kw, 20), 13.5f, C(TEXT), 600, AL_LEFT, true);
        Text(it.sub, Rc(ic.right + 12, r.top + 25, pw - 100 - kw, 16), 11.5f, C(DIM), 400, AL_LEFT, true);
        R kr = Rc(r.right - 10 - kw, r.top + (RH - 2 - 20) / 2, kw, 20);
        Fill(kr, C(0xFFFFFF, 0.05f), 6);
        Text(kind, kr, 11, C(MUTED), 600, AL_CENTER, true);
        if (click) { PalItem copy = it; PalExec(copy); return; }
        ry += RH;
    }
    Text(n > ROWS ? Fmt(L"Найдено: %d  ·  ↑ ↓ — выбрать  ·  Enter — открыть", n) : std::wstring(L"↑ ↓ — выбрать  ·  Enter — открыть  ·  Esc — закрыть"),
         Rc(px + 20, py + ph - 32, pw - 40, 24), 11, C(DIM), 500, AL_LEFT, true);
}

static void DrawModal() {
    float t = Anim(Id(L"modal"), g_modal.open ? 1.f : 0.f, 18.f);
    if (t < 0.01f) return;
    Fill(Rc(0, 0, W, H), C(0x05060A, 0.6f * t));
    if (!g_modal.open) return;
    float mw = 500, th = TextH(g_modal.text, mw - 56, 13.5f);
    float mh = 28 + 30 + 12 + th + 28 + 42 + 24;
    float mx = (W - mw) / 2, my = (H - mh) / 2 + (1 - t) * 16;
    R r = Rc(mx, my, mw, mh);
    Fill(Rc(mx - 1, my + 6, mw + 2, mh), C(0x000000, 0.35f * t), 18);
    Fill(r, C(CARD2), 16); Stroke(r, Mix(C(BORDER), C(0xFFFFFF), 0.06f), 16);
    Text(g_modal.title, Rc(mx + 28, my + 26, mw - 56, 30), 18, C(TEXT), 700, AL_LEFT, true);
    Text(g_modal.text, Rc(mx + 28, my + 68, mw - 56, th + 4), 13.5f, C(0xC5C9D6), 400, AL_LEFT, false, true);
    float by = my + mh - 24 - 42;
    float wy = ButtonW(g_modal.yes, nullptr, 13.5f), wc = ButtonW(L"Отмена", nullptr, 13.5f);
    bool yes = Button(Id(L"myes"), Rc(mx + mw - 28 - wy, by, wy, 42), g_modal.yes, g_modal.danger ? BTN_DANGER : BTN_PRIMARY, true, nullptr, 13.5f);
    bool no = Button(Id(L"mno"), Rc(mx + mw - 28 - wy - 10 - wc, by, wc, 42), L"Отмена", BTN_SECONDARY, true, nullptr, 13.5f);
    if (yes) { g_modal.open = false; auto fn = g_modal.onYes; if (fn) fn(); }
    else if (no) g_modal.open = false;
}

// ============================================================ кадр
static void DrawApp() {
    BeginFrame();
    rt->Clear(C(BG));
    // 2.9: боковое меню сворачивается плавно — ширина и отступ страниц пересчитываются каждый кадр
    g_sideT = Anim(Id(L"sidecol"), g_sideCollapsed ? 1.f : 0.f, 12.f);
    SIDEW = SIDE_FULL + (SIDE_MINI - SIDE_FULL) * g_sideT;
    SetLogicalSize(W, H);
    blockInput = g_modal.open || g_palOpen || g_lo.open;
    if (g_ob != OB_NONE) { g_palOpen = false; DrawOnboarding(); blockInput = false; if (!g_festCompose) DrawFestive(false); DrawModal(); EndFrame(); return; }
    DrawSidebar();
    DrawTopBar();
    // плавное появление страницы при переходе
    static int lastPage = -1, pageSwitch = 0;
    if (g_page != lastPage) { lastPage = g_page; pageSwitch++; g_searchFocus = g_keepFocus; }
    g_keepFocus = false;
    float pf = AnimFrom(Id(L"pagefade", pageSwitch), 0.f, 1.f, 11.f);
    BeginFade(pf);
    if (g_page == P_HOME) PageHome();
    else if (g_page == P_SCAN) PageScan();
    else if (g_page == P_GAMES) PageGames();
    else if (g_page == P_FORTNITE) PageFortnite();
    else if (g_page == P_VALORANT) PageValorant();
    else if (g_page >= P_CAT0 && g_page < P_CAT0 + CAT_COUNT) PageCategory(g_page - P_CAT0);
    else if (g_page == P_CLEAN) PageClean();
    else if (g_page == P_STARTUP) PageStartup();
    else if (g_page == P_INSTALL) PageInstall();
    else if (g_page == P_TOOLS) PageTools();
    else if (g_page == P_UNINST) PageUninstall();
    else if (g_page == P_FPS) PageFps();
    else if (g_page == P_DIAG) PageDiag();
    else if (g_page == P_THEME) PageTheme();
    else if (g_page == P_LOG) PageLog();
    else if (g_page == P_INFO) PageInfo();
    else if (g_page == P_NET) PageNet();
    else if (g_page == P_PROBLEMS) PageProblems();
    else if (g_page == P_MONITOR) PageMonitor();
    EndFade();
    blockInput = false;
    if (!g_palOpen && !g_modal.open) DrawSideTip();   // название раздела у свёрнутого меню
    if (!g_festCompose) DrawFestive(true);   // скриншоты: гирлянда и снег поверх страницы, под уведомлениями
    // смена темы: старый фон плавно растворяется поверх нового
    if (g_themeSwitch) {
        float tf = AnimFrom(Id(L"themefade", g_themeSwitch), 1.f, 0.f, 7.f);
        if (tf > 0.01f) Fill(Rc(0, 0, W, H), C(g_prevBG, tf * 0.85f));
    }
    DrawToasts();
    if (!g_modal.open) DrawLaunchDlg();   // параметры запуска Steam
    if (!g_modal.open) DrawPalette();   // быстрый поиск Ctrl+K — поверх всего, кроме диалогов
    DrawModal();
    EndFrame();
}

static ID2D1BitmapRenderTarget* g_frameCache = nullptr;   // последний кадр интерфейса (для кадров снега)
static bool g_fullDirty = true, g_lastAnimating = true;
static std::wstring g_frameStatFile;                       // --framestat: для проверки нагрузки
static int g_statFull = 0, g_statSnow = 0, g_statDirect = 0, g_statDirtyMsg = 0, g_statAnim = 0;
static std::map<UINT, int> g_statMsgHist;
static void DropFrameCache() { if (g_frameCache) { g_frameCache->Release(); g_frameCache = nullptr; } g_fullDirty = true; }
static void Render() {
    // свёрнутое окно без рамки сообщает клиентскую область 160×28 — рисовать в ней интерфейс нельзя
    // (ширины уходят в минус — раньше это был вылет после сворачивания, например во время очистки).
    // animating сбрасываем, иначе WM_PAINT гонял бы перерисовку свёрнутого окна по кругу.
    if (IsIconic(g_hwnd)) { animating = false; return; }
    if (!g_hrt) {
        RECT rc; GetClientRect(g_hwnd, &rc);
        if (FAILED(factory->CreateHwndRenderTarget(D2D1::RenderTargetProperties(),
                   D2D1::HwndRenderTargetProperties(g_hwnd, D2D1::SizeU(rc.right, rc.bottom)), &g_hrt))) return;
        g_hrt->SetDpi(96 * g_scale, 96 * g_scale);
        rt = g_hrt; CreateResources();
    }
    SyncTargetSize(g_hwnd, g_hrt);   // холст всегда под размер окна
    { RECT rc; GetClientRect(g_hwnd, &rc); if (rc.right > 0 && rc.bottom > 0) SetLogicalSize(rc.right / g_scale, rc.bottom / g_scale); }
    auto lost = [] { DropFrameCache(); ReleaseResources(); g_hrt->Release(); g_hrt = nullptr; rt = nullptr; };
    if (!(SnowActive() || NewYearThemeActive())) {   // обычный режим: рисуем прямо в окно
        DropFrameCache(); g_festCompose = false; g_statDirect++;
        g_hrt->BeginDraw();
        DrawApp();
        if (g_hrt->EndDraw() == D2DERR_RECREATE_TARGET) lost();
        return;
    }
    // Новый год: интерфейс рисуется в кэш только когда что-то изменилось (ввод, таймер, анимация),
    // а кадры снега — это копия кэша и снежинки поверх. Иначе весь интерфейс перерисовывался бы 60 раз в секунду.
    D2D1_SIZE_U px = g_hrt->GetPixelSize();
    if (g_frameCache) { D2D1_SIZE_U cs = g_frameCache->GetPixelSize(); if (cs.width != px.width || cs.height != px.height) DropFrameCache(); }
    if (!g_frameCache && FAILED(g_hrt->CreateCompatibleRenderTarget(nullptr, &px, nullptr, D2D1_COMPATIBLE_RENDER_TARGET_OPTIONS_NONE, &g_frameCache))) {
        g_frameCache = nullptr; g_festCompose = false;   // не вышло — рисуем по-старому
        g_hrt->BeginDraw(); DrawApp();
        if (g_hrt->EndDraw() == D2DERR_RECREATE_TARGET) lost();
        return;
    }
    g_frameCache->SetDpi(96 * g_scale, 96 * g_scale);
    g_festCompose = true;
    if (g_fullDirty || g_lastAnimating) {
        g_fullDirty = false;
        rt = g_frameCache;
        g_frameCache->BeginDraw();
        DrawApp();
        HRESULT hr = g_frameCache->EndDraw();
        rt = g_hrt;
        g_lastAnimating = animating;
        g_statFull++; if (animating) g_statAnim++;
        if (hr == D2DERR_RECREATE_TARGET) { lost(); return; }
    }
    g_statSnow++;
    ID2D1Bitmap* bmp = nullptr;
    if (FAILED(g_frameCache->GetBitmap(&bmp)) || !bmp) { lost(); return; }   // видеодрайвер перезапустился — создадим всё заново
    g_hrt->BeginDraw();
    D2D1_SIZE_F sz = g_hrt->GetSize();
    g_hrt->DrawBitmap(bmp, D2D1::RectF(0, 0, sz.width, sz.height), 1.f, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
    bmp->Release();
    DrawFestive(g_ob == OB_NONE && !g_modal.open);   // гирлянду под затемнением диалога не показываем
    if (g_hrt->EndDraw() == D2DERR_RECREATE_TARGET) lost();
}

// масштаб интерфейса (Оформление → 90–150%)
static void SetZoom(int pct) {
    g_zoomPct = pct;
    g_scale = g_dpiScale * pct / 100.f;
    if (g_hwnd) g_scale *= FitScale(g_hwnd, g_scale, MIN_W, MIN_H);   // маленький экран — уменьшаем интерфейс
    if (g_hrt) g_hrt->SetDpi(96 * g_scale, 96 * g_scale);
    if (!g_hwnd) return;
    RECT rc; GetClientRect(g_hwnd, &rc);
    float lw = rc.right / g_scale, lh = rc.bottom / g_scale;
    if (!IsZoomed(g_hwnd) && (lw < MIN_W || lh < MIN_H))
        SetWindowPos(g_hwnd, nullptr, 0, 0, (int)std::max<float>((float)rc.right, MIN_W * g_scale), (int)std::max<float>((float)rc.bottom, MIN_H * g_scale),
                     SWP_NOMOVE | SWP_NOZORDER);
    else SetLogicalSize(lw, lh);
    InvalidateRect(g_hwnd, nullptr, FALSE);
}

// ============================================================ окно
static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    // любое событие, кроме кадра снега, — интерфейс мог измениться: следующий кадр рисуем целиком
    if (m != WM_PAINT && !(m == WM_TIMER && wp == 2)) {
        g_fullDirty = true;
        if (!g_frameStatFile.empty() && m != WM_TIMER) { g_statDirtyMsg++; g_statMsgHist[m]++; }
    }
    switch (m) {
    case WM_NCCALCSIZE: if (wp) return BorderlessCalcSize(h, lp); break;
    case WM_NCHITTEST: {
        POINT p{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) }; ScreenToClient(h, &p);
        if (LRESULT edge = ResizeHitTest(h, p)) return edge;
        float x = p.x / g_scale, y = p.y / g_scale;
        if (g_modal.open || g_palOpen || g_lo.open) return HTCLIENT;
        if (g_ob != OB_NONE) return (y < 60 && x < W - 140) ? HTCAPTION : HTCLIENT;
        // верхняя полоса тянет окно, кроме строки поиска; у меню — кроме ссылки на автора
        if (y < TOPH && x > SIDEW && x < W - 380 && !(x >= X0 && x < X0 + SEARCH_W && y > 10)) return HTCAPTION;
        if (y < 76 && x < SIDEW && !(g_sideT < 0.5f && x > 74 && y > 42)) return HTCAPTION;
        return HTCLIENT;
    }
    case WM_GETMINMAXINFO: {
        auto mi = (MINMAXINFO*)lp;
        mi->ptMinTrackSize = { (LONG)(MIN_W * g_scale), (LONG)(MIN_H * g_scale) };
        return 0;
    }
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED && LOWORD(lp) && HIWORD(lp)) {
            SetLogicalSize(LOWORD(lp) / g_scale, HIWORD(lp) / g_scale);
            if (g_hrt) g_hrt->Resize(D2D1::SizeU(LOWORD(lp), HIWORD(lp)));
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case WM_DPICHANGED: {
        g_dpiScale = HIWORD(wp) / 96.f;
        g_scale = g_dpiScale * g_zoomPct / 100.f;
        RECT* r = (RECT*)lp;
        g_scale *= FitScale(h, g_scale, MIN_W, MIN_H, r);
        if (g_hrt) g_hrt->SetDpi(96 * g_scale, 96 * g_scale);
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_MOUSEMOVE: {
        in.mx = GET_X_LPARAM(lp) / g_scale; in.my = GET_Y_LPARAM(lp) / g_scale;
        TRACKMOUSEEVENT tme{ sizeof tme, TME_LEAVE, h, 0 }; TrackMouseEvent(&tme);
        InvalidateRect(h, nullptr, FALSE); return 0;
    }
    case WM_MOUSELEAVE: in.mx = in.my = -1e6f; InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_LBUTTONDOWN:
        in.mx = GET_X_LPARAM(lp) / g_scale; in.my = GET_Y_LPARAM(lp) / g_scale;
        if (SearchPage() && !g_modal.open && g_ob == OB_NONE)   // фокус поиска — сразу при нажатии
            g_searchFocus = in.mx >= g_searchRect.left && in.mx < g_searchRect.right && in.my >= g_searchRect.top && in.my < g_searchRect.bottom;
        in.down = true; in.pressed = true; SetCapture(h); InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_LBUTTONUP:
        in.mx = GET_X_LPARAM(lp) / g_scale; in.my = GET_Y_LPARAM(lp) / g_scale;
        in.down = false; in.released = true; ReleaseCapture(); InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_MOUSEWHEEL: in.wheel += GET_WHEEL_DELTA_WPARAM(wp) / 120.f; InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            bool inSearch = SearchPage() && g_ob == OB_NONE && !g_modal.open && in.mx >= g_searchRect.left && in.mx < g_searchRect.right - 40 &&
                            in.my >= g_searchRect.top && in.my < g_searchRect.bottom;
            SetCursor(LoadCursor(nullptr, inSearch ? IDC_IBEAM : wantHand ? IDC_HAND : IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_KEYDOWN:
        if (g_lo.open && !g_modal.open) {   // окно параметров запуска Steam
            if (wp == VK_ESCAPE) g_lo.open = false;
            else if (wp == VK_RETURN && !g_busy) SaveLaunchOptions();
        } else if (wp == 'K' && (GetKeyState(VK_CONTROL) & 0x8000) && g_ob == OB_NONE && !g_modal.open) {   // быстрый поиск
            if (g_palOpen) g_palOpen = false; else OpenPalette();
        } else if (g_palOpen && !g_modal.open) {
            if (wp == VK_ESCAPE) g_palOpen = false;
            else if (wp == VK_DOWN) g_palSel++;
            else if (wp == VK_UP) g_palSel = std::max(0, g_palSel - 1);
            else if (wp == VK_NEXT) g_palSel += 8;
            else if (wp == VK_PRIOR) g_palSel = std::max(0, g_palSel - 8);
            else if (wp == VK_RETURN) g_palEnter = true;
        } else if (wp == VK_ESCAPE) {
            if (g_modal.open) g_modal.open = false;
            else if (SearchPage()) { if (!g_search.empty()) { g_search.clear(); ResetScroll(Id(L"scroll", g_page)); } else g_searchFocus = false; }
        } else if (wp == 'F' && (GetKeyState(VK_CONTROL) & 0x8000) && g_ob == OB_NONE) { if (!SearchPage()) { g_search.clear(); g_page = P_INSTALL; g_keepFocus = true; } g_searchFocus = true; }
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_CHAR:
        if (g_lo.open && !g_modal.open) {   // ввод параметров запуска
            wchar_t c = (wchar_t)wp;
            if (c == 8) { if (!g_lo.text.empty()) g_lo.text.pop_back(); }
            else if (c == 127) g_lo.text.clear();   // Ctrl+Backspace
            else if (c == 22) {   // Ctrl+V — вставить из буфера обмена
                if (OpenClipboard(h)) {
                    if (HANDLE d = GetClipboardData(CF_UNICODETEXT)) if (auto p = (const wchar_t*)GlobalLock(d)) { g_lo.text += p; GlobalUnlock(d); }
                    CloseClipboard();
                    for (auto& ch : g_lo.text) if (ch == L'\r' || ch == L'\n' || ch == L'\t') ch = L' ';
                    if (g_lo.text.size() > 500) g_lo.text.resize(500);
                }
            }
            else if (c >= 32 && g_lo.text.size() < 500) g_lo.text += c;
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        if (g_palOpen && !g_modal.open) {   // ввод в быстрый поиск
            wchar_t c = (wchar_t)wp;
            if (c == 8) { if (!g_palQ.empty()) g_palQ.pop_back(); }
            else if (c == 127) g_palQ.clear();   // Ctrl+Backspace
            else if (c >= 32 && g_palQ.size() < 60) g_palQ += c;
            else return 0;
            g_palSel = 0;
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        if (SearchPage() && g_searchFocus && !g_modal.open && g_ob == OB_NONE) {
            wchar_t c = (wchar_t)wp;
            if (c == 8) { if (!g_search.empty()) g_search.pop_back(); }
            else if (c == 127) g_search.clear();
            else if (c >= 32 && g_search.size() < 40) g_search += c;
            else return 0;
            ResetScroll(Id(L"scroll", g_page));
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case WM_TIMER: {
        if (wp == 2) { InvalidateRect(h, nullptr, FALSE); return 0; }   // кадр снега и гирлянды
        SampleSys();
        NewYearTick();
        if (!g_frameStatFile.empty()) {   // --framestat: кадры за последнюю секунду
            static int last[5] = {};
            int cur[5] = { g_statDirect, g_statFull, g_statSnow, g_statAnim, g_statDirtyMsg };
            std::wstring line = Fmt(L"direct=%d full=%d snow=%d anim=%d msgs=%d move=%d fg=%d", cur[0] - last[0], cur[1] - last[1], cur[2] - last[2], cur[3] - last[3], cur[4] - last[4],
                                    (int)FestiveMoving(), (int)(GetForegroundWindow() == g_hwnd));
            for (auto& kv : g_statMsgHist) line += Fmt(L" 0x%X:%d", kv.first, kv.second);
            line += L"\r\n";
            g_statMsgHist.clear();
            for (int k = 0; k < 5; k++) last[k] = cur[k];
            HANDLE f = CreateFileW(g_frameStatFile.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, 0, nullptr);
            if (f != INVALID_HANDLE_VALUE) { std::string u = ToUtf8(line); DWORD w; WriteFile(f, u.data(), (DWORD)u.size(), &w, nullptr); CloseHandle(f); }
        }
        static int tick = 0;
        if (g_page == P_FORTNITE && !g_busy && ++tick % 2 == 0) g_fn = FortniteScan();
        InvalidateRect(h, nullptr, FALSE); return 0;
    }
    case WM_APP_TASKDONE:
        g_busy = false; g_pendingTweak = -1; g_analyzing = false;
        if (g_scanning) { TakePending(); g_scanning = false; }
        else { RefreshTweakStates(); if (g_page == P_FORTNITE || g_ob == OB_RUN) g_fn = FortniteScan(); }
        if (g_ob == OB_RUN) g_ob = OB_DONE;
        BuildTips(); AddFortniteTip(); RefreshGames(); TakeProblems(); g_selRunning.clear();
        {   // уведомление с итогом операции
            std::wstring last = LastLog();
            if (last.size() > 10) last = last.substr(10);
            bool err = last.find(L"✗") != std::wstring::npos;
            for (auto mark : { L"✔ ", L"✗ ", L"🔍 ", L"🧹 " }) if (last.rfind(mark, 0) == 0) last = last.substr(wcslen(mark));
            ShowToast(last, err ? 2 : 0);
        }
        InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_APP_REDRAW: InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_APP + 5: SetZoom((int)wp); SaveSettings(); return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps; BeginPaint(h, &ps); EndPaint(h, &ps);
        Render();
        UpdateFestiveTimer();   // снег идёт только в активном окне
        if (animating) InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_ACTIVATE: InvalidateRect(h, nullptr, FALSE); break;   // перерисовать: снег продолжает или замирает
    case WM_CLOSE:
        if (g_busy) { Log(L"Дождитесь завершения операции"); return 0; }
        DestroyWindow(h); return 0;
    case WM_HOTKEY: if (wp == HK_FPS) { if (g_fpsPhase) g_fpsStop = true; else if (!g_busy) FpsStart(false); } return 0;   // Ctrl+Shift+F8: замер прямо из игры
    case WM_DESTROY: FpsEngineStop(); SetMatchMode(false); PostQuitMessage(0); return 0;   // вернуть приоритеты фоновых программ
    }
    return DefWindowProcW(h, m, wp, lp);
}

// ============================================================ режим скриншотов (для проверки интерфейса)
// --valtest <копия папки Config> <отчёт>: применить и вернуть настройки VALORANT на копии
static int ValorantTest(const std::wstring& dir, const std::wstring& out) {
    ValorantSetBase(dir);
    auto line = [](const ValorantInfo& v) { return Fmt(L"аккаунтов %d, минимум=%d, копия=%d, материалы %d, текстуры %d, детали %d, сглаживание %d, фильтрация %d, тени %d, sg %.1f\r\n",
                                                     v.accounts, v.minimal, v.backup, v.material, v.texture, v.detail, v.aa, v.aniso, v.shadows, v.quality); };
    std::wstring r = L"до:       " + line(ValorantScan()), err; int ch = 0;
    bool ok = ValorantApply(ch, err); r += Fmt(L"применить: %d, изменено %d %s\r\n", ok, ch, err.c_str()) + L"после:    " + line(ValorantScan());
    ok = ValorantApply(ch, err); r += Fmt(L"повторно: %d, изменено %d\r\n", ok, ch);
    if (GetFileAttributesW((dir + L"\\keep").c_str()) == INVALID_FILE_ATTRIBUTES) { ok = ValorantRestore(err); r += Fmt(L"вернуть:  %d %s\r\n", ok, err.c_str()) + L"итог:     " + line(ValorantScan()); }
    VanguardInfo g = VanguardScan();
    r += Fmt(L"Vanguard: установлен %d, драйвер %d, TPM2 %d, SecureBoot %d, HVCI %d, testsigning %d\r\n", g.installed, g.driverRunning, g.tpm2, g.secureBoot, g.hvci, g.testSigning);
    HANDLE f = CreateFileW(out.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return 1;
    std::string u = ToUtf8(r); DWORD n; WriteFile(f, u.data(), (DWORD)u.size(), &n, nullptr); CloseHandle(f);
    return 0;
}
static bool g_shotsQuick = false;   // --quick: без пинга, поиска больших файлов и замера мусора
static int Screenshots(const std::wstring& dir) {
    IWICImagingFactory* wic = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return 1;
    IWICBitmap* bmp = nullptr;
    wic->CreateBitmap((UINT)W, (UINT)H, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bmp);
    ID2D1RenderTarget* wrt = nullptr;
    auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    if (FAILED(factory->CreateWicBitmapRenderTarget(bmp, props, &wrt))) return 2;
    g_nyForce = 0; ApplyCurrentTheme();   // обычные снимки — без сезона, новогодние в конце
    rt = wrt; CreateResources();
    auto save = [&](const std::wstring& name) {
        IWICStream* st = nullptr; wic->CreateStream(&st);
        st->InitializeFromFilename((dir + L"\\" + name + L".png").c_str(), GENERIC_WRITE);
        IWICBitmapEncoder* enc = nullptr; wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc);
        enc->Initialize(st, WICBitmapEncoderNoCache);
        IWICBitmapFrameEncode* fr = nullptr; enc->CreateNewFrame(&fr, nullptr);
        fr->Initialize(nullptr); fr->SetSize((UINT)W, (UINT)H);
        WICPixelFormatGUID pf = GUID_WICPixelFormat32bppPBGRA; fr->SetPixelFormat(&pf);
        fr->WriteSource(bmp, nullptr); fr->Commit(); enc->Commit();
        fr->Release(); enc->Release(); st->Release();
    };
    auto frame = [&] { for (int k = 0; k < 2; k++) { wrt->BeginDraw(); DrawApp(); wrt->EndDraw(); } };
    Sleep(300); SampleSys();
    if (!g_shotsQuick) for (auto& c : Cleaners()) MeasureCleaner(c);
    auto settle = [&] { for (int k = 0; k < 60; k++) { wrt->BeginDraw(); DrawApp(); wrt->EndDraw(); } };
    // онбординг
    g_ob = OB_CHOOSE; settle(); save(L"ob_1_choose");
    ResetAnswers(); g_ob = OB_QUIZ; settle(); save(L"ob_2_q1");
    g_ans.single[Q_USE] = 0; g_q = Q_GAMES; g_qShow++; g_ans.multi[Q_GAMES] = { G_FORTNITE, G_CS2 }; settle(); save(L"ob_3_games");
    g_ans.single[Q_PRIO] = 0; g_ans.multi[Q_USES] = { U_NONE }; g_ans.single[Q_APPS] = 0;
    g_q = Q_LEVEL; g_qShow++; g_ans.single[Q_LEVEL] = 1; settle(); save(L"ob_4_level");
    g_ob = OB_PLAN; settle(); save(L"ob_5_plan");
    g_ob = OB_RUN; g_progTot = 20; g_progCur = 9; SetBusyText(L"Применяю: Высокий приоритет игр в планировщике (MMCSS)"); settle(); save(L"ob_6_run");
    g_obRes.tweaks = 27; g_obRes.freed = 1300ull << 20; g_obRes.fnPlanned = g_obRes.fnDone = true;
    g_ob = OB_DONE; settle(); save(L"ob_7_done");
    g_ob = OB_NONE; g_mode = 1;
    if (!g_shotsQuick) {   // настоящие данные для страницы «Диагностика»
        auto pr = PingTest(nullptr);
        auto bf = FindBigFiles(500ull << 20, 25, nullptr);
        std::lock_guard<std::mutex> lk(g_diagMx); g_ping = pr; g_big = bf; g_bigDone = true;
    }
    g_progs = EnumPrograms(); g_unLoad = 2; g_fpsLoaded = true;
    {   // замер FPS: пусто, «лучше», «хуже», замер идёт, автопроверка
        auto mk = [&](double a, double l, std::set<std::wstring> t) { FpsRun r; r.exe = L"game.exe"; r.title = L"Counter-Strike 2"; r.avg = a; r.low1 = l; r.low01 = l * .72; r.sec = 60; r.frames = (int)(a * 60); r.hz = 200; r.tweaks = t; r.when = NowFt() + g_runs.size(); r.boot = 5; for (int k = 0; k < 60; k++) r.series.push_back((float)(a + std::sin(k * .7) * 9 + std::sin(k * 2.3) * 5)); g_runs.push_back(r); };
        g_page = P_FPS; settle(); save(L"fps_empty");
        std::set<std::wstring> A = { L"games.mode" }, B = { L"games.mode", L"perf.boost", L"perf.parking" };
        mk(231, 142, A); settle(); save(L"fps_before"); mk(228, 140, A); mk(233, 145, A); mk(252, 171, B); mk(255, 168, B); mk(250, 170, B); settle(); save(L"fps_better");
        g_runs.clear(); mk(231, 142, A); mk(228, 140, A); mk(233, 145, A); mk(207, 118, B); mk(205, 121, B); mk(209, 117, B); settle(); save(L"fps_worse");
        g_busy = true; g_fpsPhase = 2; g_fpsPct = 42; g_fpsLive = 236; settle(); save(L"fps_running"); g_busy = false; g_fpsPhase = 0;
        g_fpsTab = 1; auto at = FpsAutoTweaks(); int vi = 0; for (int i : at) { FpsAuto a; a.id = Tweaks()[i].id; a.title = L"Counter-Strike 2"; a.when = NowFt(); double e = vi == 0 ? 1.04 : vi == 1 ? 0.97 : 1.003; a.verdict = vi == 0 ? FV_BETTER : vi == 1 ? FV_WORSE : FV_SAME; a.avg = { 231, 231 * e, (e - 1) * 100, 1.2, 0 }; a.low1 = { 142, 142 * e, (e - 1) * 100, 2.4, 0 }; if (vi < 3) g_auto.push_back(a); vi++; }
        settle(); save(L"fps_auto"); g_fpsTab = 0; g_runs.clear(); g_auto.clear();
    }
    for (int p = 0; p < P_COUNT; p++) { g_page = p; settle(); save(Fmt(L"page_%02d", p)); }
    {
        g_page = P_UNINST; g_unProg.name = L"Пример программы"; g_unPhase = 1; settle(); save(L"un_running");
        Leftover a; a.path = L"C:\\Program Files\\Example"; a.note = L"папка программы"; a.sel = true; a.size = 212ull << 20;
        Leftover b = a; b.path = L"C:\\Users\\User\\AppData\\Roaming\\Example"; b.note = L"настройки"; b.data = true; b.sel = false; b.size = 34ull << 20;
        Leftover c; c.kind = LF_KEY; c.root = HKEY_CURRENT_USER; c.path = L"Software\\Example"; c.note = L"настройки в реестре"; c.sel = true;
        Leftover d = c; d.kind = LF_VALUE; d.path = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"; d.value = L"Example"; d.note = L"автозагрузка";
        g_left = { a, b, c, d }; g_unPhase = 2; settle(); save(L"un_left"); g_left.clear(); settle(); save(L"un_clean"); g_unPhase = 0;
    }
    g_page = P_GAMES; settle(); save(L"games");
    {   // выбранные, но не применённые твики и панель «Применить»
        int k = 0; for (int i = 0; i < (int)Tweaks().size() && k < 3; i++) if (Tweaks()[i].cat == CAT_PERF && Tweaks()[i].available && !Tweaks()[i].applied) { SelSet(i, true); k++; }
        g_page = P_CAT0 + CAT_PERF; settle(); save(L"select");
        g_sel.clear();
        Cleaners()[0].sel = true; g_page = P_CLEAN; settle(); in.mx = X0 + 100; in.my = Y0 + 300; in.wheel = -30; settle(); save(L"clean_deep"); in.mx = in.my = -1;
    }
    in.mx = X0 + 100; in.my = Y0 + 300;   // прокрученные страницы игр
    for (int p : { P_GAMES, P_FORTNITE }) { g_page = p; settle(); in.wheel = -6; settle(); save(p == P_GAMES ? L"games_2" : L"fortnite_2"); in.wheel = -30; settle(); save(p == P_GAMES ? L"games_3" : L"fortnite_3"); }
    in.mx = in.my = -1;
    // главная в каждой теме
    for (int t = 0; t < ThemeCount(); t++) { ApplyTheme(t); g_theme = t; g_page = P_HOME; settle(); save(Fmt(L"theme_%d", t)); }
    ApplyTheme(0); g_theme = 0;
    // магазин с поиском
    g_page = P_INSTALL; g_search = L"discord"; settle(); save(L"store_search");
    g_search.clear(); g_storeFilter = 10; settle(); save(L"store_filter_gamer");
    g_storeFilter = -1; g_page = P_TOOLS; settle(); g_search = L"dns"; settle(); save(L"tools_dns");
    g_search = L"таймер"; settle(); save(L"tools_timer"); g_search.clear();
    g_storeFilter = -1;
    ShowToast(L"Тема «Океан» применена"); g_page = P_THEME; settle(); save(L"toast");
    g_scanning = true; g_scanStep = 4; g_page = P_SCAN;
    for (int k = 0; k < 40; k++) { wrt->BeginDraw(); DrawApp(); wrt->EndDraw(); }
    save(L"scanning");
    g_scanning = false;
    g_page = P_HOME;
    Confirm(L"Полная оптимизация", L"Будет создана точка восстановления, применено 30 рекомендуемых твиков и очищен мусор.\n\nВсе изменения можно откатить кнопкой «Откатить всё».", L"Оптимизировать", nullptr);
    for (int k = 0; k < 30; k++) { wrt->BeginDraw(); DrawApp(); wrt->EndDraw(); }
    save(L"modal");
    g_modal.open = false;
    // новогоднее оформление (сезон принудительно)
    g_nyForce = 1; g_nyOn = g_snowOn = true; ApplyCurrentTheme();
    g_page = P_HOME; settle(); save(L"ny_home");
    g_page = P_THEME; settle(); save(L"ny_theme");
    g_page = P_CAT0 + CAT_PERF; settle(); save(L"ny_tweaks");
    g_ob = OB_CHOOSE; settle(); save(L"ny_onboarding"); g_ob = OB_NONE;
    g_nyOn = false; ApplyCurrentTheme(); g_page = P_THEME; settle(); save(L"ny_theme_off");
    // 2.9: новый вид, монитор, диски, быстрый поиск, свёрнутое меню
    g_nyForce = 0; g_nyOn = true; ApplyCurrentTheme();
    LoadDiskHealth();
    for (int k = 0; k < 5; k++) { MonitorKeepAlive(true); Sleep(1000); }   // графикам нужно несколько секунд данных
    for (int k = 0; k < 40 && g_disksState != 2; k++) Sleep(200);
    g_page = P_HOME; settle(); save(L"v29_home");
    in.mx = X0 + 100; in.my = Y0 + 300; in.wheel = -30; settle(); save(L"v29_home_bottom"); in.mx = in.my = -1e6f;
    g_page = P_MONITOR; MonitorKeepAlive(true); settle(); save(L"v29_monitor");
    in.mx = X0 + 100; in.my = Y0 + 300; in.wheel = -30; settle(); save(L"v29_monitor_procs"); in.mx = in.my = -1e6f;
    g_page = P_DIAG; settle(); save(L"v29_diag");
    g_page = P_HOME; OpenPalette(); settle(); save(L"v29_palette_empty");
    g_palQ = L"мыш"; settle(); save(L"v29_palette_query");
    g_palOpen = false;
    g_sideCollapsed = true; settle(); save(L"v29_collapsed");
    g_page = P_CAT0 + CAT_PERF; settle(); save(L"v29_collapsed_tweaks");
    g_sideCollapsed = false; g_page = P_HOME; settle();
    // 3.0: параметры запуска Steam — карточки игр и окно с заготовками
    LoadSteamOpts(); for (int k = 0; k < 40 && g_steamOptsState != 2; k++) Sleep(100);
    g_page = P_GAMES; ResetScroll(Id(L"scroll", P_GAMES)); settle(); save(L"v30_games");
    {
        const GameInfo* pick = nullptr;
        for (auto& g : g_games) if (g.key == L"steam.730") pick = &g;
        if (!pick) for (auto& g : g_games) if (g.key.compare(0, 6, L"steam.") == 0) { pick = &g; break; }
        if (pick) { OpenLaunchDlg(*pick); g_lo.text = L"-high -nojoy +fps_max 0"; settle(); save(L"v30_launch"); g_lo.open = false; }
    }
    g_page = P_CAT0 + CAT_POTATO; settle(); save(L"v30_potato");
    return 0;
}

// ============================================================ самотест движка (без изменения системы, кроме тестового ключа HKCU)
// --steamtest копия.vdf отчёт.txt: правка параметров запуска на копии localconfig.vdf (сам Steam не трогается)
static int SteamTest(const std::wstring& in, const std::wstring& out) {
    std::wstring o; auto line = [&](const std::wstring& s) { o += s + L"\r\n"; };
    std::string s; { std::ifstream f(in, std::ios::binary); s.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>()); }
    line(Fmt(L"размер: %zu байт", s.size()));
    auto before = SteamLaunchParse(s);
    line(Fmt(L"параметров запуска в исходном файле: %d", (int)before.size()));
    std::string t = s; std::wstring err;
    bool a = SteamLaunchEdit(t, L"730", L"-high -nojoy +fps_max 0", err);               line(L"730 — добавить: " + std::wstring(a ? L"да" : L"НЕТ " + err));
    bool b = SteamLaunchEdit(t, L"999999990", L"-novid \"C:\\Моя папка\\cfg\" +exec x", err); line(L"новая игра — добавить: " + std::wstring(b ? L"да" : L"НЕТ " + err));
    bool c = SteamLaunchEdit(t, L"730", L"-vulkan -high", err);                         line(L"730 — заменить: " + std::wstring(c ? L"да" : L"НЕТ " + err));
    auto after = SteamLaunchParse(t);
    line(L"после: 730 = [" + after[L"730"] + L"]");
    line(L"после: 999999990 = [" + after[L"999999990"] + L"]");
    line(Fmt(L"параметров после: %d (должно быть на 2 больше)", (int)after.size()));
    { std::ofstream f(out + L".vdf", std::ios::binary); f.write(t.data(), t.size()); }
    std::ofstream f(out, std::ios::binary); std::string u = "\xEF\xBB\xBF" + ToUtf8(o); f.write(u.data(), u.size());
    return 0;
}

// --tweaktest out.txt: новые твики «Супер-картошки» — применить, проверить, откатить, проверить (нужны права администратора).
// Что было включено до проверки, остаётся включённым; обои рабочего стола сверяются до и после.
static int TweakTest(const std::wstring& outFile) {
    std::wstring o; auto line = [&](const std::wstring& s) { o += s + L"\r\n"; };
    std::wstring wallBefore; RegReadSz(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"WallPaper", wallBefore);
    line(L"админ: " + std::wstring(IsAdmin() ? L"да" : L"нет"));
    int inPotato = 0; for (auto& t : Tweaks()) if (InCat(t, CAT_POTATO)) inPotato++;
    line(Fmt(L"твиков в «Супер-картошке»: %d", inPotato));
    for (auto& g : PotatoGroups()) for (auto& id : g.second) {
        bool found = false; for (auto& t : Tweaks()) if (t.id == id) found = true;
        if (!found) line(L"  нет твика: " + id);
    }
    for (auto& t : Tweaks()) {
        if (t.cat != CAT_POTATO) continue;
        t.available = TweakIsAvailable(t);
        bool before = t.available && TweakIsApplied(t);
        if (!t.available) { line(t.id + L": недоступен"); continue; }
        if (before) { line(t.id + L": уже был включён — не трогаю"); continue; }
        ApplyTweak(t);
        bool on = TweakIsApplied(t);
        RevertTweak(t);
        bool off = !TweakIsApplied(t);
        line(t.id + Fmt(L": применился %s, откатился %s", on ? L"да" : L"НЕТ", off ? L"да" : L"НЕТ"));
    }
    std::wstring wallAfter; RegReadSz(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"WallPaper", wallAfter);
    line(L"обои до: " + wallBefore);
    line(L"обои после: " + wallAfter + (wallAfter == wallBefore ? L"  (совпадают)" : L"  (НЕ совпадают)"));
    if (wallAfter != wallBefore) {   // страховка: вернуть картинку как была
        RegWriteSz(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"WallPaper", wallBefore);
        SystemParametersInfoW(SPI_SETDESKWALLPAPER, 0, (PVOID)wallBefore.c_str(), SPIF_UPDATEINIFILE | SPIF_SENDCHANGE);
    }
    std::ofstream f(outFile, std::ios::binary); std::string u = "\xEF\xBB\xBF" + ToUtf8(o); f.write(u.data(), u.size());
    return 0;
}

static int SelfTest(const std::wstring& outFile) {
    std::wstring out;
    auto line = [&](const std::wstring& s) { out += s + L"\r\n"; };
    std::wstring bk = outFile + L".backup";
    DeleteFileW(bk.c_str());
    SetBackupPath(bk);

    const std::wstring K = L"Software\\PCOptimizerSelfTest";
    RegDeleteTreeW(HKEY_CURRENT_USER, K.c_str());
    RegWriteSz(HKEY_CURRENT_USER, K, L"A", L"orig");
    Tweak t; t.id = L"selftest";
    t.reg = { RS(HKEY_CURRENT_USER, K, L"A", L"new", L"def"), RDx(HKEY_CURRENT_USER, K, L"B", 0xFFFFFFFF) };
    line(Fmt(L"applied before: %d", TweakIsApplied(t)));
    ApplyTweak(t); ApplyTweak(t);
    std::wstring a; DWORD b = 0;
    RegReadSz(HKEY_CURRENT_USER, K, L"A", a); RegReadDword(HKEY_CURRENT_USER, K, L"B", b);
    line(L"after apply: A=" + a + Fmt(L" B=%08X applied=%d marker=%d", b, TweakIsApplied(t), BackupHas(L"T", L"selftest")));
    RevertTweak(t);
    a.clear(); bool bExists = RegReadDword(HKEY_CURRENT_USER, K, L"B", b);
    RegReadSz(HKEY_CURRENT_USER, K, L"A", a);
    line(L"after revert: A=" + a + Fmt(L" (ожидается orig) B exists=%d (ожидается 0) backupFile=%d", bExists, GetFileAttributesW(bk.c_str()) != INVALID_FILE_ATTRIBUTES));
    RegDeleteTreeW(HKEY_CURRENT_USER, K.c_str());
    SetBackupPath(L"");

    RefreshTweakStates();
    int tot = 0, av = 0, ap = 0, rec = 0;
    for (auto& tw : Tweaks()) { tot++; if (tw.available) av++; if (tw.applied) ap++; if (IsRecommended(tw)) rec++; }
    line(Fmt(L"tweaks total=%d available=%d applied=%d recommended=%d", tot, av, ap, rec));
    for (auto& tw : Tweaks()) line(Fmt(L"  [%s%s] %s — %s", tw.available ? L"" : L"N/A ", tw.applied ? L"ON " : L"off", tw.id.c_str(), tw.title.c_str()));
    for (auto& c : Cleaners()) line(L"clean: " + c.title + L" = " + (MeasureCleaner(c) >= 0 ? FormatSize(c.size) : L"-"));
    {
        std::wstring rep; FortniteSelfTest(outFile + L".fortnite.ini", rep);
        line(L"fortnite ini edit test (на копии): " + rep);
        auto fi = FortniteScan();
        line(Fmt(L"fortnite: ini=%d running=%d mode=%s quality=%s fps=%s window=%s shadow=%d backup=%d",
                 fi.iniFound, fi.running, fi.mode.c_str(), fi.quality.c_str(), fi.fpsLimit.c_str(), fi.window.c_str(), fi.shadow, fi.backup));
    }
    auto su = EnumStartup();
    for (auto& s : su) line(L"startup: " + s.name + (s.enabled ? L" [on] " : L" [off] ") + s.source);
    auto& s = Sys();
    line(L"cpu: " + s.cpu + Fmt(L" %d/%d", s.cores, s.threads));
    line(L"gpu: " + s.gpu + L" " + FormatSize(s.vram));
    line(L"os: " + s.os + L" " + s.build + L" plan: " + s.plan);
    line(L"ram: " + s.ramType + Fmt(L" %d MT/s modules=%d", s.ramSpeed, s.ramModules));
    line(L"monitor: " + s.monitor + Fmt(L" max=%d", s.monMaxHz));
    for (auto& tp : s.tips) line(Fmt(L"tip[%d]: ", tp.level) + tp.text);
    ULONGLONG t0 = GetTickCount64();
    auto games = DetectGames();
    line(Fmt(L"поиск игр: %d мс, найдено %d, в каталоге Steam %d", (int)(GetTickCount64() - t0), (int)games.size(), SteamCatalogCount()));
    for (auto& g : games) line(Fmt(L"game: %s [%s] cfg=%d exe=%s", g.name.c_str(), g.source.c_str(), g.cfg, g.exe.c_str()) + GameCfgDryRun(g));
    {   // режим матча: понижаем и возвращаем приоритет тестового процесса
        STARTUPINFOW si{ sizeof si }; PROCESS_INFORMATION pi{}; wchar_t cmd[] = L"cmd.exe /c pause";
        if (CreateProcessW(nullptr, cmd, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            DWORD a = GetPriorityClass(pi.hProcess); int r1 = MatchSelfTest(pi.dwProcessId, false); DWORD b = GetPriorityClass(pi.hProcess);
            int r2 = MatchSelfTest(0, true); DWORD c = GetPriorityClass(pi.hProcess);
            line(Fmt(L"режим матча: приоритет %04X → %04X → %04X, понижено=%d возвращено=%d", a, b, c, r1, r2));
            TerminateProcess(pi.hProcess, 0); CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
        }
        std::wstring err;
        SetMatchGames(games); int bg = 0; std::wstring now = MatchDetect(bg);
        line(Fmt(L"режим матча (без изменений): запущена игра «%s», фоновых процессов %d", now.c_str(), bg));
        // графический профиль: применить → вернуть на временном файле, содержимое должно совпасть побайтно
        std::wstring dir = outFile + L".ue"; CreateDirectoryW(dir.c_str(), nullptr); CreateDirectoryW((dir + L"\\Windows").c_str(), nullptr);
        std::wstring ini = dir + L"\\Windows\\GameUserSettings.ini";
        const std::string src = "\xEF\xBB\xBF[ScalabilityGroups]\r\nsg.ResolutionQuality=100\r\nsg.ViewDistanceQuality=3\r\nsg.ShadowQuality=3\r\nsg.TextureQuality=0\r\nsg.EffectsQuality=2\r\n\r\n[/Script/Engine.GameUserSettings]\r\nbUseVSync=True\r\nName=Проверка\r\n";
        auto rd = [](const std::wstring& p) { std::ifstream f(p, std::ios::binary); return std::string((std::istreambuf_iterator<char>(f)), {}); };
        { std::ofstream f(ini, std::ios::binary); f << src; }
        GameInfo ue; ue.key = L"t"; ue.name = L"Тест"; ue.cfg = GCFG_UE; ue.cfgDirs = { dir };
        std::wstring e1, e2; bool ap = GameCfgApply(ue, e1), st = GameCfgApplied(ue); std::string mid = rd(ini); bool again = GameCfgApply(ue, e2);
        bool rs = GameCfgRestore(ue, e1); bool same = rd(ini) == src;
        line(Fmt(L"профиль Unreal на временном файле: применён=%d виден=%d повторно=%d (%s) возвращён=%d байты совпали=%d", ap, st, again, e2.c_str(), rs, same));
        line(L"   после профиля: " + FromUtf8(mid.substr(3)));
        DeleteFileW(ini.c_str()); RemoveDirectoryW((dir + L"\\Windows").c_str()); RemoveDirectoryW(dir.c_str());
        // добавление своей игры (сам тестовый exe) и удаление из списка
        wchar_t self[MAX_PATH]; GetModuleFileNameW(nullptr, self, MAX_PATH);
        auto has = [&] { for (auto& g : DetectGames()) if (g.custom && IEq(g.exe, self)) return true; return false; };
        bool added = AddCustomGame(self, e1), seen = has(); RemoveCustomGame(self);
        line(Fmt(L"своя игра: добавлена=%d найдена=%d после удаления=%d", added, seen, has()));
        // пути сброса ввода должны существовать в этой Windows
        for (auto p : { L"Control Panel\\Keyboard", L"Control Panel\\Accessibility\\StickyKeys", L"Control Panel\\Accessibility\\Keyboard Response", L"Keyboard Layout\\Toggle" })
            line(std::wstring(L"ключ ввода ") + p + Fmt(L": %d", RegKeyExists(HKEY_CURRENT_USER, p)));
        line(Fmt(L"добавление explorer.exe запрещено: %d", !AddCustomGame(ExpandEnv(L"%WINDIR%\\explorer.exe"), err)));
    }
    {   // возможные проблемы (только проверка, ничего не исправляем)
        ULONGLONG t1 = GetTickCount64();
        auto pr = DetectProblems();
        line(Fmt(L"проблемы: %d за %d мс", (int)pr.size(), (int)(GetTickCount64() - t1)));
        for (auto& x : pr) line(Fmt(L"  [%d] kind=%d %s — %s%s", x.level, x.kind, x.title.c_str(), x.fixLabel.c_str(), x.confirm ? L" (с подтверждением)" : L""));
        for (auto& c : ActiveConnections()) line(Fmt(L"сеть: %s wifi=%d eth=%d virt=%d %.0f Мбит/с", c.name.c_str(), c.wifi, c.ethernet, c.virt, c.speed / 1e6));
        for (auto& c : Cleaners()) if (c.deep) line(L"глубокая очистка: " + c.title + L" = " + (MeasureCleaner(c) >= 0 ? FormatSize(c.size) : std::wstring(L"узнаем после")));
        wchar_t ev[8]{};
        if (GetEnvironmentVariableW(L"FO_SPEEDTEST", ev, 8)) {
            auto r = SpeedTest(nullptr);
            line(Fmt(L"тест скорости: %.1f Мбит/с (%.1f МБ), пинг %d, разброс %d, потери %d%% %s", r.mbps, r.mb, r.ping, r.jitter, r.loss, r.err.c_str()));
        }
    }
    std::ofstream f(outFile, std::ios::binary);
    std::string u = "\xEF\xBB\xBF" + ToUtf8(out);
    f.write(u.data(), u.size());
    return 0;
}

// ============================================================ точка входа
int WINAPI wWinMain(HINSTANCE hi, HINSTANCE, LPWSTR, int) {
    if (!RequireSupportedWindows(L"FullOptimizer")) return 0;
    int argc = 0; LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring shots, selftest, tweaktest;
    bool noAdmin = false;   // --noadmin: открыть окно без повышения прав (только для проверки интерфейса)
    bool onboard = false;   // --onboard: всегда начинать с выбора «новичок / профи» (запуск из AfterInstall)
    for (int i = 1; i < argc; i++) {
        if (i + 2 < argc && !wcscmp(argv[i], L"--steamtest")) return SteamTest(argv[i + 1], argv[i + 2]);
        if (i + 1 < argc && (!wcscmp(argv[i], L"--fpstest") || (i + 2 < argc && !wcscmp(argv[i], L"--fpslive")))) {
            // --fpstest отчёт: расчёты на выдуманных данных; --fpslive pid отчёт: настоящий замер и автопроверка на процессе (нужны права администратора)
            bool live = !wcscmp(argv[i], L"--fpslive"); InitTweaks(); InitSysInfo(); RefreshTweakStates(); std::wstring r, err; bool ok = true; std::atomic<bool> stop{ false };
            if (!live) ok = FpsSelfTest(r);
            else {
                DWORD pid = (DWORD)_wtoi(argv[i + 1]); ok = FpsEngine(err); FpsRun x; Sleep(1500);
                if (ok) { ok = FpsMeasure(pid, 8, x, stop, nullptr, err, true); r += Fmt(L"замер: %d, %.1f с, кадров %d, средний %.1f, 1%% low %.1f, 0.1%% low %.1f %s\r\n", ok, x.sec, x.frames, x.avg, x.low1, x.low01, err.c_str()); }
                GUID sc = ActiveScheme(); auto at = FpsAutoTweaks(); r += Fmt(L"твиков для автопроверки: %d\r\n", (int)at.size());
                if (ok && !at.empty()) { bool was = TweakIsApplied(Tweaks()[at[0]]); FpsAuto a; err.clear(); bool k = FpsAutoTest(at[0], pid, a, stop, nullptr, err, 3, 5, true); bool now = TweakIsApplied(Tweaks()[at[0]]); GUID s2 = ActiveScheme(); std::wstring g;
                    r += Fmt(L"автопроверка %s: %d %s | выкл %.1f вкл %.1f, %.2f%% ±%.2f%% | состояние твика %d → %d, схема та же %d, страховка убрана %d\r\n", Tweaks()[at[0]].id.c_str(), k, err.c_str(), a.avg.before, a.avg.after, a.avg.pct, a.avg.noise, was, now, IsEqualGUID(sc, s2), !RegReadSz(HKEY_CURRENT_USER, L"Software\\PCOptimizer", L"FpsAutoGuard", g)); ok = was == now; }
                if (!err.empty()) r += err; FpsEngineStop();
            }
            HANDLE f = CreateFileW(argv[live ? i + 2 : i + 1], GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr); if (f == INVALID_HANDLE_VALUE) return 2;
            std::string u = "\xEF\xBB\xBF" + ToUtf8(r); DWORD n; WriteFile(f, u.data(), (DWORD)u.size(), &n, nullptr); CloseHandle(f); return ok ? 0 : 1;
        }
        if (i + 1 < argc && !wcscmp(argv[i], L"--protest")) {
            CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED); InitTweaks(); InitSysInfo(); std::wstring r; bool ok = ProTweakTest(r);
            HANDLE f = CreateFileW(argv[i + 1], GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr); if (f == INVALID_HANDLE_VALUE) return 2;
            std::string u = "\xEF\xBB\xBF" + ToUtf8(r); DWORD n; WriteFile(f, u.data(), (DWORD)u.size(), &n, nullptr); CloseHandle(f); return ok ? 0 : 1;
        }
        if (i + 1 < argc && !wcscmp(argv[i], L"--uninsttest")) {   // проверка поиска остатков: чужое не трогает, полный цикл на выдуманной программе
            CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED); std::wstring r; bool ok = UninstallSelfTest(r);
            HANDLE f = CreateFileW(argv[i + 1], GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr); if (f == INVALID_HANDLE_VALUE) return 2;
            std::string u = "\xEF\xBB\xBF" + ToUtf8(r); DWORD n; WriteFile(f, u.data(), (DWORD)u.size(), &n, nullptr); CloseHandle(f); return ok ? 0 : 1;
        }
        if (i + 2 < argc && !wcscmp(argv[i], L"--valtest")) return ValorantTest(argv[i + 1], argv[i + 2]);
        if (!wcscmp(argv[i], L"--noadmin")) noAdmin = true;
        if (!wcscmp(argv[i], L"--quick")) g_shotsQuick = true;
        if (!wcscmp(argv[i], L"--onboard")) onboard = true;
    }
    for (int i = 1; i + 1 < argc; i++) {
        if (!wcscmp(argv[i], L"--shots")) shots = argv[i + 1];
        if (!wcscmp(argv[i], L"--selftest")) selftest = argv[i + 1];
        if (!wcscmp(argv[i], L"--tweaktest")) tweaktest = argv[i + 1];   // проверка: применить и откатить новые твики
        if (!wcscmp(argv[i], L"--ny")) g_nyForce = _wtoi(argv[i + 1]) ? 1 : 0;   // проверка: 1 — сезон, 0 — не сезон
        if (!wcscmp(argv[i], L"--framestat")) g_frameStatFile = argv[i + 1];   // проверка: счётчики кадров раз в секунду
        if (!wcscmp(argv[i], L"--snowtest")) g_snowTest = _wtoi(argv[i + 1]) != 0;
        if (!wcscmp(argv[i], L"--page")) g_startPage = !wcscmp(argv[i + 1], L"monitor") ? P_MONITOR : !wcscmp(argv[i + 1], L"uninstall") ? P_UNINST : !wcscmp(argv[i + 1], L"fps") ? P_FPS : !wcscmp(argv[i + 1], L"home") ? P_HOME : -1;
    }
    if (shots.empty() && selftest.empty() && tweaktest.empty() && !noAdmin && !IsAdmin()) {
        wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
        SHELLEXECUTEINFOW sei{ sizeof sei }; sei.lpVerb = L"runas"; sei.lpFile = exe; sei.nShow = SW_SHOWNORMAL;
        if (onboard) sei.lpParameters = L"--onboard";
        if (!ShellExecuteExW(&sei))
            MessageBoxW(nullptr, L"FullOptimizer меняет системные настройки, поэтому нужны права администратора.", L"FullOptimizer", MB_ICONINFORMATION);
        return 0;
    }

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (!ui::Init()) return 1;
    flatStyle = true;                       // 3.2: новый вид — только у FullOptimizer
    MUTED = 0xA0A6B8; DIM = 0x7A8196;       // второстепенный текст чуть светлее: раньше он терялся на тёмном фоне
    InitTweaks(); InitCleaners(); InitSysInfo(); InitPackages();
    LoadSettings();
    g_mode = LoadMode();
    if (g_mode == 0 || onboard) g_ob = OB_CHOOSE;   // первый запуск — спрашиваем «новичок или профи»

    if (!selftest.empty()) { RefreshTweakStates(); BuildTips(); return SelfTest(selftest); }
    if (!tweaktest.empty()) return TweakTest(tweaktest);
    if (!shots.empty()) {
        ScanWork(false); TakePending(); RefreshGames(); TakeProblems(); BuildTips(); AddFortniteTip();
        g_winget = WingetDetect();   // реальные состояния программ для скриншота магазина
        return Screenshots(shots);
    }

    Log(L"FullOptimizer " APP_VERSION L" запущен. Твиков: " + std::to_wstring(Tweaks().size()));
    if (!BackupRecs().empty()) Log(L"Найден backup.dat — ранее применённые изменения можно откатить");

    WNDCLASSEXW wc{ sizeof wc };
    wc.lpfnWndProc = WndProc; wc.hInstance = hi; wc.lpszClassName = L"PCOptimizerWnd";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(hi, MAKEINTRESOURCEW(1)); wc.hIconSm = wc.hIcon;
    RegisterClassExW(&wc);
    g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"FullOptimizer", WS_POPUP | WS_THICKFRAME | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX,
                             CW_USEDEFAULT, CW_USEDEFAULT, 100, 100, nullptr, nullptr, hi, nullptr);
    g_mainHwnd = g_hwnd;
    g_dpiScale = GetDpiForWindow(g_hwnd) / 96.f;
    g_scale = g_dpiScale * g_zoomPct / 100.f;
    g_scale *= FitScale(g_hwnd, g_scale, MIN_W, MIN_H);
    BOOL dark = TRUE; DwmSetWindowAttribute(g_hwnd, 20, &dark, sizeof dark);
    int corner = 2; DwmSetWindowAttribute(g_hwnd, 33, &corner, sizeof corner);
    COLORREF border = RGB(0x24, 0x29, 0x38); DwmSetWindowAttribute(g_hwnd, 34, &border, sizeof border);
    MARGINS mg{ 0, 0, 1, 0 }; DwmExtendFrameIntoClientArea(g_hwnd, &mg);
    PlaceInitial(g_hwnd, BASE_W, BASE_H, g_scale);
    ShowWindow(g_hwnd, SW_SHOW);
    SetTimer(g_hwnd, 1, 1000, nullptr);
    ApplySavedToolOpts();
    StartScan();          // при запуске сразу сканируем ПК
    if (g_startPage >= 0) g_page = g_startPage;   // --page: проверка нагрузки страниц с графиками
    if (FpsAutoRecover()) Log(L"↺ Автопроверка FPS была прервана — настройки питания возвращены");
    StartWingetDetect();  // параллельно — какие программы установлены и что можно обновить

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    CoUninitialize();
    return 0;
}
