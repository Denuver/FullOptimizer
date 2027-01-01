// Подсчёт кадров по событиям Windows. Провайдеры и номера событий — как в PresentMon (MIT, Intel):
//   Microsoft-Windows-DXGI    Present_Start 0x2a, PresentMultiplaneOverlay_Start 0x37   — Direct3D 10/11/12 и Vulkan/OpenGL через DXGI
//   Microsoft-Windows-D3D9    Present_Start 0x01                                        — старые игры на Direct3D 9
//   Microsoft-Windows-DxgKrnl Present_Info 0xb8, Flip_Info 0xa8, FlipMultiPlaneOverlay_Info 0xfc,
//                             PresentHistory_Start 0xab, Blit_Info 0xa6                 — запасной путь для Vulkan/OpenGL
// У процесса, который шлёт события DXGI/D3D9, считаем только их. Для остальных берём самый частый тип событий ядра,
// а не сумму: один кадр может дать несколько разных событий ядра — так кадры не считаются дважды.
#include "fpscount.h"
#include <evntrace.h>
#include <evntcons.h>
#include <evntprov.h>
#include <thread>
#include <mutex>
#include <atomic>
#include <deque>
#include <unordered_map>
#include <algorithm>
#include <cstddef>

namespace fps {
namespace {
const GUID G_DXGI    = { 0xCA11C036, 0x0102, 0x4A2D, { 0xA6, 0xAD, 0xF0, 0x3C, 0xFE, 0xD5, 0xD3, 0xC9 } };
const GUID G_D3D9    = { 0x783ACA0A, 0x790E, 0x4D7F, { 0x84, 0x51, 0xAA, 0x85, 0x05, 0x11, 0xC6, 0xB9 } };
const GUID G_DXGKRNL = { 0x802EC45A, 0x1E99, 0x4B83, { 0x99, 0x20, 0x87, 0xC9, 0x82, 0x77, 0xBA, 0x9D } };
const wchar_t* SESSION = L"FullOptimizer Presents";

enum Src { S_DXGI, S_DXGI_MPO, S_D3D9, S_K_PRESENT, S_K_FLIP, S_K_FLIPMPO, S_K_HISTORY, S_K_BLIT, S_N };
const int RUNTIME_END = S_K_PRESENT;   // источники < этого — события самих графических API

// first/total — для среднего FPS за всю игру: первая отметка и сколько всего кадров (история хранит только 12 с)
struct PidData { std::deque<int64_t> ts[S_N]; int64_t first[S_N] = {}; uint64_t total[S_N] = {}; int64_t last = 0; };

std::mutex g_mx;
std::unordered_map<DWORD, PidData> g_pids;
int64_t g_freq = 10000000;      // частота отметок времени (QPC или 100 нс)
bool g_qpc = true;              // какие отметки времени отдаёт сессия
TRACEHANDLE g_session = 0, g_trace = INVALID_PROCESSTRACE_HANDLE;
std::thread g_thread;
std::atomic<bool> g_running{ false };
std::atomic<uint64_t> g_events{ 0 };

// замер
bool g_rec = false;
int64_t g_recFrom = 0, g_recTo = INT64_MAX;   // события приходят с опозданием до секунды — отбираем по их собственному времени
DWORD g_recPid = 0;
std::vector<int64_t> g_recTs[S_N];

int64_t Now() {
    if (g_qpc) { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
    FILETIME f; GetSystemTimeAsFileTime(&f);
    return (int64_t)(((uint64_t)f.dwHighDateTime << 32) | f.dwLowDateTime);
}

void WINAPI OnEvent(PEVENT_RECORD e) {
    const EVENT_HEADER& h = e->EventHeader;
    USHORT id = h.EventDescriptor.Id;
    int src = -1;
    if (IsEqualGUID(h.ProviderId, G_DXGI)) src = id == 0x2a ? S_DXGI : id == 0x37 ? S_DXGI_MPO : -1;
    else if (IsEqualGUID(h.ProviderId, G_D3D9)) src = id == 0x01 ? S_D3D9 : -1;
    else if (IsEqualGUID(h.ProviderId, G_DXGKRNL))
        src = id == 0xb8 ? S_K_PRESENT : id == 0xa8 ? S_K_FLIP : id == 0xfc ? S_K_FLIPMPO : id == 0xab ? S_K_HISTORY : id == 0xa6 ? S_K_BLIT : -1;
    if (src < 0) return;
    g_events++;
    DWORD pid = h.ProcessId;
    if (pid == 0 || pid == 4) return;   // «Бездействие» и System — это не приложения
    int64_t t = h.TimeStamp.QuadPart;
    std::lock_guard<std::mutex> lk(g_mx);
    PidData& d = g_pids[pid];
    auto& q = d.ts[src];
    q.push_back(t);
    if (!d.first[src]) d.first[src] = t;
    d.total[src]++;
    int64_t keep = t - 12 * g_freq;   // 12 секунд истории — хватает на 1% low за 10 секунд
    while (!q.empty() && q.front() < keep) q.pop_front();
    if (t > d.last) d.last = t;
    if (g_rec && pid == g_recPid && t >= g_recFrom && t <= g_recTo) g_recTs[src].push_back(t);
}

ULONG EnableProvider(const GUID& g, UCHAR level, ULONGLONG any, ULONGLONG all, std::initializer_list<USHORT> ids) {
    // фильтр по номерам событий (Windows 8.1+): провайдер присылает только нужные события, а не весь поток
    std::vector<BYTE> fb(offsetof(EVENT_FILTER_EVENT_ID, Events) + sizeof(USHORT) * ids.size());
    auto f = (EVENT_FILTER_EVENT_ID*)fb.data();
    f->FilterIn = TRUE; f->Reserved = 0; f->Count = (USHORT)ids.size();
    int i = 0;
    for (USHORT x : ids) f->Events[i++] = x;
    EVENT_FILTER_DESCRIPTOR fd{};
    fd.Ptr = (ULONGLONG)(ULONG_PTR)fb.data(); fd.Size = (ULONG)fb.size(); fd.Type = EVENT_FILTER_TYPE_EVENT_ID;
    ENABLE_TRACE_PARAMETERS tp{};
    tp.Version = ENABLE_TRACE_PARAMETERS_VERSION_2;
    tp.EnableProperty = EVENT_ENABLE_PROPERTY_IGNORE_KEYWORD_0;
    tp.EnableFilterDesc = &fd; tp.FilterDescCount = 1;
    ULONG r = EnableTraceEx2(g_session, &g, EVENT_CONTROL_CODE_ENABLE_PROVIDER, level, any, all, 0, &tp);
    if (r != ERROR_SUCCESS) r = EnableTraceEx2(g_session, &g, EVENT_CONTROL_CODE_ENABLE_PROVIDER, level, any, all, 0, nullptr);
    return r;
}

struct Props {
    std::vector<BYTE> buf;
    EVENT_TRACE_PROPERTIES* p() { return (EVENT_TRACE_PROPERTIES*)buf.data(); }
    Props() {
        buf.assign(sizeof(EVENT_TRACE_PROPERTIES) + (wcslen(SESSION) + 1) * sizeof(wchar_t) + 16, 0);
        auto q = p();
        q->Wnode.BufferSize = (ULONG)buf.size();
        q->Wnode.ClientContext = 1;               // отметки времени — QueryPerformanceCounter
        q->Wnode.Flags = WNODE_FLAG_TRACED_GUID;
        q->LogFileMode = EVENT_TRACE_REAL_TIME_MODE;
        q->BufferSize = 4;                        // КБ: маленькие буферы — события доходят быстрее
        q->MinimumBuffers = 16; q->MaximumBuffers = 128;
        q->FlushTimer = 1;                        // не реже раза в секунду даже при редких кадрах
        q->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);
    }
};

// времена кадров (в единицах часов сессии) за окно [end - span, end]
void Deltas(const std::deque<int64_t>& q, int64_t end, int64_t span, std::vector<int64_t>& out) {
    out.clear();
    int64_t from = end - span;
    int64_t prev = -1;
    for (int64_t t : q) {
        if (t < from) { prev = t; continue; }
        if (prev >= 0 && t > prev) out.push_back(t - prev);
        prev = t;
    }
}

// какой источник считать кадрами этого процесса
int ChooseSrc(const PidData& d) {
    int64_t from = d.last - g_freq;
    auto countIn = [&](int s) { size_t n = 0; for (auto it = d.ts[s].rbegin(); it != d.ts[s].rend() && *it >= from; ++it) n++; return n; };
    int best = -1; size_t bc = 0;
    for (int s = 0; s < RUNTIME_END; s++) { size_t c = countIn(s); if (c > bc) { bc = c; best = s; } }
    if (best >= 0) return best;
    for (int s = RUNTIME_END; s < S_N; s++) { size_t c = countIn(s); if (c > bc) { bc = c; best = s; } }
    return best;
}
int SrcApi(int s) { return s < 0 ? API_NONE : s == S_D3D9 ? API_D3D9 : s < RUNTIME_END ? API_DXGI : API_KERNEL; }

bool StatsLocked(DWORD pid, const PidData& d, ProcFps& o) {
    o = ProcFps{}; o.pid = pid;
    if (!d.last || Now() - d.last > (g_freq * 5) / 2) return false;   // 2.5 с без кадров — процесс не рисует
    int s = ChooseSrc(d);
    if (s < 0) return false;
    o.api = SrcApi(s);
    std::vector<int64_t> dl;
    Deltas(d.ts[s], d.last, g_freq, dl);
    if (dl.empty()) return false;
    double sum = 0; int64_t peak = 0;
    for (auto x : dl) { sum += (double)x; if (x > peak) peak = x; }
    o.frameMs = sum / dl.size() * 1000.0 / g_freq;
    o.fps = o.frameMs > 0 ? 1000.0 / o.frameMs : 0;
    o.peakMs = peak * 1000.0 / g_freq;
    Deltas(d.ts[s], d.last, 10 * g_freq, dl);
    if (!dl.empty()) {
        std::sort(dl.begin(), dl.end());
        auto pct = [&](double q) {
            size_t k = std::min(dl.size() - 1, (size_t)(dl.size() * q));
            double ms = (double)dl[k] * 1000.0 / g_freq;
            return ms > 0 ? 1000.0 / ms : 0.0;
        };
        o.low1 = pct(0.99);
        o.low01 = pct(0.999);
    }
    if (d.first[s] && d.last > d.first[s] && d.total[s] > 1) {
        o.sessionSec = (double)(d.last - d.first[s]) / g_freq;
        o.avgSession = (d.total[s] - 1) / o.sessionSec;
    }
    return true;
}
}

const wchar_t* ApiName(int api) {
    switch (api) { case API_DXGI: return L"DirectX"; case API_D3D9: return L"DirectX 9"; case API_KERNEL: return L"Vulkan / OpenGL"; default: return L""; }
}

bool Start(std::wstring& err) {
    if (g_running) return true;
    Props pr;
    ULONG r = StartTraceW(&g_session, SESSION, pr.p());
    if (r == ERROR_ALREADY_EXISTS) {   // осталась от прошлого запуска (например, после аварийного выхода)
        Props stop;
        ControlTraceW(0, SESSION, stop.p(), EVENT_TRACE_CONTROL_STOP);
        Props again;
        r = StartTraceW(&g_session, SESSION, again.p());
    }
    if (r != ERROR_SUCCESS) {
        err = r == ERROR_ACCESS_DENIED ? L"нужны права администратора" : Fmt(L"Windows не дала запустить счётчик (ошибка %lu)", r);
        return false;
    }
    const UCHAR LVL = 4;   // TRACE_LEVEL_INFORMATION; события уровня 0 проходят при любом
    ULONG e1 = EnableProvider(G_DXGI, LVL, 0x8000000000000002ull, 0, { 0x2a, 0x37 });
    ULONG e2 = EnableProvider(G_D3D9, LVL, 0x8000000000000002ull, 0, { 0x01 });
    ULONG e3 = EnableProvider(G_DXGKRNL, LVL, 0x4000000008000001ull, 0, { 0xb8, 0xa8, 0xfc, 0xab, 0xa6 });
    if (e1 != ERROR_SUCCESS && e2 != ERROR_SUCCESS && e3 != ERROR_SUCCESS) {
        Props stop; ControlTraceW(g_session, nullptr, stop.p(), EVENT_TRACE_CONTROL_STOP); g_session = 0;
        err = Fmt(L"не удалось подключиться к событиям видео (ошибка %lu)", e1);
        return false;
    }
    EVENT_TRACE_LOGFILEW lf{};
    lf.LoggerName = (LPWSTR)SESSION;
    lf.ProcessTraceMode = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD | PROCESS_TRACE_MODE_RAW_TIMESTAMP;
    lf.EventRecordCallback = OnEvent;
    g_trace = OpenTraceW(&lf);
    if (g_trace == INVALID_PROCESSTRACE_HANDLE) {
        Props stop; ControlTraceW(g_session, nullptr, stop.p(), EVENT_TRACE_CONTROL_STOP); g_session = 0;
        err = Fmt(L"не удалось открыть поток событий (ошибка %lu)", GetLastError());
        return false;
    }
    // какие часы у сессии: 1 — QPC (мы просили его), 2 — системное время
    if (lf.LogfileHeader.ReservedFlags == 2) { g_qpc = false; g_freq = 10000000; }
    else { g_qpc = true; LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_freq = f.QuadPart; }
    g_running = true;
    g_thread = std::thread([] { ProcessTrace(&g_trace, 1, nullptr, nullptr); g_running = false; });
    return true;
}

void Stop() {
    if (g_session) { Props stop; ControlTraceW(g_session, nullptr, stop.p(), EVENT_TRACE_CONTROL_STOP); g_session = 0; }
    if (g_trace != INVALID_PROCESSTRACE_HANDLE) { CloseTrace(g_trace); g_trace = INVALID_PROCESSTRACE_HANDLE; }
    if (g_thread.joinable()) g_thread.join();
    g_running = false;
}

bool Running() { return g_running; }
uint64_t EventsSeen() { return g_events; }

bool Stats(DWORD pid, ProcFps& out) {
    std::lock_guard<std::mutex> lk(g_mx);
    auto it = g_pids.find(pid);
    if (it == g_pids.end()) { out = ProcFps{}; out.pid = pid; return false; }
    return StatsLocked(pid, it->second, out);
}

std::vector<float> FrameTimes(DWORD pid, int maxN) {
    std::vector<float> r;
    std::lock_guard<std::mutex> lk(g_mx);
    auto it = g_pids.find(pid);
    if (it == g_pids.end()) return r;
    int s = ChooseSrc(it->second);
    if (s < 0) return r;
    const auto& q = it->second.ts[s];
    size_t n = q.size();
    size_t from = n > (size_t)maxN + 1 ? n - maxN - 1 : 0;
    for (size_t i = from + 1; i < n; i++) r.push_back((float)((q[i] - q[i - 1]) * 1000.0 / g_freq));
    return r;
}

std::vector<ProcFps> Active(double minFps) {
    std::vector<ProcFps> r;
    std::lock_guard<std::mutex> lk(g_mx);
    int64_t now = Now();
    for (auto it = g_pids.begin(); it != g_pids.end();) {
        if (now - it->second.last > 15 * g_freq && !(g_rec && it->first == g_recPid)) { it = g_pids.erase(it); continue; }   // давно не рисует — забыть
        ProcFps p;
        if (StatsLocked(it->first, it->second, p) && p.fps >= minFps) r.push_back(p);
        ++it;
    }
    std::sort(r.begin(), r.end(), [](const ProcFps& a, const ProcFps& b) { return a.fps > b.fps; });
    return r;
}

void RecordStart(DWORD pid) {
    std::lock_guard<std::mutex> lk(g_mx);
    for (auto& v : g_recTs) v.clear();
    g_recPid = pid; g_recFrom = Now(); g_recTo = INT64_MAX; g_rec = true;
}

std::vector<double> RecordStop() {
    { std::lock_guard<std::mutex> lk(g_mx); g_recTo = Now(); }
    Sleep(1300);   // дождаться последних событий замера
    std::lock_guard<std::mutex> lk(g_mx);
    g_rec = false;
    // кадры — из того источника, которого за замер больше; приоритет у событий DXGI/D3D9
    int best = -1; size_t bc = 0;
    for (int s = 0; s < RUNTIME_END; s++) if (g_recTs[s].size() > bc) { bc = g_recTs[s].size(); best = s; }
    if (best < 0) for (int s = RUNTIME_END; s < S_N; s++) if (g_recTs[s].size() > bc) { bc = g_recTs[s].size(); best = s; }
    std::vector<double> ms;
    if (best >= 0) {
        auto& v = g_recTs[best];
        for (size_t i = 1; i < v.size(); i++) if (v[i] > v[i - 1]) ms.push_back((v[i] - v[i - 1]) * 1000.0 / g_freq);
    }
    for (auto& v : g_recTs) v.clear();
    return ms;
}

bool Recording() { std::lock_guard<std::mutex> lk(g_mx); return g_rec; }
DWORD RecordPid() { std::lock_guard<std::mutex> lk(g_mx); return g_recPid; }
size_t RecordFrames() {
    std::lock_guard<std::mutex> lk(g_mx);
    size_t m = 0;
    for (int s = 0; s < RUNTIME_END; s++) m = std::max(m, g_recTs[s].size());
    if (!m) for (int s = RUNTIME_END; s < S_N; s++) m = std::max(m, g_recTs[s].size());
    return m;
}
}
