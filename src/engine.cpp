#include "app.h"
#include <powrprof.h>
#include <set>

// ============================================================ реестр
static const wchar_t* RootStr(HKEY h) { return h == HKEY_LOCAL_MACHINE ? L"HKLM" : L"HKCU"; }
static HKEY StrRoot(const std::wstring& s) { return s == L"HKLM" ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER; }

struct RawVal { bool exists = false; DWORD type = 0; std::vector<BYTE> data; };

static RawVal ReadRaw(HKEY root, const std::wstring& path, const std::wstring& name) {
    RawVal v; HKEY k;
    if (RegOpenKeyExW(root, path.c_str(), 0, KEY_READ | KEY_WOW64_64KEY, &k) != ERROR_SUCCESS) return v;
    DWORD type = 0, size = 0;
    if (RegQueryValueExW(k, name.c_str(), nullptr, &type, nullptr, &size) == ERROR_SUCCESS) {
        v.data.resize(size + 2);
        if (RegQueryValueExW(k, name.c_str(), nullptr, &type, v.data.data(), &size) == ERROR_SUCCESS) {
            v.exists = true; v.type = type; v.data.resize(size);
        }
    }
    RegCloseKey(k);
    return v;
}
static bool WriteRaw(HKEY root, const std::wstring& path, const std::wstring& name, DWORD type, const BYTE* data, DWORD size) {
    HKEY k;
    if (RegCreateKeyExW(root, path.c_str(), 0, nullptr, 0, KEY_WRITE | KEY_WOW64_64KEY, nullptr, &k, nullptr) != ERROR_SUCCESS) return false;
    LONG r = RegSetValueExW(k, name.c_str(), 0, type, data, size);
    RegCloseKey(k);
    return r == ERROR_SUCCESS;
}
static bool DeleteVal(HKEY root, const std::wstring& path, const std::wstring& name) {
    HKEY k;
    if (RegOpenKeyExW(root, path.c_str(), 0, KEY_SET_VALUE | KEY_WOW64_64KEY, &k) != ERROR_SUCCESS) return true;
    LONG r = RegDeleteValueW(k, name.c_str());
    RegCloseKey(k);
    return r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND;
}
bool RegWriteDword(HKEY root, const std::wstring& path, const std::wstring& name, DWORD v) {
    return WriteRaw(root, path, name, REG_DWORD, (const BYTE*)&v, 4);
}
bool RegWriteSz(HKEY root, const std::wstring& path, const std::wstring& name, const std::wstring& v) {
    return WriteRaw(root, path, name, REG_SZ, (const BYTE*)v.c_str(), (DWORD)((v.size() + 1) * 2));
}
bool RegReadDword(HKEY root, const std::wstring& path, const std::wstring& name, DWORD& v) {
    RawVal r = ReadRaw(root, path, name);
    if (!r.exists || r.type != REG_DWORD || r.data.size() < 4) return false;
    v = *(DWORD*)r.data.data(); return true;
}
static std::wstring RawToStr(const RawVal& r) {
    std::wstring s((const wchar_t*)r.data.data(), r.data.size() / 2);
    while (!s.empty() && s.back() == 0) s.pop_back();
    return s;
}
bool RegReadSz(HKEY root, const std::wstring& path, const std::wstring& name, std::wstring& v) {
    RawVal r = ReadRaw(root, path, name);
    if (!r.exists || (r.type != REG_SZ && r.type != REG_EXPAND_SZ)) return false;
    v = RawToStr(r); return true;
}
bool RegKeyExists(HKEY root, const std::wstring& path) {
    HKEY k;
    if (RegOpenKeyExW(root, path.c_str(), 0, KEY_READ | KEY_WOW64_64KEY, &k) != ERROR_SUCCESS) return false;
    RegCloseKey(k); return true;
}
std::vector<std::wstring> RegSubkeys(HKEY root, const std::wstring& path) {
    std::vector<std::wstring> r; HKEY k;
    if (RegOpenKeyExW(root, path.c_str(), 0, KEY_READ | KEY_WOW64_64KEY, &k) != ERROR_SUCCESS) return r;
    wchar_t name[256];
    for (DWORD i = 0;; i++) {
        DWORD n = 256;
        if (RegEnumKeyExW(k, i, name, &n, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        r.push_back(name);
    }
    RegCloseKey(k);
    return r;
}

RegOp RD(HKEY root, const std::wstring& path, const std::wstring& name, DWORD v, DWORD def) { return { root, path, name, REG_DWORD, v, L"", DEF_DWORD, def, L"" }; }
RegOp RDx(HKEY root, const std::wstring& path, const std::wstring& name, DWORD v) { return { root, path, name, REG_DWORD, v, L"", DEF_DELETE, 0, L"" }; }
RegOp RS(HKEY root, const std::wstring& path, const std::wstring& name, const std::wstring& v, const std::wstring& def) { return { root, path, name, REG_SZ, 0, v, DEF_SZ, 0, def }; }
RegOp RSx(HKEY root, const std::wstring& path, const std::wstring& name, const std::wstring& v) { return { root, path, name, REG_SZ, 0, v, DEF_DELETE, 0, L"" }; }

static bool OpMatches(const RegOp& o) {
    RawVal v = ReadRaw(o.root, o.path, o.name);
    if (!v.exists) return false;
    if (o.type == REG_DWORD) return v.type == REG_DWORD && v.data.size() >= 4 && *(DWORD*)v.data.data() == o.d;
    if (v.type != REG_SZ && v.type != REG_EXPAND_SZ) return false;
    return IEq(RawToStr(v), o.s);
}
static bool OpWrite(const RegOp& o) {
    return o.type == REG_DWORD ? RegWriteDword(o.root, o.path, o.name, o.d) : RegWriteSz(o.root, o.path, o.name, o.s);
}
static bool OpWriteDefault(const RegOp& o) {
    switch (o.defKind) {
    case DEF_DELETE: return DeleteVal(o.root, o.path, o.name);
    case DEF_DWORD:  return RegWriteDword(o.root, o.path, o.name, o.defD);
    default:         return RegWriteSz(o.root, o.path, o.name, o.defS);
    }
}

static std::wstring ToHex(const std::vector<BYTE>& d) {
    static const wchar_t* h = L"0123456789abcdef";
    std::wstring s; for (BYTE b : d) { s += h[b >> 4]; s += h[b & 15]; } return s;
}
static std::vector<BYTE> FromHex(const std::wstring& s) {
    std::vector<BYTE> d;
    auto v = [](wchar_t c) { return c <= L'9' ? c - L'0' : (c | 32) - L'a' + 10; };
    for (size_t i = 0; i + 1 < s.size(); i += 2) d.push_back((BYTE)(v(s[i]) * 16 + v(s[i + 1])));
    return d;
}

static bool SameRegKey(const BackupRec& r, const RegOp& o) {
    return r.kind == L"R" && r.f.size() >= 3 && r.f[0] == RootStr(o.root) && IEq(r.f[1], o.path) && IEq(r.f[2], o.name);
}
static void BackupReg(const std::wstring& tweak, const RegOp& o) {
    for (auto& r : BackupRecs()) if (SameRegKey(r, o)) return;   // исходное значение уже сохранено
    RawVal v = ReadRaw(o.root, o.path, o.name);
    BackupPut(L"R", tweak, { RootStr(o.root), o.path, o.name, v.exists ? L"1" : L"0", std::to_wstring(v.type), ToHex(v.data) });
}
static bool RestoreRegRec(const BackupRec& r) {
    HKEY root = StrRoot(r.f[0]);
    if (r.f[3] == L"0") return DeleteVal(root, r.f[1], r.f[2]);
    auto data = FromHex(r.f[5]);
    return WriteRaw(root, r.f[1], r.f[2], (DWORD)_wtoi(r.f[4].c_str()), data.data(), (DWORD)data.size());
}

// ============================================================ службы
struct SvcState { bool exists = false; DWORD start = 0; bool delayed = false; };

static SvcState QuerySvc(const std::wstring& name) {
    SvcState s;
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return s;
    SC_HANDLE h = OpenServiceW(scm, name.c_str(), SERVICE_QUERY_CONFIG);
    if (h) {
        s.exists = true;
        DWORD need = 0; QueryServiceConfigW(h, nullptr, 0, &need);
        std::vector<BYTE> buf(need + 16);
        auto qc = (QUERY_SERVICE_CONFIGW*)buf.data();
        if (QueryServiceConfigW(h, qc, (DWORD)buf.size(), &need)) s.start = qc->dwStartType;
        SERVICE_DELAYED_AUTO_START_INFO di{}; DWORD n2 = 0;
        if (QueryServiceConfig2W(h, SERVICE_CONFIG_DELAYED_AUTO_START_INFO, (BYTE*)&di, sizeof di, &n2)) s.delayed = di.fDelayedAutostart != FALSE;
        CloseServiceHandle(h);
    }
    CloseServiceHandle(scm);
    return s;
}
static bool SetSvc(const std::wstring& name, DWORD start, bool delayed) {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return false;
    SC_HANDLE h = OpenServiceW(scm, name.c_str(), SERVICE_CHANGE_CONFIG | SERVICE_STOP | SERVICE_QUERY_STATUS);
    bool ok = false;
    if (h) {
        ok = ChangeServiceConfigW(h, SERVICE_NO_CHANGE, start, SERVICE_NO_CHANGE, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr) != FALSE;
        if (ok && start == SERVICE_AUTO_START) {
            SERVICE_DELAYED_AUTO_START_INFO di{ delayed ? TRUE : FALSE };
            ChangeServiceConfig2W(h, SERVICE_CONFIG_DELAYED_AUTO_START_INFO, &di);
        }
        if (ok && start == SERVICE_DISABLED) { SERVICE_STATUS ss; ControlService(h, SERVICE_CONTROL_STOP, &ss); }
        CloseServiceHandle(h);
    }
    CloseServiceHandle(scm);
    return ok;
}

// ============================================================ электропитание
GUID ActiveScheme() {
    GUID* g = nullptr; GUID r{};
    if (PowerGetActiveScheme(nullptr, &g) == ERROR_SUCCESS && g) { r = *g; LocalFree(g); }
    return r;
}
std::wstring SchemeName(const GUID& g) {
    DWORD size = 0;
    PowerReadFriendlyName(nullptr, &g, nullptr, nullptr, nullptr, &size);
    if (!size) return L"";
    std::vector<BYTE> buf(size + 2);
    if (PowerReadFriendlyName(nullptr, &g, nullptr, nullptr, buf.data(), &size) != ERROR_SUCCESS) return L"";
    return (const wchar_t*)buf.data();
}
static bool PowRead(const GUID& scheme, const PowOp& p, DWORD& v) {
    return PowerReadACValueIndex(nullptr, &scheme, &p.sub, &p.setting, &v) == ERROR_SUCCESS;
}
static bool PowWrite(const GUID& scheme, const GUID& sub, const GUID& setting, DWORD v) {
    if (PowerWriteACValueIndex(nullptr, &scheme, &sub, &setting, v) != ERROR_SUCCESS) return false;
    GUID act = ActiveScheme();
    if (IsEqualGUID(act, scheme)) PowerSetActiveScheme(nullptr, &scheme);
    return true;
}

// ============================================================ твики: проверка / применение / откат
static std::vector<RegOp> AllRegOps(Tweak& t) {
    std::vector<RegOp> ops = t.reg;
    if (t.dyn) { auto d = t.dyn(); ops.insert(ops.end(), d.begin(), d.end()); }
    return ops;
}

bool IsRecommended(const Tweak& t) { return t.rec && !(t.desktopOnly && Sys().laptop); }
bool InFullOptimize(const Tweak& t) { return IsRecommended(t) && t.cat != CAT_APPS && t.cat != CAT_EXPERT; }

bool TweakIsAvailable(Tweak& t) {
    if (t.win11Only && !IsWin11()) return false;   // настройка есть только в Windows 11
    if (t.check || t.apply) return true;
    bool any = !t.reg.empty() || !t.pow.empty();
    if (t.dyn && !t.dyn().empty()) any = true;
    for (auto& s : t.svc) if (QuerySvc(s.name).exists) any = true;
    return any;
}

bool TweakIsApplied(Tweak& t) {
    if (t.check) return t.check();
    auto ops = AllRegOps(t);
    bool any = false;
    for (auto& o : ops) { any = true; if (!OpMatches(o)) return false; }
    for (auto& s : t.svc) {
        SvcState st = QuerySvc(s.name);
        if (!st.exists) continue;
        any = true; if (st.start != s.start) return false;
    }
    if (!t.pow.empty()) {
        GUID sch = ActiveScheme();
        for (auto& p : t.pow) { DWORD v; any = true; if (!PowRead(sch, p, v) || v != p.value) return false; }
    }
    return any;
}

void RefreshTweakStates() {
    for (auto& t : Tweaks()) {
        t.available = TweakIsAvailable(t);
        t.applied = t.available && TweakIsApplied(t);
    }
}

bool ApplyTweak(Tweak& t) {
    BackupLoad();
    bool ok = true;
    for (auto& o : AllRegOps(t)) {
        BackupReg(t.id, o);
        if (!OpWrite(o)) { ok = false; Log(L"   ✗ нет доступа: " + std::wstring(RootStr(o.root)) + L"\\" + o.path + L"\\" + o.name); }
    }
    for (auto& s : t.svc) {
        SvcState st = QuerySvc(s.name);
        if (!st.exists) continue;
        bool has = false;
        for (auto& r : BackupRecs()) if (r.kind == L"S" && !r.f.empty() && IEq(r.f[0], s.name)) has = true;
        if (!has) BackupPut(L"S", t.id, { s.name, std::to_wstring(st.start), st.delayed ? L"1" : L"0" });
        if (!SetSvc(s.name, s.start, false)) { ok = false; Log(L"   ✗ не удалось изменить службу " + s.name); }
    }
    if (!t.pow.empty()) {
        GUID sch = ActiveScheme();
        for (auto& p : t.pow) {
            DWORD old = 0;
            if (PowRead(sch, p, old) && !BackupHas(L"V", t.id + L":" + GuidStr(p.setting)))
                BackupPut(L"V", t.id + L":" + GuidStr(p.setting), { GuidStr(sch), GuidStr(p.sub), GuidStr(p.setting), std::to_wstring(old) });
            if (!PowWrite(sch, p.sub, p.setting, p.value)) { ok = false; Log(L"   ✗ параметр питания не записан"); }
        }
    }
    if (t.apply) t.apply();
    if (t.refresh) t.refresh();
    if (!BackupHas(L"T", t.id)) BackupPut(L"T", t.id, {});
    BackupSave();
    return ok;
}

bool RevertTweak(Tweak& t) {
    BackupLoad();
    auto& recs = BackupRecs();
    std::set<size_t> restoredReg, restoredSvc, restoredPow;
    auto ops = AllRegOps(t);

    // 1) восстанавливаем то, что сохранили при применении
    for (size_t i = recs.size(); i-- > 0;) {
        auto& r = recs[i];
        if (r.kind == L"R" && r.tweak == t.id && r.f.size() >= 6) {
            RestoreRegRec(r);
            for (size_t k = 0; k < ops.size(); k++) if (SameRegKey(r, ops[k])) restoredReg.insert(k);
            recs.erase(recs.begin() + i);
        } else if (r.kind == L"S" && r.tweak == t.id && r.f.size() >= 3) {
            SetSvc(r.f[0], (DWORD)_wtoi(r.f[1].c_str()), r.f[2] == L"1");
            for (size_t k = 0; k < t.svc.size(); k++) if (IEq(t.svc[k].name, r.f[0])) restoredSvc.insert(k);
            recs.erase(recs.begin() + i);
        } else if (r.kind == L"V" && r.tweak.rfind(t.id + L":", 0) == 0 && r.f.size() >= 4) {
            GUID sch, sub, set;
            if (StrGuid(r.f[0], sch) && StrGuid(r.f[1], sub) && StrGuid(r.f[2], set)) {
                PowWrite(sch, sub, set, (DWORD)_wtoi(r.f[3].c_str()));
                for (size_t k = 0; k < t.pow.size(); k++) if (IsEqualGUID(t.pow[k].setting, set)) restoredPow.insert(k);
            }
            recs.erase(recs.begin() + i);
        }
    }
    // 2) чего нет в бэкапе — возвращаем к значениям Windows по умолчанию
    //    (если тот же параметр раньше сохранил другой твик — берём исходное значение у него, а его запись не трогаем)
    for (size_t k = 0; k < ops.size(); k++) {
        if (restoredReg.count(k)) continue;
        const BackupRec* other = nullptr;
        for (auto& r : recs) if (r.f.size() >= 6 && SameRegKey(r, ops[k])) { other = &r; break; }
        if (other) RestoreRegRec(*other); else OpWriteDefault(ops[k]);
    }
    for (size_t k = 0; k < t.svc.size(); k++) {
        if (restoredSvc.count(k) || !QuerySvc(t.svc[k].name).exists) continue;
        const BackupRec* other = nullptr;
        for (auto& r : recs) if (r.kind == L"S" && r.f.size() >= 3 && IEq(r.f[0], t.svc[k].name)) { other = &r; break; }
        if (other) SetSvc(t.svc[k].name, (DWORD)_wtoi(other->f[1].c_str()), other->f[2] == L"1");
        else SetSvc(t.svc[k].name, t.svc[k].defStart, t.svc[k].defDelayed);
    }
    if (!t.pow.empty()) {
        GUID sch = ActiveScheme();
        for (size_t k = 0; k < t.pow.size(); k++) if (!restoredPow.count(k)) PowWrite(sch, t.pow[k].sub, t.pow[k].setting, t.pow[k].def);
    }
    if (t.revert) t.revert();
    if (t.refresh) t.refresh();
    BackupErase(L"T", t.id);
    BackupSave();
    return true;
}

int RevertAllTweaks() {
    int n = 0;
    auto& tw = Tweaks();
    for (size_t i = tw.size(); i-- > 0;) {
        if (!BackupHas(L"T", tw[i].id)) continue;
        if (tw[i].manualRevert) { Log(L"• " + tw[i].title + L" — переустановите из Microsoft Store при необходимости"); BackupErase(L"T", tw[i].id); BackupSave(); continue; }
        Log(L"↺ " + tw[i].title); RevertTweak(tw[i]); n++;
    }
    // игровые бусты и любые другие изменения, для которых в этом сеансе нет объекта твика
    auto& recs = BackupRecs();
    std::vector<std::wstring> orphans;
    for (auto& r : recs) if (r.kind == L"T") orphans.push_back(r.tweak);
    for (auto& id : orphans) {
        for (size_t i = recs.size(); i-- > 0;)
            if (recs[i].kind == L"R" && recs[i].tweak == id && recs[i].f.size() >= 6) { RestoreRegRec(recs[i]); recs.erase(recs.begin() + i); }
        BackupErase(L"T", id);
        Log(L"↺ " + id); n++;
    }
    BackupSave();
    return n;
}

bool CreateRestorePoint() {
    RegWriteDword(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\SystemRestore", L"SystemRestorePointCreationFrequency", 0);
    std::wstring drive = ExpandEnv(L"%SystemDrive%") + L"\\";
    std::wstring cmd = L"powershell.exe -NoProfile -ExecutionPolicy Bypass -Command \"try { Enable-ComputerRestore -Drive '" + drive +
        L"' -ErrorAction Stop; Checkpoint-Computer -Description 'FullOptimizer' -RestorePointType MODIFY_SETTINGS -ErrorAction Stop; exit 0 } catch { Write-Output $_.Exception.Message; exit 1 }\"";
    std::wstring out;
    DWORD code = RunHidden(cmd, &out, 300000);
    if (code == 0) { Log(L"✔ Точка восстановления создана"); return true; }
    while (!out.empty() && (out.back() == L'\n' || out.back() == L'\r')) out.pop_back();
    Log(L"✗ Точка восстановления не создана: " + out);
    return false;
}
