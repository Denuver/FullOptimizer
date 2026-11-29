#include "ui.h"
#include <unordered_map>
#include <map>
#include <cmath>
#include <algorithm>

namespace ui {

ID2D1Factory* factory = nullptr;
IDWriteFactory* dwrite = nullptr;
ID2D1RenderTarget* rt = nullptr;
Input in;
bool animating = false, wantHand = false, blockInput = false;
float dt = 0.016f;

static ID2D1SolidColorBrush* g_brush = nullptr;
static ID2D1LinearGradientBrush* g_accent = nullptr;
static ID2D1StrokeStyle* g_roundCap = nullptr;
static std::map<std::pair<uint32_t, uint32_t>, ID2D1LinearGradientBrush*> g_grads;
static std::map<uint32_t, ID2D1RadialGradientBrush*> g_glows;
static std::wstring g_fontText = L"Segoe UI", g_fontIcon = L"Segoe MDL2 Assets", g_fontMono = L"Consolas";
static std::unordered_map<uint64_t, IDWriteTextFormat*> g_formats;
static std::unordered_map<uint64_t, float> g_anim;
static std::vector<R> g_clips;
static float g_scrollOff = 0;
static LARGE_INTEGER g_last{}, g_freq{};
static ID2D1Layer* g_layer = nullptr;
static bool g_themeDirty = false;

static bool g_animSeen = false;

// ------------------------------------------------------------ темы
uint32_t BG = 0x0E1016, SIDE = 0x11141C, CARD = 0x161A24, CARD2 = 0x1B2030, BORDER = 0x242938, TRACK = 0x262B38,
         TEXT = 0xEEF0F6, MUTED = 0x8A90A2, DIM = 0x5A6074,
         ACC1 = 0x7C5CFF, ACC2 = 0x00C8FF, HERO1 = 0x2E2378, HERO2 = 0x0B4C6A,
         GREEN = 0x3DDC97, YELLOW = 0xFFB547, RED = 0xFF5C7A, BLUE = 0x7FD8FF;
bool animOn = true, glowOn = true;

static const Theme THEMES[] = {
    //  название         описание                         bg        side      card      card2     border    track     acc1      acc2      hero1     hero2
    { L"Неон",          L"Фиолетовый и бирюзовый",       0x0E1016, 0x11141C, 0x161A24, 0x1B2030, 0x242938, 0x262B38, 0x7C5CFF, 0x00C8FF, 0x2E2378, 0x0B4C6A },
    { L"Океан",         L"Глубокий синий",               0x0B1016, 0x0E141C, 0x131B25, 0x18222E, 0x22303E, 0x22303E, 0x0EA5E9, 0x22D3EE, 0x0C3B5E, 0x0B5A66 },
    { L"Изумруд",       L"Спокойный зелёный",            0x0C110F, 0x0F1512, 0x141C18, 0x1A241F, 0x24312A, 0x24312A, 0x10B981, 0x84CC16, 0x0F4D3A, 0x3A5410 },
    { L"Закат",         L"Тёплый коралловый",            0x120E10, 0x161114, 0x1D171A, 0x251D21, 0x33282D, 0x33282D, 0xFF5C7A, 0xFFB547, 0x5A1F33, 0x6B3A12 },
    { L"Красный геймер", L"Агрессивный красный",          0x100D0D, 0x151010, 0x1C1515, 0x241B1B, 0x332626, 0x332626, 0xFF3B3B, 0xFF8A00, 0x5A1414, 0x5A3008 },
    { L"Киберпанк",     L"Розовый неон и жёлтый",        0x0F0D14, 0x13101A, 0x1A1523, 0x211B2C, 0x30263D, 0x30263D, 0xFF2E97, 0xFFE600, 0x5A1046, 0x5A4E0A },
    { L"Лаванда",       L"Мягкий сиреневый и розовый",   0x100E15, 0x14111B, 0x1A1623, 0x211C2C, 0x2E273D, 0x2E273D, 0xA78BFA, 0xF472B6, 0x3B2A6B, 0x5C2346 },
    { L"AMOLED",        L"Чистый чёрный для OLED-экранов", 0x000000, 0x050506, 0x0C0C0F, 0x141418, 0x1E1E24, 0x1E1E24, 0x8B5CF6, 0x6366F1, 0x1E1A3A, 0x141440 },
};
int ThemeCount() { return (int)(sizeof THEMES / sizeof THEMES[0]); }
const Theme& ThemeAt(int i) { return THEMES[(i >= 0 && i < ThemeCount()) ? i : 0]; }
void ApplyTheme(int i) {
    const Theme& t = ThemeAt(i);
    BG = t.bg; SIDE = t.side; CARD = t.card; CARD2 = t.card2; BORDER = t.border; TRACK = t.track;
    ACC1 = t.acc1; ACC2 = t.acc2; HERO1 = t.hero1; HERO2 = t.hero2;
    g_themeDirty = true;
}

D2D1_COLOR_F Mix(D2D1_COLOR_F a, D2D1_COLOR_F b, float t) {
    return D2D1::ColorF(a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t);
}
static uint32_t Pack(D2D1_COLOR_F c) {
    return ((uint32_t)(c.r * 255) << 16) | ((uint32_t)(c.g * 255) << 8) | (uint32_t)(c.b * 255);
}

static bool FontExists(const wchar_t* name) {
    IDWriteFontCollection* col = nullptr;
    if (FAILED(dwrite->GetSystemFontCollection(&col))) return false;
    UINT32 idx; BOOL ex = FALSE; col->FindFamilyName(name, &idx, &ex); col->Release();
    return ex != FALSE;
}

bool Init() {
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &factory))) return false;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)&dwrite))) return false;
    if (FontExists(L"Segoe UI Variable Text")) g_fontText = L"Segoe UI Variable Text";
    if (FontExists(L"Segoe Fluent Icons")) g_fontIcon = L"Segoe Fluent Icons";
    if (FontExists(L"Cascadia Mono")) g_fontMono = L"Cascadia Mono";
    D2D1_STROKE_STYLE_PROPERTIES sp = D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND);
    factory->CreateStrokeStyle(sp, nullptr, 0, &g_roundCap);
    QueryPerformanceFrequency(&g_freq); QueryPerformanceCounter(&g_last);
    return true;
}

