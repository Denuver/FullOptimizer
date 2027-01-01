// Общий профиль драйвера NVIDIA (то же, что «Управление параметрами 3D» в Панели NVIDIA).
// Номера функций и параметров — из официальных заголовков NVIDIA: github.com/NVIDIA/nvapi (nvapi_interface.h, NvApiDriverSettings.h).
#include "app.h"
#include <mutex>

#pragma pack(push, 4)
struct DrsVal { union { uint32_t u32; struct { uint32_t len; BYTE data[4096]; } bin; wchar_t str[2048]; }; };
struct DrsSetting { uint32_t version; wchar_t name[2048]; uint32_t id, type, location, isPredef, predefValid; DrsVal predef, cur; };
#pragma pack(pop)
static_assert(sizeof(DrsSetting) == 12320, "NVDRS_SETTING_V1");

static const int NV_OK = 0, NV_NOT_FOUND = -160, NV_FAIL = -1;
static struct {
    HMODULE dll; int (*Init)(); int (*Create)(void**); int (*Destroy)(void*); int (*Load)(void*); int (*Save)(void*); int (*Base)(void*, void**);
    int (*Get)(void*, void*, uint32_t, DrsSetting*); int (*Set)(void*, void*, DrsSetting*); int (*Del)(void*, void*, uint32_t); int (*Restore)(void*, void*, uint32_t); bool ok, tried;
} nv;
static std::mutex g_nvMx;

static bool Load() {
    if (nv.tried) return nv.ok;
    nv.tried = true; nv.dll = LoadLibraryExW(L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32); if (!nv.dll) return false;
    auto q = (void* (*)(uint32_t))GetProcAddress(nv.dll, "nvapi_QueryInterface"); if (!q) return false;
    nv.Init = (decltype(nv.Init))q(0x0150e828); nv.Create = (decltype(nv.Create))q(0x0694d52e); nv.Destroy = (decltype(nv.Destroy))q(0xdad9cff8);
    nv.Load = (decltype(nv.Load))q(0x375dbd6b); nv.Save = (decltype(nv.Save))q(0xfcbc7e14); nv.Base = (decltype(nv.Base))q(0xda8466a0);
    nv.Get = (decltype(nv.Get))q(0x73bf8338); nv.Set = (decltype(nv.Set))q(0x577dd202); nv.Del = (decltype(nv.Del))q(0xe4a26362); nv.Restore = (decltype(nv.Restore))q(0x53f0381e);
    return nv.ok = nv.Init && nv.Create && nv.Destroy && nv.Load && nv.Save && nv.Base && nv.Get && nv.Set && nv.Del && nv.Restore && nv.Init() == NV_OK;
}
static const struct { const wchar_t* id; uint32_t set, val; } NV[4] = {
    { L"gpu.nvp_power",   0x1057EB71, 1 },            // PREFERRED_PSTATE = PREFER_MAX
    { L"gpu.nvp_frames",  0x007BA09E, 1 },            // PRERENDERLIMIT = 1
    { L"gpu.nvp_shader",  0x00AC8497, 0xFFFFFFFF },   // PS_SHADERDISKCACHE_MAX_SIZE = MAX
    { L"gpu.nvp_texture", 0x00CE2691, 0x14 },         // QUALITY_ENHANCEMENTS = HIGHPERFORMANCE
};
// открытие профиля занимает ~0,2 с, поэтому читаем все параметры сразу и помним 5 секунд (или до записи)
static struct { int r; uint32_t v; bool u; } g_cache[4]; static ULONGLONG g_cacheAt;
// op: 0 — прочитать всё в g_cache, 1 — записать v, 2 — убрать своё значение (вернуть значение драйвера)
static int Work(int op, uint32_t id, uint32_t v, DrsSetting* s) {
    if (!Load()) return NV_FAIL;
    void *ses = nullptr, *prof = nullptr; int r = nv.Create(&ses); if (r != NV_OK) return r;
    r = nv.Load(ses); if (r == NV_OK) r = nv.Base(ses, &prof);
    if (r == NV_OK) {
        if (op == 0) {
            for (int i = 0; i < 4; i++) { ZeroMemory(s, sizeof *s); s->version = sizeof(DrsSetting) | (1 << 16); int q = nv.Get(ses, prof, NV[i].set, s); g_cache[i].r = q; g_cache[i].v = q == NV_OK ? s->cur.u32 : 0; g_cache[i].u = q == NV_OK && s->location == 0 && !s->isPredef; }
            g_cacheAt = GetTickCount64(); nv.Destroy(ses); return NV_OK;
        }
        ZeroMemory(s, sizeof *s); s->version = sizeof(DrsSetting) | (1 << 16); int g = nv.Get(ses, prof, id, s);
        bool has = g == NV_OK && s->location == 0;   // 0 — значение лежит в самом профиле, а не унаследовано
        {
            if (op == 1) { ZeroMemory(s, sizeof *s); s->version = sizeof(DrsSetting) | (1 << 16); s->id = id; s->type = 0; s->cur.u32 = v; r = nv.Set(ses, prof, s); }
            else if (!has || s->isPredef) r = NV_OK;
            else r = s->predefValid ? nv.Restore(ses, prof, id) : nv.Del(ses, prof, id);
            if (r == NV_OK) r = nv.Save(ses);
        }
    }
    nv.Destroy(ses); return r;
}
// драйвер могут обновлять прямо сейчас: сбой внутри его библиотеки не должен закрывать программу
static int Safe(int op, uint32_t id, uint32_t v, DrsSetting* s) {
    __try { return Work(op, id, v, s); }
    __except (EXCEPTION_EXECUTE_HANDLER) { nv.ok = false; nv.tried = true; return NV_FAIL; }
}
static int Drs(int op, uint32_t id, uint32_t& v, bool& user) { static DrsSetting s; 
    std::lock_guard<std::mutex> l(g_nvMx);
    if (op) { g_cacheAt = 0; return Safe(op, id, v, &s); }
    if (!g_cacheAt || GetTickCount64() - g_cacheAt > 5000) { int r = Safe(0, id, 0, &s); if (r != NV_OK) return r; }
    for (int i = 0; i < 4; i++) if (NV[i].set == id) { v = g_cache[i].v; user = g_cache[i].u; return g_cache[i].r; }
    return NV_FAIL;
}

