// Замер FPS до и после твиков и автопроверка твиков прямо в игре.
// FPS всегда немного «гуляет», поэтому разница считается настоящей, только если она больше погрешности:
//   до/после    — по разбросу повторных замеров (сравнение средних, распределение Стьюдента);
//   автопроверка — твик включается и выключается много раз подряд, сравниваются соседние отрезки.
#include "app.h"
#include "fpscount.h"
#include <powrprof.h>
#include <shlobj.h>
#include <fstream>
#include <sstream>
#include <cmath>
#include <numeric>
#include <algorithm>
#include <set>

static std::wstring Dir() { std::wstring d = ExpandEnv(L"%ProgramData%\\FullOptimizer"); CreateDirectoryW(d.c_str(), nullptr); return d; }
static std::wstring g_file;   // для проверки — другой файл
static std::wstring RunsFile() { return g_file.empty() ? Dir() + L"\\fps.tsv" : g_file; }
static std::wstring AutoFile() { return Dir() + L"\\fps_auto.tsv"; }

// ============================================================ статистика
static double Mean(const std::vector<double>& v) { return v.empty() ? 0 : std::accumulate(v.begin(), v.end(), 0.0) / v.size(); }
static double Var(const std::vector<double>& v) { if (v.size() < 2) return 0; double m = Mean(v), s = 0; for (double x : v) s += (x - m) * (x - m); return s / (v.size() - 1); }
static double T95(int df) {   // двусторонний 95% квантиль Стьюдента
    static const double T[] = { 0, 12.71, 4.30, 3.18, 2.78, 2.57, 2.45, 2.36, 2.31, 2.26, 2.23, 2.20, 2.18, 2.16, 2.14, 2.13 };
    return df < 1 ? 12.71 : df <= 15 ? T[df] : 2.0;
}
bool FpsFromFrames(std::vector<double> ms, FpsRun& r) {
    if (ms.size() < 60) return false;
    double sum = std::accumulate(ms.begin(), ms.end(), 0.0); if (sum <= 0) return false;
    r.frames = (int)ms.size(); r.sec = sum / 1000; r.avg = ms.size() * 1000.0 / sum;
    // ряд для графика: средний FPS за каждую из 60 частей замера
    r.series.clear(); double part = sum / 60, acc = 0; int n = 0;
    for (double x : ms) { acc += x; n++; if (acc >= part) { r.series.push_back((float)(n * 1000.0 / acc)); acc = 0; n = 0; } }
    std::sort(ms.begin(), ms.end());
    auto q = [&](double p) { double x = ms[std::min(ms.size() - 1, (size_t)(ms.size() * p))]; return x > 0 ? 1000.0 / x : 0; };
    r.low1 = q(0.99); r.low01 = q(0.999);
    return true;
}

static FpsDelta Compare(const std::vector<double>& a, const std::vector<double>& b, double rough, double floorPct) {
    FpsDelta d; d.before = Mean(a); d.after = Mean(b);
    if (d.before <= 0) return d;
    d.pct = (d.after / d.before - 1) * 100;
    int df = (int)a.size() + (int)b.size() - 2;
    if (a.size() < 2 || b.size() < 2) d.noise = rough;   // один замер: разброс неизвестен — берём обычный для игр
    else {
        double sp = ((a.size() - 1) * Var(a) + (b.size() - 1) * Var(b)) / df, se = std::sqrt(sp * (1.0 / a.size() + 1.0 / b.size()));
        d.noise = std::max(floorPct, T95(df) * se / d.before * 100);
    }
    d.sign = d.pct > d.noise ? 1 : d.pct < -d.noise ? -1 : 0;
    return d;
}