static ID2D1LinearGradientBrush* MakeGrad(D2D1_COLOR_F a, D2D1_COLOR_F b) {
    D2D1_GRADIENT_STOP st[2] = { { 0.f, a }, { 1.f, b } };
    ID2D1GradientStopCollection* col = nullptr;
    rt->CreateGradientStopCollection(st, 2, &col);
    ID2D1LinearGradientBrush* br = nullptr;
    rt->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties({ 0, 0 }, { 1, 1 }), col, &br);
    col->Release();
    return br;
}

void CreateResources() {
    rt->CreateSolidColorBrush(C(0xFFFFFF), &g_brush);
    g_accent = MakeGrad(C(ACC1), C(ACC2));
    rt->CreateLayer(&g_layer);
    rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    g_themeDirty = false;
}
void ReleaseResources() {
    if (g_brush) g_brush->Release(), g_brush = nullptr;
    if (g_accent) g_accent->Release(), g_accent = nullptr;
    if (g_layer) g_layer->Release(), g_layer = nullptr;
    for (auto& kv : g_grads) kv.second->Release();
    g_grads.clear();
    for (auto& kv : g_glows) kv.second->Release();
    g_glows.clear();
}

void BeginFrame() {
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    dt = (float)(now.QuadPart - g_last.QuadPart) / (float)g_freq.QuadPart;
    g_last = now;
    if (dt > 0.05f) dt = 0.05f;
    if (dt < 0.001f) dt = 0.001f;
    animating = false; wantHand = false; g_clips.clear(); g_scrollOff = 0;
    if (g_themeDirty && rt) {   // тема сменилась — пересоздаём фирменный градиент
        if (g_accent) g_accent->Release();
        g_accent = MakeGrad(C(ACC1), C(ACC2));
        g_themeDirty = false;
    }
}

void BeginFade(float opacity) {
    if (!g_layer) return;
    rt->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                        D2D1::IdentityMatrix(), opacity), g_layer);
}
void EndFade() { if (g_layer) rt->PopLayer(); }
void EndFrame() {
    in.pressed = false; in.wheel = 0;
    if (in.released) { in.released = false; }
    g_animSeen = true;
}

