#pragma once
#include "app.h"
#include <d2d1.h>
#include <dwrite.h>

namespace ui {
using R = D2D1_RECT_F;
inline R Rc(float x, float y, float w, float h) { return D2D1::RectF(x, y, x + w, y + h); }
inline D2D1_COLOR_F C(uint32_t rgb, float a = 1.f) { return D2D1::ColorF(rgb, a); }
D2D1_COLOR_F Mix(D2D1_COLOR_F a, D2D1_COLOR_F b, float t);

// палитра — переменные, меняются темой оформления
extern uint32_t BG, SIDE, CARD, CARD2, BORDER, TRACK, TEXT, MUTED, DIM, ACC1, ACC2, HERO1, HERO2, GREEN, YELLOW, RED, BLUE;

struct Theme { const wchar_t* name; const wchar_t* desc; uint32_t bg, side, card, card2, border, track, acc1, acc2, hero1, hero2; };
int          ThemeCount();
const Theme& ThemeAt(int i);
void         ApplyTheme(int i);       // меняет палитру; градиенты пересоздаются в следующем кадре
void         ApplyThemeData(const Theme& t);
const Theme& NewYearTheme();          // сезонная новогодняя тема (не входит в ThemeCount)
extern bool  animOn, glowOn;          // настройки: анимации и эффекты свечения
extern bool  flatStyle;               // 3.2: ровный цвет вместо градиентов (включает только FullOptimizer)
D2D1_COLOR_F OnAccent(float a = 1.f); // читаемый цвет текста на фирменной заливке

// слой с прозрачностью для плавного появления страниц
void BeginFade(float opacity);
void EndFade();

extern ID2D1Factory* factory;
extern IDWriteFactory* dwrite;
extern ID2D1RenderTarget* rt;

struct Input { float mx = -1e6f, my = -1e6f; bool down = false, pressed = false, released = false; float wheel = 0; };
extern Input in;
extern bool animating, wantHand, blockInput;
extern float dt;

bool Init();                    // фабрики, шрифты
void CreateResources();         // кисти под текущий rt
void ReleaseResources();
void BeginFrame();
void EndFrame();

uint64_t Id(const wchar_t* s, int i = 0);
float Anim(uint64_t id, float target, float speed = 14.f);
float AnimFrom(uint64_t id, float from, float target, float speed = 14.f);   // первая анимация стартует с from
void  Glow(float cx, float cy, float r, uint32_t rgb, float alpha);           // мягкое радиальное свечение

void Fill(R r, D2D1_COLOR_F c, float rad = 0);
void Stroke(R r, D2D1_COLOR_F c, float rad = 0, float w = 1);
void FillGrad(R r, float rad, D2D1_COLOR_F a, D2D1_COLOR_F b, float opacity = 1.f);
void FillAccent(R r, float rad, float opacity = 1.f);
// фирменный фиолетовый — логотипы программ, совпадает с иконками .ico (не зависит от темы)
constexpr uint32_t BRAND1 = 0xA970FF, BRAND2 = 0x6A2BD9;
inline void FillBrand(R r, float rad, float opacity = 1.f) { FillGrad(r, rad, C(BRAND1), C(BRAND2), opacity); }
void Circle(float cx, float cy, float rad, D2D1_COLOR_F c);
void LineH(float x0, float x1, float y, D2D1_COLOR_F c);
// новогоднее оформление; step — на сколько секунд сдвинуть анимацию (0 — замерло, окно неактивно)
void DrawSnow(float w, float h, float step);
void DrawGarland(float x0, float x1, float y, float step);
void SnowCap(R r);   // снежная шапка на квадратном логотипе
void ReleaseFestive();   // картинки снежинок (вызывается из ReleaseResources)

enum { AL_LEFT, AL_CENTER, AL_RIGHT };
enum Font { F_TEXT, F_ICON, F_MONO };
void  Text(const std::wstring& s, R r, float size, D2D1_COLOR_F c, int weight = 400, int align = AL_LEFT, bool vcenter = true, bool wrap = false, Font f = F_TEXT);
float TextH(const std::wstring& s, float width, float size, int weight = 400, Font f = F_TEXT);
float TextW(const std::wstring& s, float size, int weight = 400, Font f = F_TEXT);

bool Hit(R r);
bool Clickable(uint64_t id, R r);
float HoverAnim(uint64_t id, R r);

enum BtnKind { BTN_PRIMARY, BTN_SECONDARY, BTN_GHOST, BTN_DANGER };
bool  Button(uint64_t id, R r, const std::wstring& label, BtnKind k = BTN_SECONDARY, bool enabled = true, const wchar_t* icon = nullptr, float fontSize = 13.f);
float ButtonW(const std::wstring& label, const wchar_t* icon = nullptr, float fontSize = 13.f);
bool  Toggle(uint64_t id, R r, bool on, bool enabled = true);
void  DrawToggle(uint64_t id, R r, bool on, bool enabled, float hover);
void  Progress(R r, float frac, D2D1_COLOR_F track = C(TRACK));
void  Ring(float cx, float cy, float radius, float thick, float frac);
float Badge(float x, float y, const std::wstring& s, D2D1_COLOR_F fg, D2D1_COLOR_F bg);  // возвращает ширину
void  Spinner(float cx, float cy, float r);
void  AreaGraph(R r, const std::vector<float>& v, float maxV, D2D1_COLOR_F col, int slots = 120);   // график нагрузки
// то же готовой картинкой: пересчёт только при смене stamp (например, номера замера) или размера
void  AreaGraphCached(uint64_t id, uint64_t stamp, R r, const std::vector<float>& v, float maxV, D2D1_COLOR_F col, int slots,
                      const std::vector<float>* v2 = nullptr, D2D1_COLOR_F col2 = D2D1::ColorF(0, 0.f));

void  PushClip(R r);
void  PopClip();
void  BeginScroll(uint64_t id, R view);
void  EndScroll(float contentBottom);
void  ResetScroll(uint64_t id);
void  ScrollToContent(float contentY);   // внутри BeginScroll: прокрутить к этой точке
}