// ============================================================ хранение
static std::vector<std::wstring> Split(const std::wstring& s, wchar_t c) { std::vector<std::wstring> r; size_t p = 0; for (;;) { size_t e = s.find(c, p); r.push_back(s.substr(p, e - p)); if (e == std::wstring::npos) return r; p = e + 1; } }
static std::vector<std::wstring> ReadLines(const std::wstring& f) {
    std::ifstream in(f, std::ios::binary); std::stringstream ss; ss << in.rdbuf(); std::vector<std::wstring> r;
    for (auto& l : Split(FromUtf8(ss.str()), L'\n')) { std::wstring x = l; while (!x.empty() && x.back() == L'\r') x.pop_back(); if (!x.empty()) r.push_back(x); }
    return r;
}
static bool WriteLines(const std::wstring& f, const std::vector<std::wstring>& v) {
    std::wstring t = f + L".tmp", s; for (auto& l : v) s += l + L"\r\n"; std::string u = ToUtf8(s);
    { std::ofstream o(t, std::ios::binary | std::ios::trunc); if (!o) return false; o.write(u.data(), u.size()); o.close(); if (o.fail()) return false; }
    return MoveFileExW(t.c_str(), f.c_str(), MOVEFILE_REPLACE_EXISTING) != FALSE;
}
static std::wstring Clean(std::wstring s) { for (auto& c : s) if (c < 32 || c == L'|') c = L' '; return s; }
std::vector<FpsRun> FpsLoadRuns() {
    std::vector<FpsRun> r;
    for (auto& l : ReadLines(RunsFile())) {
        auto f = Split(l, L'\t'); if (f.size() < 12) continue;
        FpsRun x; x.when = _wcstoui64(f[0].c_str(), nullptr, 10); x.boot = _wcstoui64(f[1].c_str(), nullptr, 10); x.exe = f[2]; x.title = f[3];
        x.sec = _wtof(f[4].c_str()); x.frames = _wtoi(f[5].c_str()); x.avg = _wtof(f[6].c_str()); x.low1 = _wtof(f[7].c_str()); x.low01 = _wtof(f[8].c_str()); x.hz = _wtoi(f[9].c_str());
        for (auto& t : Split(f[10], L',')) if (!t.empty()) x.tweaks.insert(t);
        for (auto& t : Split(f[11], L',')) if (!t.empty()) x.series.push_back((float)_wtof(t.c_str()));
        if (x.avg > 0) r.push_back(x);
    }
    return r;
}
bool FpsSaveRuns(const std::vector<FpsRun>& v) {
    std::vector<std::wstring> o; size_t from = v.size() > 200 ? v.size() - 200 : 0;
    for (size_t i = from; i < v.size(); i++) {
        auto& x = v[i]; std::wstring t, s; for (auto& k : x.tweaks) t += (t.empty() ? L"" : L",") + k; for (float y : x.series) s += (s.empty() ? L"" : L",") + Fmt(L"%.1f", y);
        std::wstring l = Fmt(L"%llu\t%llu\t", x.when, x.boot); l += Clean(x.exe) + L"\t" + Clean(x.title);
        o.push_back(l + Fmt(L"\t%.2f\t%d\t%.3f\t%.3f\t%.3f\t%d\t", x.sec, x.frames, x.avg, x.low1, x.low01, x.hz) + t + L"\t" + s);
    }
    return WriteLines(RunsFile(), o);
}
std::set<std::wstring> FpsTweakSet() {   // какие твики включены сейчас (удаление приложений на FPS не влияет)
    std::set<std::wstring> r; for (auto& t : Tweaks()) if (t.applied && t.cat != CAT_APPS) r.insert(t.id); return r;
}
unsigned long long FpsBootId() {   // время загрузки Windows с точностью до минуты: изменилось — была перезагрузка
    FILETIME n; GetSystemTimeAsFileTime(&n); unsigned long long now = ((unsigned long long)n.dwHighDateTime << 32) | n.dwLowDateTime;
    return (now / 10000 - GetTickCount64()) / 60000;
}

// ============================================================ сравнение «до» и «после»
FpsCompare FpsMakeCompare(const std::vector<FpsRun>& all, const std::wstring& exe) {
    FpsCompare c; std::vector<const FpsRun*> v; for (auto& r : all) if (IEq(r.exe, exe)) v.push_back(&r);
    if (v.empty()) return c;
    const FpsRun* last = v.back(); const FpsRun* prev = nullptr;
    for (size_t i = v.size(); i-- > 0;) if (v[i]->tweaks != last->tweaks) { prev = v[i]; break; }
    std::vector<double> a1, a2, l1, l2, z1, z2; unsigned long long b1 = 0, b2 = 0;
    for (auto r : v) {
        if (r->tweaks == last->tweaks) { a2.push_back(r->avg); l2.push_back(r->low1); z2.push_back(r->low01); c.after = *r; b2 = r->boot; c.nAfter++; }
        else if (prev && r->tweaks == prev->tweaks) { a1.push_back(r->avg); l1.push_back(r->low1); z1.push_back(r->low01); c.before = *r; b1 = r->boot; c.nBefore++; }
    }
    c.have = true;
    if (!prev) return c;
    c.pair = true;
    for (auto& id : last->tweaks) if (!prev->tweaks.count(id)) c.changed.push_back({ id, true });
    for (auto& id : prev->tweaks) if (!last->tweaks.count(id)) c.changed.push_back({ id, false });
    bool rebooted = b2 > b1 + 1 || b1 > b2 + 1;
    for (auto& x : c.changed) for (auto& t : Tweaks()) if (t.id == x.id) { x.pending = t.reboot && !rebooted; if (x.pending) c.pending++; }
    c.avg = Compare(a1, a2, 5, 2); c.low1 = Compare(l1, l2, 10, 4); c.low01 = Compare(z1, z2, 20, 8);
    c.rough = a1.size() < 2 || a2.size() < 2;
    // FPS стоит на частоте монитора — упёрся в VSync или лимит, твики в цифрах не видны
    int hz = last->hz; if (hz > 0 && std::fabs(c.avg.before - hz) < hz * 0.02 && std::fabs(c.avg.after - hz) < hz * 0.02) c.capped = true;
    int s = c.avg.sign, l = c.low1.sign;
    c.verdict = s > 0 && l < 0 || s < 0 && l > 0 ? FV_MIXED : s > 0 || l > 0 ? FV_BETTER : s < 0 || l < 0 ? FV_WORSE : FV_SAME;
    return c;
}