uint64_t Id(const wchar_t* s, int i) {
    uint64_t h = 1469598103934665603ull;
    for (; *s; s++) { h ^= (uint64_t)*s; h *= 1099511628211ull; }
    return h ^ ((uint64_t)(uint32_t)i * 0x9E3779B97F4A7C15ull);
}
float Anim(uint64_t id, float target, float speed) {
    auto it = g_anim.find(id);
    if (it == g_anim.end()) { g_anim[id] = target; return target; }
    float& v = it->second;
    if (!animOn) { v = target; return v; }   // анимации выключены в настройках
    float k = 1.f - std::exp(-speed * dt);
    v += (target - v) * k;
    if (std::fabs(target - v) < 0.002f) v = target; else animating = true;
    return v;
}

float AnimFrom(uint64_t id, float from, float target, float speed) {
    if (g_anim.find(id) == g_anim.end()) { g_anim[id] = from; animating = true; }
    return Anim(id, target, speed);
}

void Glow(float cx, float cy, float r, uint32_t rgb, float alpha) {
    if (!glowOn) return;
    ID2D1RadialGradientBrush* br = nullptr;
    auto it = g_glows.find(rgb);
    if (it == g_glows.end()) {
        D2D1_GRADIENT_STOP st[2] = { { 0.f, C(rgb, 1.f) }, { 1.f, C(rgb, 0.f) } };
        ID2D1GradientStopCollection* col = nullptr;
        rt->CreateGradientStopCollection(st, 2, &col);
        rt->CreateRadialGradientBrush(D2D1::RadialGradientBrushProperties({ 0, 0 }, { 0, 0 }, 1, 1), col, &br);
        col->Release();
        g_glows[rgb] = br;
    } else br = it->second;
    br->SetCenter({ cx, cy }); br->SetRadiusX(r); br->SetRadiusY(r); br->SetOpacity(alpha);
    rt->FillEllipse(D2D1::Ellipse({ cx, cy }, r, r), br);
}

// ------------------------------------------------------------ примитивы
void Fill(R r, D2D1_COLOR_F c, float rad) {
    g_brush->SetColor(c);
    if (rad > 0) rt->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), g_brush); else rt->FillRectangle(r, g_brush);
}
void Stroke(R r, D2D1_COLOR_F c, float rad, float w) {
    g_brush->SetColor(c);
    R q = D2D1::RectF(r.left + w / 2, r.top + w / 2, r.right - w / 2, r.bottom - w / 2);
    if (rad > 0) rt->DrawRoundedRectangle(D2D1::RoundedRect(q, rad, rad), g_brush, w); else rt->DrawRectangle(q, g_brush, w);
}
static void GradFill(ID2D1LinearGradientBrush* br, R r, float rad, float opacity) {
    br->SetStartPoint({ r.left, r.top }); br->SetEndPoint({ r.right, r.bottom }); br->SetOpacity(opacity);
    if (rad > 0) rt->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), br); else rt->FillRectangle(r, br);
}
void FillGrad(R r, float rad, D2D1_COLOR_F a, D2D1_COLOR_F b, float opacity) {
    auto key = std::make_pair(Pack(a), Pack(b));
    auto it = g_grads.find(key);
    ID2D1LinearGradientBrush* br = it != g_grads.end() ? it->second : (g_grads[key] = MakeGrad(a, b));
    GradFill(br, r, rad, opacity);
}
void FillAccent(R r, float rad, float opacity) { GradFill(g_accent, r, rad, opacity); }
void Circle(float cx, float cy, float rad, D2D1_COLOR_F c) {
    g_brush->SetColor(c); rt->FillEllipse(D2D1::Ellipse({ cx, cy }, rad, rad), g_brush);
}
void LineH(float x0, float x1, float y, D2D1_COLOR_F c) {
    g_brush->SetColor(c); rt->DrawLine({ x0, y }, { x1, y }, g_brush, 1.f);
}

