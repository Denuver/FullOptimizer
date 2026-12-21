// Параметры запуска игр Steam: значение LaunchOptions в Steam\userdata\<аккаунт>\config\localconfig.vdf
// (UserLocalConfigStore → Software → Valve → Steam → apps → <appid>). Steam перезаписывает этот файл при выходе,
// поэтому менять его можно только при закрытом Steam — программа закрывает и снова запускает Steam сама.
#include "app.h"
#include <shellapi.h>
#include <fstream>
#include <map>
#include <cstring>

namespace {
std::wstring Wide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0); MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}
bool ReadFileBytes(const std::wstring& p, std::string& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return true;
}

// ---- разбор текстового VDF с позициями: чтобы менять одно значение, не трогая остальной файл
struct VNode { std::string key, val; bool block = false; size_t keyStart = 0, valStart = 0, valEnd = 0; std::vector<VNode> kids; };
void SkipWs(const std::string& s, size_t& i) {
    while (i < s.size()) {
        char c = s[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') i++;
        else if (c == '/' && i + 1 < s.size() && s[i + 1] == '/') { while (i < s.size() && s[i] != '\n') i++; }
        else break;
    }
}
void SkipCond(const std::string& s, size_t& i) {   // условия вида [$WIN32] после ключа или значения
    SkipWs(s, i);
    if (i < s.size() && s[i] == '[') { while (i < s.size() && s[i] != ']') i++; if (i < s.size()) i++; SkipWs(s, i); }
}
bool ReadStr(const std::string& s, size_t& i, std::string& out) {
    if (i >= s.size() || s[i] != '"') return false;
    i++; out.clear();
    while (i < s.size()) {
        char c = s[i++];
        if (c == '\\' && i < s.size()) { char e = s[i++]; out += e == 'n' ? '\n' : e == 't' ? '\t' : e; }
        else if (c == '"') return true;
        else out += c;
    }
    return false;
}
bool Parse(const std::string& s, size_t& i, std::vector<VNode>& out, int depth) {
    if (depth > 64) return false;
    for (;;) {
        SkipWs(s, i);
        if (i >= s.size() || s[i] == '}') return true;
        VNode n; n.keyStart = i;
        if (!ReadStr(s, i, n.key)) return false;
        SkipCond(s, i);
        if (i >= s.size()) return false;
        if (s[i] == '{') {
            n.block = true; n.valStart = i; i++;
            if (!Parse(s, i, n.kids, depth + 1) || i >= s.size() || s[i] != '}') return false;
            i++; n.valEnd = i;
        } else {
            n.valStart = i;
            if (!ReadStr(s, i, n.val)) return false;
            n.valEnd = i;
            size_t j = i; SkipWs(s, j);
            if (j < s.size() && s[j] == '[') { i = j; SkipCond(s, i); }
        }
        out.push_back(std::move(n));
    }
}
bool ParseAll(const std::string& s, std::vector<VNode>& root) {
    size_t i = s.size() >= 3 && (unsigned char)s[0] == 0xEF && (unsigned char)s[1] == 0xBB && (unsigned char)s[2] == 0xBF ? 3 : 0;
    if (!Parse(s, i, root, 0)) return false;
    SkipWs(s, i);
    return i >= s.size();
}
const VNode* Child(const std::vector<VNode>& v, const char* key) {
    for (auto& n : v) if (_stricmp(n.key.c_str(), key) == 0) return &n;
    return nullptr;
}
const VNode* AppsNode(const std::vector<VNode>& root) {
    const VNode* n = Child(root, "UserLocalConfigStore");
    for (const char* k : { "Software", "Valve", "Steam", "apps" }) { if (!n || !n->block) return nullptr; n = Child(n->kids, k); }
    return n && n->block ? n : nullptr;
}
std::string Quote(const std::string& v) {
    std::string r = "\"";
    for (char c : v) { if (c == '\\' || c == '"') r += '\\'; r += c; }
    return r + "\"";
}
std::string IndentOf(const std::string& s, size_t pos) {
    size_t ls = s.rfind('\n', pos);
    ls = ls == std::string::npos ? 0 : ls + 1;
    std::string ind;
    for (size_t k = ls; k < pos && (s[k] == '\t' || s[k] == ' '); k++) ind += s[k];
    return ind;
}
}

// правка текста файла (отдельно — чтобы проверять на копии, не трогая Steam)
bool SteamLaunchEdit(std::string& s, const std::wstring& appid, const std::wstring& opts, std::wstring& err) {
    std::vector<VNode> root;
    if (!ParseAll(s, root)) { err = L"не удалось разобрать файл настроек Steam"; return false; }
    const VNode* apps = AppsNode(root);
    if (!apps) { err = L"в настройках Steam нет списка игр — запустите игру один раз"; return false; }
    std::string id = ToUtf8(appid), v = ToUtf8(opts);
    const VNode* app = Child(apps->kids, id.c_str());
    if (app && app->block) {
        const VNode* lo = Child(app->kids, "LaunchOptions");
        if (lo && !lo->block) { s.replace(lo->valStart, lo->valEnd - lo->valStart, Quote(v)); return true; }
        std::string ind = IndentOf(s, app->keyStart) + "\t";
        s.insert(app->valStart + 1, "\n" + ind + "\"LaunchOptions\"\t\t" + Quote(v));
        return true;
    }
    std::string ind = IndentOf(s, apps->keyStart) + "\t";
    s.insert(apps->valStart + 1, "\n" + ind + Quote(id) + "\n" + ind + "{\n" + ind + "\t\"LaunchOptions\"\t\t" + Quote(v) + "\n" + ind + "}");
    return true;
}