// ============================================================ замер
bool FpsEngine(std::wstring& err) { return fps::Start(err); }
void FpsEngineStop() { fps::Stop(); }
double FpsNow(DWORD pid) { fps::ProcFps p; return fps::Stats(pid, p) ? p.fps : 0; }
DWORD FpsForeground(std::wstring& exe, std::wstring& title) {
    HWND h = GetForegroundWindow(); DWORD pid = 0; if (!h) return 0;
    GetWindowThreadProcessId(h, &pid);
    if (!pid || pid == GetCurrentProcessId()) return 0;
    wchar_t b[1024]; DWORD n = 1024; exe = L""; title = L"";
    if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) { if (QueryFullProcessImageNameW(p, 0, b, &n)) exe = std::wstring(b, n); CloseHandle(p); }
    exe = exe.substr(exe.find_last_of(L'\\') + 1);
    for (auto s : { L"explorer.exe", L"searchhost.exe", L"startmenuexperiencehost.exe", L"lockapp.exe", L"dwm.exe", L"shellexperiencehost.exe" }) if (IEq(exe, s)) return 0;
    wchar_t t[200]{}; GetWindowTextW(h, t, 200); title = t; while (!title.empty() && iswspace(title.back())) title.pop_back();
    if (title.empty() || title.size() > 60) { title = exe; if (title.size() > 4) title.resize(title.size() - 4); }
    return pid;
}
static DWORD ForegroundPid() { DWORD p = 0; if (HWND h = GetForegroundWindow()) GetWindowThreadProcessId(h, &p); return p; }
// ждём ms миллисекунд; away — сколько из них игра была не на экране
static bool Wait(DWORD pid, int ms, int& away, const std::atomic<bool>& stop, const std::function<void(int)>& tick) {
    for (int t = 0; t < ms; t += 100) { if (stop) return false; Sleep(100); if (pid && ForegroundPid() != pid) away += 100; if (tick) tick(t + 100); }
    return true;
}
bool FpsMeasure(DWORD pid, int sec, FpsRun& r, const std::atomic<bool>& stop, std::function<void(int)> tick, std::wstring& err, bool anyWindow) {
    int away = 0;
    fps::RecordStart(pid);
    bool full = Wait(anyWindow ? 0 : pid, sec * 1000, away, stop, tick);
    auto ms = fps::RecordStop();
    if (!full) { err = L"замер остановлен"; return false; }
    if (away > sec * 100) { err = L"игра была свёрнута — замер не засчитан"; return false; }
    if (!FpsFromFrames(ms, r)) { err = L"игра почти не выводила кадры"; return false; }
    return true;
}

