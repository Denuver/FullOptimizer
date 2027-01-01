#pragma once
// Подсчёт кадров через ETW (Event Tracing for Windows) — как PresentMon, CapFrameX и NVIDIA FrameView.
// Программа ничего не внедряет в игры: Windows сама сообщает о каждом выведенном кадре, поэтому античиты это не трогает.
#include "app.h"

namespace fps {

enum Api { API_NONE, API_DXGI, API_D3D9, API_KERNEL };   // KERNEL — Vulkan/OpenGL и всё, что выводит кадры мимо DXGI

struct ProcFps {
    DWORD pid = 0;
    double fps = 0;       // за последнюю секунду
    double low1 = 0;      // 1% low за последние 10 секунд (FPS на 99-м перцентиле времени кадра)
    double low01 = 0;     // 0.1% low за последние 10 секунд
    double frameMs = 0;   // среднее время кадра за последнюю секунду
    double peakMs = 0;    // самый долгий кадр за последнюю секунду — фриз
    double avgSession = 0, sessionSec = 0;   // средний FPS и сколько секунд игра выводит кадры (с момента, как её увидели)
    int api = API_NONE;
};

bool Start(std::wstring& err);   // нужны права администратора
void Stop();
bool Running();
uint64_t EventsSeen();

bool Stats(DWORD pid, ProcFps& out);                  // false — процесс сейчас не выводит кадры
std::vector<float> FrameTimes(DWORD pid, int maxN);   // последние времена кадров, мс (для графика)
std::vector<ProcFps> Active(double minFps);           // все процессы, которые сейчас выводят кадры

// замер: все времена кадров одного процесса от старта до остановки
void RecordStart(DWORD pid);
std::vector<double> RecordStop();                     // времена кадров, мс
bool Recording();
DWORD RecordPid();
size_t RecordFrames();

const wchar_t* ApiName(int api);
}