// чтение всех параметров запуска из текста файла
std::map<std::wstring, std::wstring> SteamLaunchParse(const std::string& s) {
    std::map<std::wstring, std::wstring> r;
    std::vector<VNode> root;
    if (!ParseAll(s, root)) return r;
    if (const VNode* apps = AppsNode(root))
        for (auto& a : apps->kids)
            if (a.block) if (const VNode* lo = Child(a.kids, "LaunchOptions")) if (!lo->block) r[Wide(a.key)] = Wide(lo->val);
    return r;
}

// файл настроек аккаунта, который последним входил в Steam
std::wstring SteamLocalConfig() {
    std::wstring sp = SteamPath();
    if (sp.empty()) return L"";
    std::string lu;
    if (ReadFileBytes(sp + L"\\config\\loginusers.vdf", lu)) {
        std::vector<VNode> root;
        if (ParseAll(lu, root))
            if (const VNode* users = Child(root, "users"))
                for (auto& u : users->kids) {
                    const VNode* mr = Child(u.kids, "MostRecent");
                    if (!mr || mr->val != "1") continue;
                    unsigned long long id64 = _strtoui64(u.key.c_str(), nullptr, 10);
                    if (id64 <= 76561197960265728ull) continue;
                    std::wstring f = sp + L"\\userdata\\" + std::to_wstring(id64 - 76561197960265728ull) + L"\\config\\localconfig.vdf";
                    if (GetFileAttributesW(f.c_str()) != INVALID_FILE_ATTRIBUTES) return f;
                }
    }
    // запасной путь: самый свежий файл настроек среди аккаунтов
    std::wstring best; FILETIME bt{};
    WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW((sp + L"\\userdata\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == L'.') continue;
            std::wstring f = sp + L"\\userdata\\" + fd.cFileName + L"\\config\\localconfig.vdf";
            WIN32_FILE_ATTRIBUTE_DATA a;
            if (GetFileAttributesExW(f.c_str(), GetFileExInfoStandard, &a) && a.nFileSizeLow > 0 && CompareFileTime(&a.ftLastWriteTime, &bt) > 0) { bt = a.ftLastWriteTime; best = f; }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    return best;
}

std::map<std::wstring, std::wstring> SteamLaunchAll() {
    std::string s;
    std::wstring f = SteamLocalConfig();
    if (f.empty() || !ReadFileBytes(f, s)) return {};
    return SteamLaunchParse(s);
}

bool SteamLaunchSet(const std::wstring& appid, const std::wstring& opts, std::wstring& err) {
    std::wstring f = SteamLocalConfig();
    std::string s;
    if (f.empty() || !ReadFileBytes(f, s) || s.empty()) { err = L"не нашёл настройки Steam — войдите в Steam хотя бы раз"; return false; }
    if (!SteamLaunchEdit(s, appid, opts, err)) return false;
    CopyFileW(f.c_str(), (f + L".fullopt.bak").c_str(), TRUE);   // копия исходного файла — только самая первая
    std::wstring tmp = f + L".tmp";
    {
        std::ofstream o(tmp, std::ios::binary);
        if (!o) { err = L"нет доступа к файлу настроек Steam"; return false; }
        o.write(s.data(), s.size()); o.close();
        // обрезанный файл (например, кончилось место) не должен заменить настоящие настройки Steam
        if (o.fail()) { DeleteFileW(tmp.c_str()); err = L"не удалось записать файл — проверьте свободное место на диске"; return false; }
    }
    if (!MoveFileExW(tmp.c_str(), f.c_str(), MOVEFILE_REPLACE_EXISTING)) { DeleteFileW(tmp.c_str()); err = Fmt(L"не удалось записать файл (ошибка %lu)", GetLastError()); return false; }
    return true;
}

bool SteamRunning() { return ProcessRunning(L"steam.exe"); }
bool SteamShutdown(int timeoutMs) {
    std::wstring sp = SteamPath();
    if (sp.empty()) return false;
    RunHidden(L"\"" + sp + L"\\steam.exe\" -shutdown", nullptr, 15000);
    for (int t = 0; t < timeoutMs; t += 250) { if (!SteamRunning()) return true; Sleep(250); }
    return !SteamRunning();
}
// Steam — обычным пользователем, а не от имени администратора (иначе и игры запустятся от админа):
// Проводник открывает файл в своём, не повышенном процессе
void SteamStartAsUser() {
    std::wstring sp = SteamPath();
    if (!sp.empty()) ShellExecuteW(nullptr, L"open", L"explorer.exe", (L"\"" + sp + L"\\steam.exe\"").c_str(), nullptr, SW_SHOWNORMAL);
}