// ============================================================ автопроверка
static const wchar_t* AUTO_IDS[] = { L"perf.parking", L"perf.boost", L"perf.epp", L"perf.minstate", L"perf.aspm", L"perf.incthr", L"perf.dechold", L"perf.latencyhint" };   // действуют сразу, без перезапуска игры и ПК
std::vector<int> FpsAutoTweaks() {
    std::vector<int> r; for (auto id : AUTO_IDS) for (int i = 0; i < (int)Tweaks().size(); i++) if (Tweaks()[i].id == id && Tweaks()[i].available && !Tweaks()[i].pow.empty()) r.push_back(i); return r;
}
static bool PGet(const GUID& s, const PowOp& p, DWORD& v) { return PowerReadACValueIndex(nullptr, &s, &p.sub, &p.setting, &v) == ERROR_SUCCESS; }
static bool PSet(const GUID& s, const PowOp& p, DWORD v) { return PowerWriteACValueIndex(nullptr, &s, &p.sub, &p.setting, v) == ERROR_SUCCESS && PowerSetActiveScheme(nullptr, &s) == ERROR_SUCCESS; }
// исходные значения на время проверки лежат в реестре: если программа или ПК выключатся посреди неё, вернём их при следующем запуске
static const wchar_t* RK = L"Software\\PCOptimizer";
static void SaveGuard(const GUID& s, const std::vector<std::pair<PowOp, DWORD>>& v) { std::wstring t = GuidStr(s); for (auto& x : v) t += L";" + GuidStr(x.first.sub) + L"," + GuidStr(x.first.setting) + L"," + std::to_wstring(x.second); RegWriteSz(HKEY_CURRENT_USER, RK, L"FpsAutoGuard", t); }
static void ClearGuard() { RegDeleteKeyValueW(HKEY_CURRENT_USER, RK, L"FpsAutoGuard"); }
bool FpsAutoRecover() {
    std::wstring t; if (!RegReadSz(HKEY_CURRENT_USER, RK, L"FpsAutoGuard", t)) return false;
    auto f = Split(t, L';'); GUID s; bool any = false;
    if (StrGuid(f[0], s)) for (size_t i = 1; i < f.size(); i++) { auto g = Split(f[i], L','); PowOp p{}; if (g.size() == 3 && StrGuid(g[0], p.sub) && StrGuid(g[1], p.setting)) any |= PowerWriteACValueIndex(nullptr, &s, &p.sub, &p.setting, (DWORD)_wtoi(g[2].c_str())) == ERROR_SUCCESS; }
    GUID* act = nullptr; if (PowerGetActiveScheme(nullptr, &act) == ERROR_SUCCESS && act) { PowerSetActiveScheme(nullptr, act); LocalFree(act); }
    ClearGuard(); return any;
}
static void Paired(const std::vector<double>& off, const std::vector<double>& on, double floorPct, FpsDelta& d) {
    std::vector<double> p; for (size_t i = 0; i < off.size() && i < on.size(); i++) if (off[i] > 0) p.push_back((on[i] / off[i] - 1) * 100);
    d.before = Mean(off); d.after = Mean(on); d.pct = Mean(p);
    d.noise = p.size() < 3 ? 100 : std::max(floorPct, T95((int)p.size() - 1) * std::sqrt(Var(p) / p.size()));
    d.sign = d.pct > d.noise ? 1 : d.pct < -d.noise ? -1 : 0;
}
FpsAuto FpsJudge(const std::wstring& id, const std::vector<double>& offA, const std::vector<double>& onA, const std::vector<double>& offL, const std::vector<double>& onL) {
    FpsAuto r; r.id = id; Paired(offA, onA, 1, r.avg); Paired(offL, onL, 2, r.low1);
    int s = r.avg.sign, l = r.low1.sign;
    r.verdict = s > 0 && l < 0 || s < 0 && l > 0 ? FV_MIXED : s > 0 || l > 0 ? FV_BETTER : s < 0 || l < 0 ? FV_WORSE : FV_SAME;
    return r;
}
bool FpsAutoTest(int idx, DWORD pid, FpsAuto& out, const std::atomic<bool>& stop, std::function<void(int)> tick, std::wstring& err, int pairs, int blockSec, bool anyWindow) {
    Tweak& t = Tweaks()[idx]; GUID s = ActiveScheme();
    std::vector<std::pair<PowOp, DWORD>> orig; for (auto& p : t.pow) { DWORD v = 0; if (!PGet(s, p, v)) { err = L"параметр питания недоступен"; return false; } orig.push_back({ p, v }); }
    // «выключено» — ваше исходное значение из копии, а если её нет — стандартное
    std::vector<DWORD> off; for (auto& p : t.pow) { std::vector<std::wstring> f; off.push_back(BackupGet(L"V", t.id + L":" + GuidStr(p.setting), f) && f.size() >= 4 ? (DWORD)_wtoi(f[3].c_str()) : p.def); }
    bool differ = false; for (size_t i = 0; i < t.pow.size(); i++) if (off[i] != t.pow[i].value) differ = true;
    if (!differ) { err = L"значение и так стандартное — сравнивать нечего"; return false; }
    SaveGuard(s, orig);
    auto set = [&](bool on) { bool ok = true; for (size_t i = 0; i < t.pow.size(); i++) ok &= PSet(s, t.pow[i], on ? t.pow[i].value : off[i]); return ok; };
    std::vector<double> oa, na, ol, nl; bool ok = true; int away = 0, done = 0, total = pairs * 2 * blockSec;
    for (int k = 0; k < pairs && ok; k++) {
        double a[2]{}, l[2]{};
        for (int j = 0; j < 2 && ok; j++) {
            bool on = (k % 2 == 0) == (j == 1);   // порядок чередуется (выкл-вкл, вкл-выкл): плавный нагрев или смена сцены не исказит итог
            if (!set(on)) { err = L"Windows не дала изменить параметр питания — нужны права администратора"; ok = false; break; }
            auto tk = [&](int ms) { if (tick) tick((done * 1000 + ms) * 100 / (total * 1000)); };
            if (!Wait(anyWindow ? 0 : pid, 2000, away, stop, nullptr)) { err = L"проверка остановлена"; ok = false; break; }   // переходные кадры не считаем
            FpsRun r; if (!FpsMeasure(pid, blockSec - 2, r, stop, tk, err, anyWindow)) { ok = false; break; }
            a[on] = r.avg; l[on] = r.low1; done += blockSec;
        }
        if (ok) { oa.push_back(a[0]); na.push_back(a[1]); ol.push_back(l[0]); nl.push_back(l[1]); }
    }
    for (auto& x : orig) PSet(s, x.first, x.second);   // всё как было — менять или нет, решает пользователь
    ClearGuard();
    if (!ok) return false;
    out = FpsJudge(t.id, oa, na, ol, nl);
    return true;
}
std::vector<FpsAuto> FpsLoadAuto() {
    std::vector<FpsAuto> r;
    for (auto& l : ReadLines(AutoFile())) {
        auto f = Split(l, L'\t'); if (f.size() < 12) continue;
        FpsAuto a; a.id = f[0]; a.title = f[1]; a.when = _wcstoui64(f[2].c_str(), nullptr, 10); a.verdict = _wtoi(f[3].c_str());
        a.avg.before = _wtof(f[4].c_str()); a.avg.after = _wtof(f[5].c_str()); a.avg.pct = _wtof(f[6].c_str()); a.avg.noise = _wtof(f[7].c_str());
        a.low1.before = _wtof(f[8].c_str()); a.low1.after = _wtof(f[9].c_str()); a.low1.pct = _wtof(f[10].c_str()); a.low1.noise = _wtof(f[11].c_str()); r.push_back(a);
    }
    return r;
}
void FpsSaveAuto(const std::vector<FpsAuto>& v) {
    std::vector<std::wstring> o;
    for (auto& a : v) o.push_back(a.id + L"\t" + Clean(a.title) + Fmt(L"\t%llu\t%d\t%.3f\t%.3f\t%.3f\t%.3f\t%.3f\t%.3f\t%.3f\t%.3f", a.when, a.verdict, a.avg.before, a.avg.after, a.avg.pct, a.avg.noise, a.low1.before, a.low1.after, a.low1.pct, a.low1.noise));
    WriteLines(AutoFile(), o);
}