std::wstring NvProfileRaw(const std::wstring& id) {   // для проверки: код ответа, значение, задано ли пользователем
    for (auto& n : NV) if (id == n.id) { uint32_t v = 0; bool u = false; int r = Drs(0, n.set, v, u); return Fmt(L"%d:%08x:%d", r, v, u); }
    return L"";
}
void AddNvProfileTweaks(std::vector<Tweak>& all) {
    if (GetFileAttributesW(ExpandEnv(L"%WINDIR%\\System32\\nvapi64.dll").c_str()) == INVALID_FILE_ATTRIBUTES) return;
    auto add = [&](int i, const wchar_t* title, const wchar_t* desc, int risk, bool desk) {
        Tweak t; t.id = NV[i].id; t.cat = CAT_GPU; t.title = title; t.desc = desc; t.risk = risk; t.desktopOnly = desk;
        uint32_t set = NV[i].set, val = NV[i].val; std::wstring id = t.id, name = title;
        t.check = [=] { uint32_t v = 0; bool u = false; return Drs(0, set, v, u) == NV_OK && v == val; };
        t.apply = [=] {
            uint32_t v = 0; bool u = false; int r = Drs(0, set, v, u);
            if (r != NV_OK && r != NV_NOT_FOUND) { Log(Fmt(L"✖ Драйвер NVIDIA не отвечает (код %d)", r)); return; }
            if (!BackupHas(L"N", id)) BackupPut(L"N", id, { u ? L"1" : L"0", std::to_wstring(v) });
            v = val; r = Drs(1, set, v, u); if (r != NV_OK) Log(Fmt(L"✖ Драйвер NVIDIA не принял параметр (код %d)", r));
        };
        t.revert = [=] {
            std::vector<std::wstring> f; bool had = BackupGet(L"N", id, f) && f.size() > 1 && f[0] == L"1"; uint32_t v = had ? (uint32_t)wcstoul(f[1].c_str(), nullptr, 10) : 0; bool u = false;
            int r = Drs(had ? 1 : 2, set, v, u); if (r == NV_OK) BackupErase(L"N", id); else Log(Fmt(L"✖ Не удалось вернуть параметр NVIDIA (код %d)", r));
        };
        all.push_back(t);
    };
    add(0, L"Профиль NVIDIA: максимальная производительность", L"Режим питания «Предпочтителен режим максимальной производительности» для всех игр — как в Панели NVIDIA. Частоты не падают, пока игра запущена. Видеокарта теплее.", RISK_MED, true);
    add(1, L"Профиль NVIDIA: один кадр в очереди", L"Процессор готовит не больше одного кадра заранее — меньше задержка мыши, когда упор в видеокарту. Если слабый процессор, средний FPS может немного упасть. В DirectX 12 и Vulkan очередью управляет сама игра.", RISK_MED, false);
    add(2, L"Профиль NVIDIA: кэш шейдеров без ограничения", L"Драйвер не удаляет готовые шейдеры из-за нехватки места: меньше повторной компиляции и рывков, если игр много. Кэш может занять десятки гигабайт на диске C:.", RISK_SAFE, false);
    add(3, L"Профиль NVIDIA: текстуры — «Высокая производительность»", L"Упрощённая фильтрация текстур. Несколько процентов FPS на слабых видеокартах; дальние поверхности чуть мыльнее.", RISK_SAFE, false);
}