// ------------------------------------------------------------ текст
static IDWriteTextFormat* Format(float size, int weight, int align, bool vcenter, bool wrap, Font f) {
    uint64_t key = ((uint64_t)(size * 10) << 32) | ((uint64_t)weight << 12) | (align << 8) | (vcenter << 6) | (wrap << 5) | f;
    auto it = g_formats.find(key);
    if (it != g_formats.end()) return it->second;
    const std::wstring& fam = f == F_ICON ? g_fontIcon : f == F_MONO ? g_fontMono : g_fontText;
    IDWriteTextFormat* fmt = nullptr;
    dwrite->CreateTextFormat(fam.c_str(), nullptr, (DWRITE_FONT_WEIGHT)weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"ru-ru", &fmt);
    fmt->SetTextAlignment(align == AL_CENTER ? DWRITE_TEXT_ALIGNMENT_CENTER : align == AL_RIGHT ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING);
    fmt->SetParagraphAlignment(vcenter ? DWRITE_PARAGRAPH_ALIGNMENT_CENTER : DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    fmt->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
    if (!wrap && f != F_ICON) {
        IDWriteInlineObject* sign = nullptr;   // знак «…» свой для каждого шрифта
        dwrite->CreateEllipsisTrimmingSign(fmt, &sign);
        DWRITE_TRIMMING tr{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
        fmt->SetTrimming(&tr, sign);
        if (sign) sign->Release();
    }
    g_formats[key] = fmt;
    return fmt;
}
void Text(const std::wstring& s, R r, float size, D2D1_COLOR_F c, int weight, int align, bool vcenter, bool wrap, Font f) {
    if (s.empty()) return;
    g_brush->SetColor(c);
    rt->DrawTextW(s.c_str(), (UINT32)s.size(), Format(size, weight, align, vcenter, wrap, f), r, g_brush,
                  D2D1_DRAW_TEXT_OPTIONS_NONE, DWRITE_MEASURING_MODE_NATURAL);
}
float TextH(const std::wstring& s, float width, float size, int weight, Font f) {
    IDWriteTextLayout* l = nullptr;
    dwrite->CreateTextLayout(s.c_str(), (UINT32)s.size(), Format(size, weight, AL_LEFT, false, true, f), width, 10000, &l);
    DWRITE_TEXT_METRICS m{}; l->GetMetrics(&m); l->Release();
    return m.height;
}
float TextW(const std::wstring& s, float size, int weight, Font f) {
    IDWriteTextLayout* l = nullptr;
    dwrite->CreateTextLayout(s.c_str(), (UINT32)s.size(), Format(size, weight, AL_LEFT, false, true, f), 10000, 1000, &l);
    DWRITE_TEXT_METRICS m{}; l->GetMetrics(&m); l->Release();
    return m.widthIncludingTrailingWhitespace;
}

// ------------------------------------------------------------ ввод
bool Hit(R r) {
    if (blockInput) return false;
    float x = in.mx, y = in.my;
    if (!g_clips.empty()) { R c = g_clips.back(); if (x < c.left || x >= c.right || y < c.top || y >= c.bottom) return false; }
    y += g_scrollOff;
    return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}
static uint64_t g_activeId = 0;
bool Clickable(uint64_t id, R r) {
    bool h = Hit(r);
    if (h) wantHand = true;
    if (h && in.pressed) g_activeId = id;
    bool clicked = false;
    if (in.released && g_activeId == id) { clicked = h; g_activeId = 0; }
    return clicked;
}
float HoverAnim(uint64_t id, R r) {
    float t = (Hit(r) ? 1.f : 0.f);
    if (g_activeId == id && in.down && Hit(r)) t = 1.6f;
    return Anim(id ^ 0xABCDEFull, t, 18.f);
}

// ------------------------------------------------------------ виджеты
float ButtonW(const std::wstring& label, const wchar_t* icon, float fs) {
    return TextW(label, fs, 600) + 36 + (icon ? fs + 10 : 0);
}
bool Button(uint64_t id, R r, const std::wstring& label, BtnKind k, bool enabled, const wchar_t* icon, float fs) {
    bool clicked = enabled ? Clickable(id, r) : false;
    float h = enabled ? HoverAnim(id, r) : 0.f;
    float op = enabled ? 1.f : 0.4f;
    float rad = 10;
    D2D1_COLOR_F fg = C(TEXT, op);
    switch (k) {
    case BTN_PRIMARY:
        FillAccent(r, rad, op);
        if (h > 0) Fill(r, C(0xFFFFFF, 0.08f * std::min(h, 1.f) - (h > 1 ? 0.12f : 0)), rad);
        fg = C(0xFFFFFF, op); break;
    case BTN_SECONDARY:
        Fill(r, Mix(C(CARD2), Mix(C(CARD2), C(0xFFFFFF), 0.08f), std::min(h, 1.f)), rad);
        Stroke(r, Mix(C(BORDER, op), C(0xFFFFFF, op), 0.05f), rad);
        fg = C(0xDCE0EA, op); break;
    case BTN_GHOST:
        Fill(r, C(0x232838, 0.9f * std::min(h, 1.f)), rad);
        fg = C(MUTED, op); fg = Mix(fg, C(TEXT, op), std::min(h, 1.f)); break;
    case BTN_DANGER:
        Fill(r, Mix(C(0x2A1820), C(0x3A1E28), std::min(h, 1.f)), rad);
        Stroke(r, C(0x4A2430, op), rad);
        fg = C(0xFF8DA0, op); break;
    }
    float tw = TextW(label, fs, 600) + (icon ? fs + 8 : 0);
    float x = (r.left + r.right - tw) / 2;
    if (icon) { Text(icon, D2D1::RectF(x, r.top, x + fs + 4, r.bottom), fs, fg, 400, AL_LEFT, true, false, F_ICON); x += fs + 8; }
    Text(label, D2D1::RectF(x, r.top, r.right, r.bottom), fs, fg, 600, AL_LEFT, true);
    return clicked;
}
void DrawToggle(uint64_t id, R r, bool on, bool enabled, float hover) {
    float t = Anim(id, on ? 1.f : 0.f, 16.f);
    float op = enabled ? 1.f : 0.35f;
    float h = r.bottom - r.top, rad = h / 2;
    Fill(r, C(TRACK, op), rad);
    if (t > 0.001f) FillAccent(r, rad, t * op);
    float kr = rad - 3 - (1 - hover) * 0.5f + hover * 0.5f;
    float kx = r.left + rad + t * ((r.right - r.left) - 2 * rad);
    if (hover > 0.01f) Circle(kx, r.top + rad, kr + 4, C(0xFFFFFF, 0.06f * hover));
    Circle(kx, r.top + rad, kr, Mix(C(0x8A90A2, op), C(0xFFFFFF, op), t));
}
bool Toggle(uint64_t id, R r, bool on, bool enabled) {
    bool clicked = enabled && Clickable(id, r);
    DrawToggle(id, r, on, enabled, enabled ? std::min(HoverAnim(id, r), 1.f) : 0.f);
    return clicked;
}
void Progress(R r, float frac, D2D1_COLOR_F track) {
    frac = std::max(0.f, std::min(1.f, frac));
    float rad = (r.bottom - r.top) / 2;
    Fill(r, track, rad);
    if (frac > 0) {
        R f = r; f.right = r.left + std::max((r.right - r.left) * frac, rad * 2);
        FillAccent(f, rad);
    }
}
void Ring(float cx, float cy, float radius, float thick, float frac) {
    frac = std::max(0.f, std::min(1.f, frac));
    g_brush->SetColor(C(TRACK));
    rt->DrawEllipse(D2D1::Ellipse({ cx, cy }, radius, radius), g_brush, thick);
    if (frac <= 0.001f) return;
    g_accent->SetStartPoint({ cx - radius, cy - radius }); g_accent->SetEndPoint({ cx + radius, cy + radius }); g_accent->SetOpacity(1);
    if (frac >= 0.999f) { rt->DrawEllipse(D2D1::Ellipse({ cx, cy }, radius, radius), g_accent, thick); return; }
    const float PI = 3.14159265f;
    float a0 = -PI / 2, a1 = a0 + frac * 2 * PI;
    ID2D1PathGeometry* g = nullptr; factory->CreatePathGeometry(&g);
    ID2D1GeometrySink* s = nullptr; g->Open(&s);
    s->BeginFigure({ cx + radius * std::cos(a0), cy + radius * std::sin(a0) }, D2D1_FIGURE_BEGIN_HOLLOW);
    s->AddArc(D2D1::ArcSegment({ cx + radius * std::cos(a1), cy + radius * std::sin(a1) }, { radius, radius }, 0,
                               D2D1_SWEEP_DIRECTION_CLOCKWISE, frac > 0.5f ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
    s->EndFigure(D2D1_FIGURE_END_OPEN); s->Close(); s->Release();
    rt->DrawGeometry(g, g_accent, thick, g_roundCap);
    g->Release();
}
float Badge(float x, float y, const std::wstring& s, D2D1_COLOR_F fg, D2D1_COLOR_F bg) {
    float w = TextW(s, 11, 600) + 14;
    Fill(Rc(x, y, w, 20), bg, 6);
    Text(s, Rc(x, y, w, 20), 11, fg, 600, AL_CENTER, true);
    return w;
}
void Spinner(float cx, float cy, float r) {
    static float ang = 0; ang += dt * 6.f; animating = true;
    const float PI = 3.14159265f;
    ID2D1PathGeometry* g = nullptr; factory->CreatePathGeometry(&g);
    ID2D1GeometrySink* s = nullptr; g->Open(&s);
    s->BeginFigure({ cx + r * std::cos(ang), cy + r * std::sin(ang) }, D2D1_FIGURE_BEGIN_HOLLOW);
    float a1 = ang + PI * 1.4f;
    s->AddArc(D2D1::ArcSegment({ cx + r * std::cos(a1), cy + r * std::sin(a1) }, { r, r }, 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_LARGE));
    s->EndFigure(D2D1_FIGURE_END_OPEN); s->Close(); s->Release();
    g_brush->SetColor(C(YELLOW));
    rt->DrawGeometry(g, g_brush, 2.f, g_roundCap);
    g->Release();
}

// ------------------------------------------------------------ клип и прокрутка
void PushClip(R r) {
    R c = r;
    if (!g_clips.empty()) {
        R p = g_clips.back();
        c = D2D1::RectF(std::max(c.left, p.left), std::max(c.top, p.top), std::min(c.right, p.right), std::min(c.bottom, p.bottom));
    }
    g_clips.push_back(c);
    rt->PushAxisAlignedClip(r, D2D1_ANTIALIAS_MODE_ALIASED);
}
void PopClip() { rt->PopAxisAlignedClip(); if (!g_clips.empty()) g_clips.pop_back(); }

struct Scroll { float y = 0, target = 0, content = 0; };
static std::unordered_map<uint64_t, Scroll> g_scrolls;
static uint64_t g_curScroll = 0;
static R g_curView;

void ResetScroll(uint64_t id) { g_scrolls[id] = Scroll{}; }

void BeginScroll(uint64_t id, R view) {
    Scroll& s = g_scrolls[id];
    g_curScroll = id; g_curView = view;
    float viewH = view.bottom - view.top;
    float maxS = std::max(0.f, s.content - viewH);
    if (in.wheel != 0 && Hit(view)) { s.target -= in.wheel * 110.f; in.wheel = 0; }
    s.target = std::max(0.f, std::min(maxS, s.target));
    float k = animOn ? 1.f - std::exp(-16.f * dt) : 1.f;
    s.y += (s.target - s.y) * k;
    if (std::fabs(s.target - s.y) < 0.3f) s.y = s.target; else animating = true;
    PushClip(view);
    g_scrollOff = s.y;
    rt->SetTransform(D2D1::Matrix3x2F::Translation(0, -s.y));
}
void EndScroll(float contentBottom) {
    Scroll& s = g_scrolls[g_curScroll];
    R view = g_curView;
    float viewH = view.bottom - view.top;
    s.content = contentBottom - view.top + 8;
    rt->SetTransform(D2D1::Matrix3x2F::Identity());
    g_scrollOff = 0;
    PopClip();
    if (s.content > viewH + 1) {
        float th = std::max(40.f, viewH * viewH / s.content);
        float ty = view.top + (viewH - th) * (s.y / std::max(1.f, s.content - viewH));
        Fill(Rc(view.right - 5, ty, 4, th), C(0x3A4052, 0.9f), 2);
    }
}
}
