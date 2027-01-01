#pragma once
#include "app.h"
#include <fstream>
#include <sstream>

// ------------------------------------------------------------ INI с сохранением кодировки и порядка строк
struct Ini {
    std::vector<std::wstring> lines;
    bool utf16 = false, bom8 = false;

    bool Load(const std::wstring& path) {
        std::ifstream f(path, std::ios::binary);
        if (!f) return false;
        std::stringstream ss; ss << f.rdbuf(); std::string b = ss.str();
        std::wstring text;
        if (b.size() >= 2 && (BYTE)b[0] == 0xFF && (BYTE)b[1] == 0xFE) { utf16 = true; text.assign((const wchar_t*)(b.data() + 2), (b.size() - 2) / 2); }
        else if (b.size() >= 3 && (BYTE)b[0] == 0xEF && (BYTE)b[1] == 0xBB && (BYTE)b[2] == 0xBF) { bom8 = true; text = FromUtf8(b.substr(3)); }
        else text = FromUtf8(b);
        lines.clear();
        size_t p = 0;
        while (p <= text.size()) {
            size_t e = text.find(L'\n', p); if (e == std::wstring::npos) e = text.size();
            std::wstring l = text.substr(p, e - p);
            if (!l.empty() && l.back() == L'\r') l.pop_back();
            lines.push_back(l);
            p = e + 1;
        }
        while (!lines.empty() && lines.back().empty()) lines.pop_back();
        return true;
    }
    bool Save(const std::wstring& path) {
        std::wstring t;
        for (auto& l : lines) t += l + L"\r\n";
        std::string out;
        if (utf16) { out = "\xFF\xFE"; out.append((const char*)t.data(), t.size() * 2); }
        else { if (bom8) out = "\xEF\xBB\xBF"; out += ToUtf8(t); }
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f.write(out.data(), out.size());
        return f.good();
    }
    static bool IsHeader(const std::wstring& l) { return !l.empty() && l[0] == L'['; }
    static bool KeyIs(const std::wstring& l, const std::wstring& key) {
        return l.size() > key.size() && l[key.size()] == L'=' && !_wcsnicmp(l.c_str(), key.c_str(), key.size());
    }
    int Section(const std::wstring& sec) const {
        for (size_t i = 0; i < lines.size(); i++) if (IEq(lines[i], L"[" + sec + L"]")) return (int)i;
        return -1;
    }
    std::wstring Get(const std::wstring& sec, const std::wstring& key) const {
        int s = Section(sec); if (s < 0) return L"";
        for (size_t i = s + 1; i < lines.size() && !IsHeader(lines[i]); i++)
            if (KeyIs(lines[i], key)) return lines[i].substr(key.size() + 1);
        return L"";
    }
    void Set(const std::wstring& sec, const std::wstring& key, const std::wstring& val) {
        int s = Section(sec);
        if (s < 0) { lines.push_back(L"[" + sec + L"]"); lines.push_back(key + L"=" + val); return; }
        size_t i = s + 1, lastNonEmpty = s;
        for (; i < lines.size() && !IsHeader(lines[i]); i++) {
            if (KeyIs(lines[i], key)) { lines[i] = key + L"=" + val; return; }
            if (!lines[i].empty()) lastNonEmpty = i;
        }
        lines.insert(lines.begin() + lastNonEmpty + 1, key + L"=" + val);
    }
    void Remove(const std::wstring& sec, const std::wstring& key) {
        int s = Section(sec); if (s < 0) return;
        for (size_t i = s + 1; i < lines.size() && !IsHeader(lines[i]); i++)
            if (KeyIs(lines[i], key)) { lines.erase(lines.begin() + i); return; }
    }
};