// ============================================================ проверка расчётов на выдуманных данных
bool FpsSelfTest(std::wstring& r) {
    bool all = true; auto T = [&](const wchar_t* n, bool ok) { r += Fmt(L"%s  %s\r\n", ok ? L"PASS" : L"FAIL", n); all &= ok; };
    unsigned seed = 7; auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return ((seed >> 8) & 0xFFFF) / 65535.0 - 0.5; };
    { FpsRun x; std::vector<double> ms(990, 5.0); ms.insert(ms.end(), 10, 50.0); bool ok = FpsFromFrames(ms, x); T(L"средний FPS и 1% low по кадрам", ok && std::fabs(x.avg - 1000 * 1000.0 / (990 * 5 + 500)) < 0.01 && std::fabs(x.low1 - 20) < 0.01); }
    { FpsRun x; T(L"слишком мало кадров — не засчитан", !FpsFromFrames(std::vector<double>(20, 5.0), x)); }
    g_file = ExpandEnv(L"%TEMP%\\fo_fps_test.tsv"); DeleteFileW(g_file.c_str());
    auto mk = [&](double a, double l, std::set<std::wstring> t, unsigned long long boot) { FpsRun x; x.exe = L"game.exe"; x.title = L"Игра\tтест"; x.avg = a; x.low1 = l; x.low01 = l * .7; x.sec = 60; x.frames = 9000; x.hz = 200; x.tweaks = t; x.boot = boot; x.when = 1; x.series = { 1.5f, 2.5f }; return x; };
    std::set<std::wstring> A = { L"perf.usb" }, B = { L"perf.usb", L"perf.boost" }, R = { L"perf.usb", L"perf.timer" };   // perf.timer требует перезагрузки
    auto cmp = [&](std::vector<FpsRun> v) { return FpsMakeCompare(v, L"GAME.exe"); };
    { std::vector<FpsRun> v = { mk(150, 100, A, 5), mk(180, 130, B, 5) }; FpsSaveRuns(v); auto w = FpsLoadRuns(); T(L"сохранение и чтение замеров", w.size() == 2 && w[1].tweaks == B && std::fabs(w[1].avg - 180) < 0.01 && w[0].series.size() == 2 && w[0].title == L"Игра тест"); }
    { auto c = cmp({ mk(150, 100, A, 5) }); T(L"один замер — сравнивать не с чем", c.have && !c.pair); }
    { auto c = cmp({ mk(150, 100, A, 5), mk(152, 101, A, 5), mk(149, 99, A, 5), mk(168, 115, B, 5), mk(170, 116, B, 5), mk(167, 114, B, 5) }); T(L"+12% при малом разбросе — лучше", c.verdict == FV_BETTER && !c.rough && c.changed.size() == 1 && c.changed[0].id == L"perf.boost" && c.changed[0].on); }
    { auto c = cmp({ mk(150, 100, A, 5), mk(152, 101, A, 5), mk(151, 99, A, 5), mk(135, 88, B, 5), mk(134, 87, B, 5), mk(136, 89, B, 5) }); T(L"−11% — хуже", c.verdict == FV_WORSE); }
    { auto c = cmp({ mk(150, 100, A, 5), mk(165, 112, A, 5), mk(140, 92, A, 5), mk(158, 106, B, 5), mk(144, 95, B, 5), mk(163, 110, B, 5) }); T(L"разница меньше разброса — без изменений", c.verdict == FV_SAME); }
    { auto c = cmp({ mk(150, 100, A, 5), mk(155, 104, B, 5) }); T(L"по одному замеру +3% не считается эффектом", c.verdict == FV_SAME && c.rough); }
    { auto c = cmp({ mk(150, 100, A, 5), mk(180, 130, R, 5) }); T(L"твик ждёт перезагрузки — помечен", c.pending == 1); }
    { auto c = cmp({ mk(150, 100, A, 5), mk(180, 130, R, 900) }); T(L"после перезагрузки — учитывается", c.pending == 0); }
    { auto c = cmp({ mk(199.5, 150, A, 5), mk(200, 150, B, 5) }); T(L"FPS упёрся в частоту монитора", c.capped); }
    { auto c = cmp({ mk(150, 100, A, 5), mk(190, 70, B, 5) }); T(L"средний выше, 1% low ниже — спорно", c.verdict == FV_MIXED); }
    DeleteFileW(g_file.c_str()); g_file.clear();
    // автопроверка: плавный уход сцены +2% за отрезок и шум ±1.5% не должны давать ложный вывод
    int wrong = 0, found = 0;
    for (int n = 0; n < 400; n++) for (int eff = 0; eff < 2; eff++) {
        std::vector<double> oa, na, ol, nl; double base = 150;
        for (int k = 0; k < 6; k++) { double a[2], l[2]; for (int j = 0; j < 2; j++) { bool on = (k % 2 == 0) == (j == 1); double f = base * (1 + 0.03 * rnd()) * (on && eff ? 1.05 : 1); a[on] = f; l[on] = f * .7 * (1 + 0.04 * rnd()); base *= 1.005; } oa.push_back(a[0]); na.push_back(a[1]); ol.push_back(l[0]); nl.push_back(l[1]); }
        auto j = FpsJudge(L"x", oa, na, ol, nl); if (eff) found += j.verdict == FV_BETTER; else wrong += j.verdict != FV_SAME;
    }
    r += Fmt(L"автопроверка: ложных выводов %.1f%%, эффект +5%% найден в %.1f%% случаев\r\n", wrong / 4.0, found / 4.0);
    T(L"ложных выводов меньше 10%", wrong < 40); T(L"эффект +5% находится почти всегда", found > 360);
    return all;
}
