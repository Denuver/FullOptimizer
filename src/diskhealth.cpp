// Здоровье дисков: модель, тип, состояние по оценке Windows, температура, износ SSD, часы работы, ошибки.
// Источник — WMI ROOT\Microsoft\Windows\Storage (MSFT_PhysicalDisk и MSFT_StorageReliabilityCounter), как Get-PhysicalDisk.
// Счётчики надёжности Windows отдаёт только администратору; FullOptimizer запускается с правами администратора.
#include "app.h"
#include <wbemidl.h>
#include <map>
#include <algorithm>
#pragma comment(lib, "wbemuuid.lib")
#pragma comment(lib, "oleaut32.lib")

namespace {
int64_t VarInt(const VARIANT& v) {
    switch (v.vt) {
    case VT_I1: return v.cVal;   case VT_UI1: return v.bVal;
    case VT_I2: return v.iVal;   case VT_UI2: return v.uiVal;
    case VT_I4: return v.lVal;   case VT_UI4: return v.ulVal;
    case VT_I8: return v.llVal;  case VT_UI8: return (int64_t)v.ullVal;
    case VT_INT: return v.intVal; case VT_UINT: return v.uintVal;
    case VT_BOOL: return v.boolVal ? 1 : 0;
    case VT_BSTR: return v.bstrVal && *v.bstrVal ? _wcstoi64(v.bstrVal, nullptr, 10) : -1;   // uint64 в WMI приходит строкой
    default: return -1;
    }
}
int64_t GetInt(IWbemClassObject* o, const wchar_t* name) {
    VARIANT v; VariantInit(&v);
    int64_t r = -1;
    if (SUCCEEDED(o->Get(name, 0, &v, nullptr, nullptr))) r = VarInt(v);
    VariantClear(&v);
    return r;
}
std::wstring GetStr(IWbemClassObject* o, const wchar_t* name) {
    VARIANT v; VariantInit(&v);
    std::wstring r;
    if (SUCCEEDED(o->Get(name, 0, &v, nullptr, nullptr)) && v.vt == VT_BSTR && v.bstrVal) r = v.bstrVal;
    VariantClear(&v);
    return r;
}
template <class F> void Query(IWbemServices* svc, const wchar_t* wql, F fn) {
    BSTR lang = SysAllocString(L"WQL"), q = SysAllocString(wql);
    IEnumWbemClassObject* en = nullptr;
    if (SUCCEEDED(svc->ExecQuery(lang, q, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr, &en)) && en) {
        CoSetProxyBlanket(en, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr, RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE);
        IWbemClassObject* o = nullptr; ULONG n = 0;
        while (en->Next(10000, 1, &o, &n) == S_OK && n) { fn(o); o->Release(); }
        en->Release();
    }
    SysFreeString(lang); SysFreeString(q);
}
}

std::wstring DiskKindName(const DiskHealth& d) {
    std::wstring media = d.media == 4 ? L"SSD" : d.media == 3 ? L"HDD" : d.media == 5 ? L"SCM" : L"";
    std::wstring bus = d.bus == 17 ? L"NVMe" : d.bus == 11 ? L"SATA" : d.bus == 7 ? L"USB" : d.bus == 8 ? L"RAID" : d.bus == 10 ? L"SAS" : d.bus == 12 ? L"SD-карта" : L"";
    if (d.bus == 17) return L"NVMe SSD";
    if (bus.empty()) return media.empty() ? L"диск" : media;
    return media.empty() ? bus : bus + L" " + media;
}

std::vector<DiskHealth> ReadDiskHealth() {
    std::vector<DiskHealth> out;
    HRESULT hrInit = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IWbemLocator* loc = nullptr;
    IWbemServices* svc = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER, IID_IWbemLocator, (void**)&loc)) && loc) {
        BSTR ns = SysAllocString(L"ROOT\\Microsoft\\Windows\\Storage");
        if (SUCCEEDED(loc->ConnectServer(ns, nullptr, nullptr, nullptr, 0, nullptr, nullptr, &svc)) && svc) {
            CoSetProxyBlanket(svc, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr, RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE);
            std::vector<std::wstring> paths;   // полный путь WMI каждого диска — для связанного запроса
            Query(svc, L"SELECT * FROM MSFT_PhysicalDisk", [&](IWbemClassObject* o) {
                DiskHealth d;
                d.id = GetStr(o, L"DeviceId");
                d.name = GetStr(o, L"FriendlyName");
                d.media = (int)GetInt(o, L"MediaType");
                d.bus = (int)GetInt(o, L"BusType");
                d.health = (int)GetInt(o, L"HealthStatus");
                int64_t sz = GetInt(o, L"Size");
                d.size = sz > 0 ? (uint64_t)sz : 0;
                out.push_back(d);
                paths.push_back(GetStr(o, L"__PATH"));
            });
            // Счётчики надёжности Windows не перечисляет напрямую (SELECT по классу возвращает пусто) —
            // только как связанный объект конкретного диска, как Get-PhysicalDisk | Get-StorageReliabilityCounter
            for (size_t i = 0; i < out.size(); i++) {
                if (paths[i].empty()) continue;
                std::wstring q = L"ASSOCIATORS OF {" + paths[i] + L"} WHERE ResultClass = MSFT_StorageReliabilityCounter";
                Query(svc, q.c_str(), [&](IWbemClassObject* o) {
                    DiskHealth& d = out[i];
                    d.reliability = true;
                    int64_t t = GetInt(o, L"Temperature"), tm = GetInt(o, L"TemperatureMax"), w = GetInt(o, L"Wear");
                    d.temp = t > 0 && t < 150 ? (int)t : -1;          // 0 — датчик не отдаёт температуру
                    d.tempMax = tm > 0 && tm < 150 ? (int)tm : -1;
                    d.wear = w >= 0 && w <= 100 ? (int)w : -1;
                    d.hours = GetInt(o, L"PowerOnHours");
                    d.readErr = GetInt(o, L"ReadErrorsTotal");
                    d.writeErr = GetInt(o, L"WriteErrorsTotal");
                });
            }
            svc->Release();
        }
        SysFreeString(ns);
        loc->Release();
    }
    if (SUCCEEDED(hrInit)) CoUninitialize();
    std::sort(out.begin(), out.end(), [](const DiskHealth& a, const DiskHealth& b) { return _wtoi(a.id.c_str()) < _wtoi(b.id.c_str()); });
    return out;
}
