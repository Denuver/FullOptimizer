// Твики 3.5: то, что обычно продают в платных паках. Списки самих паков закрыты, поэтому здесь только настройки,
// которые реально существуют в Windows и драйверах; у спорных прямо сказано, что эффект не доказан.
// Не добавлено намеренно: отключение Защитника, UAC и обновлений безопасности, маленький буфер клавиатуры (теряет нажатия),
// «магические» ключи, которые Windows не читает.
#include "app.h"
#include "compat.h"
#include <powrprof.h>
#include <fstream>
#include <algorithm>

#define HKLM HKEY_LOCAL_MACHINE
#define HKCU HKEY_CURRENT_USER
static const std::wstring CCS = L"SYSTEM\\CurrentControlSet\\", POL = L"SOFTWARE\\Policies\\Microsoft\\", CV = L"Software\\Microsoft\\Windows\\CurrentVersion\\", NT = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\";
static const std::wstring ADV = CV + L"Explorer\\Advanced", DESK = L"Control Panel\\Desktop", GD = CCS + L"Control\\GraphicsDrivers", MMGR = CCS + L"Control\\Session Manager\\Memory Management", FS = CCS + L"Control\\FileSystem";
static const std::wstring GPUCLASS = CCS + L"Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}", NICCLASS = CCS + L"Control\\Class\\{4d36e972-e325-11ce-bfc1-08002be10318}";

static bool HasTxt(std::wstring s, const wchar_t* sub) { if (!s.empty()) CharUpperBuffW(&s[0], (DWORD)s.size()); return s.find(sub) != std::wstring::npos; }
// разделы драйвера видеокарт нужного производителя (VEN_10DE — NVIDIA, VEN_1002 — AMD)
static std::vector<std::wstring> GpuKeys(const wchar_t* ven) {
    std::vector<std::wstring> r;
    for (auto& k : RegSubkeys(HKLM, GPUCLASS)) { std::wstring id, p = GPUCLASS + L"\\" + k; if (k.size() == 4 && RegReadSz(HKLM, p, L"MatchingDeviceId", id) && HasTxt(id, ven)) r.push_back(p); }
    return r;
}
static std::vector<std::wstring> NicKeys() {   // настоящие сетевые карты на шине PCI
    std::vector<std::wstring> r;
    for (auto& k : RegSubkeys(HKLM, NICCLASS)) { std::wstring id, p = NICCLASS + L"\\" + k; if (k.size() == 4 && RegReadSz(HKLM, p, L"DeviceInstanceID", id) && !_wcsnicmp(id.c_str(), L"PCI\\", 4)) r.push_back(p); }
    return r;
}
// устройства PCI класса guid, у которых есть раздел прерываний
static std::vector<std::wstring> PciIrq(const wchar_t* guid) {
    std::vector<std::wstring> r; const std::wstring EP = CCS + L"Enum\\PCI";
    for (auto& d : RegSubkeys(HKLM, EP)) for (auto& i : RegSubkeys(HKLM, EP + L"\\" + d)) {
        std::wstring p = EP + L"\\" + d + L"\\" + i, c; if (RegReadSz(HKLM, p, L"ClassGUID", c) && IEq(c, guid) && RegKeyExists(HKLM, p + L"\\Device Parameters\\Interrupt Management")) r.push_back(p + L"\\Device Parameters\\Interrupt Management");
    }
    return r;
}
static const wchar_t* CLS_GPU = L"{4d36e968-e325-11ce-bfc1-08002be10318}"; static const wchar_t* CLS_NIC = L"{4d36e972-e325-11ce-bfc1-08002be10318}"; static const wchar_t* CLS_USB = L"{36fc9e60-c465-11cf-8056-444553540000}";

// ---- задачи Планировщика: состояние читаем из файла задачи, меняем через schtasks
static std::wstring TaskFile(const std::wstring& t) { return ExpandEnv(L"%WINDIR%\\System32\\Tasks") + t; }
static int TaskOn(const std::wstring& t) {   // 1 — включена, 0 — выключена, −1 — нет такой
    std::ifstream f(TaskFile(t), std::ios::binary); if (!f) return -1;
    std::string b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>()); if (b.size() < 4) return -1;
    std::wstring x = (BYTE)b[0] == 0xFF ? std::wstring((const wchar_t*)(b.data() + 2), (b.size() - 2) / 2) : FromUtf8(b);
    size_t s = x.find(L"<Settings"), e = x.find(L"</Settings>"); if (s == std::wstring::npos || e == std::wstring::npos) return 1;
    return x.substr(s, e - s).find(L"<Enabled>false</Enabled>") == std::wstring::npos ? 1 : 0;
}
static void TaskSet(const std::wstring& t, bool on) { RunHidden(L"\"" + ExpandEnv(L"%WINDIR%\\System32\\schtasks.exe") + L"\" /change /tn \"" + t + (on ? L"\" /enable" : L"\" /disable"), nullptr, 20000); }

void AddNvProfileTweaks(std::vector<Tweak>& all); std::wstring NvProfileRaw(const std::wstring& id);
void AddProTweaks(std::vector<Tweak>& all) {
    auto A = [&](const wchar_t* id, int cat, const wchar_t* title, const wchar_t* desc, int risk, bool reboot, std::vector<RegOp> ops) -> Tweak& {
        Tweak t; t.id = id; t.cat = cat; t.title = title; t.desc = desc; t.risk = risk; t.reboot = reboot; t.reg = ops; all.push_back(t); return all.back();
    };
    auto D = [&](const wchar_t* id, int cat, const wchar_t* title, const wchar_t* desc, int risk, bool reboot, std::function<std::vector<RegOp>()> f) -> Tweak& { Tweak& t = A(id, cat, title, desc, risk, reboot, {}); t.dyn = f; return t; };
    // параметр питания добавляем, только если он есть в этой Windows
    auto P = [&](const wchar_t* id, const wchar_t* title, const wchar_t* desc, int risk, bool desktop, std::vector<PowOp> ops) {
        GUID* s = nullptr; if (PowerGetActiveScheme(nullptr, &s) != ERROR_SUCCESS || !s) return; bool ok = true;
        for (auto& o : ops) { DWORD v; if (PowerReadACValueIndex(nullptr, s, &o.sub, &o.setting, &v) != ERROR_SUCCESS) ok = false; }
        LocalFree(s); if (!ok) return; Tweak& t = A(id, CAT_PERF, title, desc, risk, false, {}); t.pow = ops; t.desktopOnly = desktop;
    };
    auto S = [&](const wchar_t* id, const wchar_t* title, const wchar_t* desc, int risk, std::vector<SvcOp> s) { Tweak& t = A(id, CAT_SERVICES, title, desc, risk, false, {}); t.svc = s; };
    // свойства сетевой карты: меняем только те, что есть у драйвера
    auto N = [&](const wchar_t* id, int cat, const wchar_t* title, const wchar_t* desc, int risk, std::vector<std::pair<std::wstring, std::wstring>> kv) {
        D(id, cat, title, desc, risk, true, [kv] { std::vector<RegOp> r; for (auto& p : NicKeys()) for (auto& x : kv) { std::wstring v; if (RegReadSz(HKLM, p, x.first, v)) r.push_back(RS(HKLM, p, x.first, x.second, x.second == L"0" ? L"1" : L"0")); } return r; });
    };
    const DWORD AUTO = SERVICE_AUTO_START, MAN = SERVICE_DEMAND_START, OFF = SERVICE_DISABLED;

    // ==================================================== ПРОИЗВОДИТЕЛЬНОСТЬ: скрытые параметры питания
    const GUID CPU = { 0x54533251, 0x82be, 0x4824, { 0x96, 0xc1, 0x47, 0xb6, 0x0b, 0x74, 0x0d, 0x00 } }, USB = { 0x2a737441, 0x1930, 0x4402, { 0x8d, 0x77, 0xb2, 0xbe, 0xbb, 0xa3, 0x08, 0xa3 } };
    P(L"perf.incthr", L"Частота процессора растёт раньше", L"Процессор поднимает частоту уже при 10% нагрузки, а не ждёт высокой. Меньше провалов, когда нагрузка в игре резко растёт. На Ryzen и новых Intel с EPP эффект небольшой.", RISK_MED, true, { { CPU, { 0x06cadf0e, 0x64ed, 0x448a, { 0x89, 0x27, 0xce, 0x7b, 0xf9, 0x0e, 0xb3, 0x5d } }, 10, 30 } });
    P(L"perf.dechold", L"Частота процессора падает позже", L"Процессор снижает частоту, только когда нагрузка почти исчезла (порог 8%). Меньше «пилы» частоты между кадрами.", RISK_MED, true, { { CPU, { 0x12a0ab44, 0xfe28, 0x4fa9, { 0xb3, 0xbd, 0x4b, 0x64, 0xf4, 0x49, 0x60, 0xa6 } }, 8, 10 } });
    P(L"perf.boostpol", L"Политика турбо-буста — 100%", L"Разрешает процессору использовать турбо-частоты на максимум. Чуть выше температура.", RISK_MED, true, { { CPU, { 0x45bcc044, 0xd885, 0x43e2, { 0x86, 0x05, 0xee, 0x0e, 0xc6, 0xe9, 0x6b, 0x59 } }, 100, 60 } });
    P(L"perf.latencyhint", L"Максимум частоты при запросе низкой задержки", L"Когда игра или звук просят низкую задержку, процессор сразу выходит на полную частоту.", RISK_MED, true, { { CPU, { 0x619b7505, 0x003b, 0x4e82, { 0xb7, 0xa6, 0x4d, 0xd2, 0x9c, 0x30, 0x09, 0x71 } }, 100, 99 } });
    P(L"perf.cooling", L"Активное охлаждение процессора", L"При нагреве Windows сначала раскручивает вентиляторы и только потом снижает частоту. На ноутбуке будет шумнее.", RISK_SAFE, false, { { CPU, { 0x94d3a615, 0xa899, 0x4ac5, { 0xae, 0x2b, 0xe4, 0xd8, 0xf6, 0x34, 0x36, 0x7f } }, 1, 1 } });
    P(L"perf.usb3lpm", L"USB 3: без энергосбережения канала", L"Порты USB 3 не переходят в сон между передачами. Помогает, если мышь, звуковая карта или шлем на USB 3 подтормаживают.", RISK_SAFE, true, { { USB, { 0xd4e98f31, 0x5ffe, 0x4ce1, { 0xbe, 0x31, 0x1b, 0x38, 0xb3, 0x84, 0xc0, 0x09 } }, 0, 2 } });
    P(L"perf.usbhub", L"USB-хабы не засыпают", L"Убирает задержку перед приостановкой USB-хабов: устройства за хабом отвечают сразу.", RISK_SAFE, true, { { USB, { 0x0853a681, 0x27c8, 0x4100, { 0xa2, 0xfd, 0x82, 0x01, 0x3e, 0x97, 0x06, 0x83 } }, 0, 50 } });
    A(L"perf.reliability", CAT_PERF, L"Не писать метку времени каждую минуту", L"Windows регулярно записывает на диск время работы, чтобы потом определить внезапное выключение. Без этого чуть меньше фоновой записи.", RISK_SAFE, true, { RDx(HKLM, CV + L"Reliability", L"TimeStampInterval", 0) });
    A(L"perf.energyest", CAT_PERF, L"Отключить учёт энергии программ", L"Windows перестаёт считать, сколько энергии тратит каждая программа. Раздел «Использование батареи» перестанет обновляться.", RISK_SAFE, true, { RDx(HKLM, CCS + L"Control\\Power", L"EnergyEstimationEnabled", 0) });
    A(L"perf.bgprio", CAT_PERF, L"Фоновым задачам Windows — низкий приоритет", L"Индексирование, проверка совместимости и установка компонентов получают пониженный приоритет процессора и диска и не мешают игре. Работают как прежде, только медленнее.", RISK_SAFE, false, [] {
        std::vector<RegOp> r; for (auto e : { L"SearchIndexer.exe", L"SearchProtocolHost.exe", L"CompatTelRunner.exe", L"TiWorker.exe", L"TrustedInstaller.exe", L"DismHost.exe", L"MoUsoCoreWorker.exe" }) {
            std::wstring p = NT + L"Image File Execution Options\\" + e + L"\\PerfOptions"; r.push_back(RDx(HKEY_LOCAL_MACHINE, p, L"CpuPriorityClass", 5)); r.push_back(RDx(HKEY_LOCAL_MACHINE, p, L"IoPriority", 1)); } return r; }()).rec = true;
    A(L"perf.pca", CAT_PERF, L"Без помощника совместимости при запуске программ", L"Windows не проверяет каждую запускаемую программу на известные проблемы. Старые программы больше не предложат «запустить в режиме совместимости».", RISK_MED, false, { RDx(HKLM, POL + L"Windows\\AppCompat", L"DisablePCA", 1) });
    A(L"perf.longpaths", CAT_PERF, L"Поддержка длинных путей", L"Программы могут работать с путями длиннее 260 символов: меньше ошибок при установке модов и больших проектов. На скорость не влияет.", RISK_SAFE, false, { RD(HKLM, FS, L"LongPathsEnabled", 1, 0) });

    // ==================================================== ИГРЫ
    A(L"games.capture", CAT_GAMES, L"Xbox: без записи звука и «истории» игры", L"Полностью выключает запись последних минут, звука и курсора в Game Bar — дополняет твик «Отключить Game DVR».", RISK_SAFE, false,
      { RD(HKCU, CV + L"GameDVR", L"HistoricalCaptureEnabled", 0, 0), RD(HKCU, CV + L"GameDVR", L"AudioCaptureEnabled", 0, 1), RD(HKCU, CV + L"GameDVR", L"CursorCaptureEnabled", 0, 1), RD(HKCU, CV + L"GameDVR", L"MicrophoneCaptureEnabled", 0, 0) });
    A(L"games.latsens", CAT_GAMES, L"Игры — «чувствительные к задержке» (MMCSS)", L"Помечает игровую задачу планировщика как Latency Sensitive, как у обработки изображения в самой Windows. Действует на игры, которые пользуются MMCSS.", RISK_MED, true,
      { RSx(HKLM, NT + L"Multimedia\\SystemProfile\\Tasks\\Games", L"Latency Sensitive", L"True") });
    A(L"games.audioprio", CAT_GAMES, L"Высокий приоритет звука", L"Звуковая служба Windows получает высокий приоритет: меньше треска и пропаданий звука, когда процессор загружен игрой.", RISK_SAFE, true,
      { RDx(HKLM, NT + L"Image File Execution Options\\audiodg.exe\\PerfOptions", L"CpuPriorityClass", 3), RS(HKLM, NT + L"Multimedia\\SystemProfile\\Tasks\\Audio", L"Scheduling Category", L"High", L"Medium") });
    D(L"games.steamweb", CAT_GAMES, L"Steam: окна без видеокарты и плавной прокрутки", L"Библиотека и магазин Steam рисуются без видеокарты — не отнимают видеопамять у игры. Прокрутка в Steam станет менее плавной. Применяйте при закрытом Steam.", RISK_SAFE, false, [] {
        std::vector<RegOp> r; if (RegKeyExists(HKEY_CURRENT_USER, L"Software\\Valve\\Steam")) { r.push_back(RD(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"GPUAccelWebViewsV3", 0, 1)); r.push_back(RD(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SmoothScrollWebViews", 0, 1)); r.push_back(RD(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"H264HWAccel", 0, 1)); } return r; });

    // ==================================================== ВИДЕОКАРТА
    D(L"gpu.nvpstate", CAT_GPU, L"NVIDIA: видеокарта всегда на полной частоте", L"Отключает переключение P-states: частоты не падают в меню и лёгких сценах, меньше рывков при резкой нагрузке. Видеокарта сильнее греется и ест больше энергии даже на рабочем столе. Не для ноутбуков.", RISK_HIGH, true, [] {
        std::vector<RegOp> r; for (auto& p : GpuKeys(L"VEN_10DE")) r.push_back(RDx(HKEY_LOCAL_MACHINE, p, L"DisableDynamicPstate", 1)); return r; }).desktopOnly = true;
    D(L"gpu.nvdpc", CAT_GPU, L"NVIDIA: обработка прерываний на разных ядрах", L"Просит драйвер распределять отложенные вызовы (DPC) по ядрам процессора, а не грузить одно. Популярно в паках; в части систем снижает микрофризы, в части — ничего не меняет.", RISK_MED, true, [] {
        std::vector<RegOp> r; if (!GpuKeys(L"VEN_10DE").empty()) for (auto& p : { CCS + L"Control\\GraphicsDrivers", CCS + L"Services\\nvlddmkm", CCS + L"Services\\nvlddmkm\\Global\\NVTweak" }) r.push_back(RDx(HKEY_LOCAL_MACHINE, p, L"RmGpsPsEnablePerCpuCoreDpc", 1)); return r; });
    D(L"gpu.nvdisppower", CAT_GPU, L"NVIDIA: без экономии энергии дисплея", L"Драйвер не снижает питание вывода изображения. Может помочь при мерцании и чёрных экранах на мониторах с высокой частотой.", RISK_SAFE, true, [] {
        std::vector<RegOp> r; if (!GpuKeys(L"VEN_10DE").empty()) { r.push_back(RDx(HKEY_LOCAL_MACHINE, L"SOFTWARE\\NVIDIA Corporation\\Global\\NVTweak", L"DisplayPowerSaving", 0)); r.push_back(RDx(HKEY_LOCAL_MACHINE, CCS + L"Services\\nvlddmkm\\Global\\NVTweak", L"DisplayPowerSaving", 0)); } return r; });
    D(L"gpu.nvhdcp", CAT_GPU, L"NVIDIA: отключить HDCP", L"Убирает защиту видео от копирования на выходе видеокарты. Netflix, Кинопоиск и другие сервисы могут перестать показывать видео в HD. На FPS влияет в редких случаях.", RISK_HIGH, true, [] {
        std::vector<RegOp> r; for (auto& p : GpuKeys(L"VEN_10DE")) r.push_back(RDx(HKEY_LOCAL_MACHINE, p, L"RMHdcpKeyglobZero", 1)); return r; });
    D(L"gpu.nvtray", CAT_GPU, L"NVIDIA: без значка в трее", L"Панель NVIDIA не запускает значок вместе с Windows. Сама панель и драйвер работают.", RISK_SAFE, false, [] {
        std::vector<RegOp> r; if (!GpuKeys(L"VEN_10DE").empty()) r.push_back(RDx(HKEY_CURRENT_USER, L"Software\\NVIDIA Corporation\\NvTray", L"StartOnLogin", 0)); return r; });
    D(L"gpu.amdpower", CAT_GPU, L"AMD: ядро видеокарты без глубокого сна", L"Отключает Deep Sleep и Stutter Mode: видеокарта Radeon не «засыпает» между кадрами. Меньше рывков при низкой нагрузке, выше нагрев в простое.", RISK_MED, true, [] {
        std::vector<RegOp> r; for (auto& p : GpuKeys(L"VEN_1002")) { r.push_back(RDx(HKEY_LOCAL_MACHINE, p, L"PP_SclkDeepSleepDisable", 1)); r.push_back(RDx(HKEY_LOCAL_MACHINE, p, L"StutterMode", 0)); r.push_back(RDx(HKEY_LOCAL_MACHINE, p, L"DisableDrmdmaPowerGating", 1)); } return r; });
    D(L"gpu.intelvram", CAT_GPU, L"Intel: больше видеопамяти для встроенной графики", L"Встроенная графика Intel сообщает играм о 512 МБ своей памяти вместо 128. Игры, которые отказываются запускаться из-за нехватки видеопамяти, запустятся. FPS не растёт.", RISK_SAFE, true, [] {
        std::vector<RegOp> r; if (!GpuKeys(L"VEN_8086").empty()) r.push_back(RDx(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Intel\\GMM", L"DedicatedSegmentSize", 512)); return r; });
    A(L"gpu.miracast", CAT_GPU, L"Отключить Miracast", L"Видеодрайвер не поддерживает вывод экрана на телевизор по Wi-Fi. Включайте, если не пользуетесь беспроводным экраном.", RISK_MED, true, { RDx(HKLM, GD, L"PlatformSupportMiracast", 0) });
    A(L"gpu.preempt", CAT_EXPERT, L"Отключить вытеснение задач видеокарты (Preemption)", L"Видеокарта не прерывает текущую работу ради более срочной. Встречается почти во всех паках; часто наоборот ухудшает плавность при записи и в оконном режиме. Проверяйте замером FPS.", RISK_HIGH, true, { RDx(HKLM, GD + L"\\Scheduler", L"EnablePreemption", 0) });

    // ==================================================== СЕТЬ
    N(L"net.nicsave2", CAT_NET, L"Сетевая карта: убрать остальную экономию энергии", L"Выключает то, что не покрывает основной твик: снижение скорости при простое, режим сверхнизкого питания, накопление пакетов ради сна. Меньше скачков пинга по кабелю.", RISK_MED,
      { { L"ReduceSpeedOnPowerDown", L"0" }, { L"AutoDisableGigabit", L"0" }, { L"AutoPowerSaveModeEnabled", L"0" }, { L"ULPMode", L"0" }, { L"EnableDynamicPowerGating", L"0" }, { L"DMACoalescing", L"0" }, { L"EnableSavePowerNow", L"0" }, { L"SipsEnabled", L"0" }, { L"PowerDownPll", L"0" }, { L"EnablePME", L"0" } });
    N(L"net.rsson", CAT_NET, L"Включить RSS (приём пакетов на нескольких ядрах)", L"Сетевая карта раздаёт пакеты разным ядрам процессора, а не одному. Обычно уже включено; помогает, если драйвер поставил выключенным.", RISK_SAFE, { { L"*RSS", L"1" } });
    D(L"net.buffers", CAT_NET, L"Максимальные буферы сетевой карты", L"Ставит наибольшие буферы приёма и передачи, которые разрешает драйвер. Меньше потерь пакетов при больших загрузках; задержка в играх не меняется или чуть растёт.", RISK_MED, true, [] {
        std::vector<RegOp> r; for (auto& p : NicKeys()) for (auto k : { L"*ReceiveBuffers", L"*TransmitBuffers" }) { std::wstring v, m; if (RegReadSz(HKEY_LOCAL_MACHINE, p, k, v) && RegReadSz(HKEY_LOCAL_MACHINE, p + L"\\Ndi\\Params\\" + k, L"max", m) && _wtoi(m.c_str()) > 0) r.push_back(RS(HKEY_LOCAL_MACHINE, p, k, m, v)); } return r; });
    A(L"net.qoslimit", CAT_NET, L"Не резервировать 20% канала (QoS)", L"Самый известный «сетевой твик». На деле Windows отдаёт этот резерв программам, пока он не нужен ей самой, поэтому на скорость почти никогда не влияет. Вреда нет.", RISK_SAFE, true, { RDx(HKLM, POL + L"Windows\\Psched", L"NonBestEffortLimit", 0) });
    A(L"net.dnscache", CAT_NET, L"Не запоминать неудачные ответы DNS", L"Если сайт или сервер не нашёлся, Windows спросит снова сразу, а не через несколько минут. Помогает после сбоев интернета.", RISK_SAFE, false, { RDx(HKLM, CCS + L"Services\\Dnscache\\Parameters", L"MaxNegativeCacheTtl", 0) });
    A(L"net.hostprio", CAT_NET, L"Быстрее находить адреса: приоритет hosts и DNS", L"Повышает приоритет локального кэша, файла hosts и DNS при поиске адреса. Входит во многие паки; разница — доли миллисекунды.", RISK_MED, true,
      { RD(HKLM, CCS + L"Services\\Tcpip\\ServiceProvider", L"LocalPriority", 4, 499), RD(HKLM, CCS + L"Services\\Tcpip\\ServiceProvider", L"HostsPriority", 5, 500), RD(HKLM, CCS + L"Services\\Tcpip\\ServiceProvider", L"DnsPriority", 6, 2000), RD(HKLM, CCS + L"Services\\Tcpip\\ServiceProvider", L"NetbtPriority", 7, 2001) });
    A(L"net.afd", CAT_NET, L"Быстрая отправка UDP-пакетов до 1500 байт", L"Игровые пакеты целиком идут «быстрым путём» без лишнего копирования (по умолчанию — до 1024 байт). Пакеты большинства игр и так меньше, поэтому эффект небольшой.", RISK_MED, true,
      { RDx(HKLM, CCS + L"Services\\AFD\\Parameters", L"FastSendDatagramThreshold", 1500), RDx(HKLM, CCS + L"Services\\AFD\\Parameters", L"FastCopyReceiveThreshold", 1500) });
    A(L"net.ttl", CAT_NET, L"Стандартный TTL 64", L"Срок жизни пакетов как в Linux и macOS. На скорость не влияет; некоторым мобильным операторам мешает распознавать раздачу интернета.", RISK_SAFE, true, { RDx(HKLM, CCS + L"Services\\Tcpip\\Parameters", L"DefaultTTL", 64) });
    A(L"net.wifisense", CAT_NET, L"Не подключаться к чужим открытым Wi-Fi", L"Windows не подключается сама к предложенным точкам доступа и не ищет платные сети Hotspot 2.0.", RISK_SAFE, false,
      { RDx(HKLM, L"SOFTWARE\\Microsoft\\WcmSvc\\wifinetworkmanager\\config", L"AutoConnectAllowedOEM", 0), RDx(HKLM, L"SOFTWARE\\Microsoft\\WlanSvc\\AnqpCache", L"OsuRegistrationStatus", 0) });
    A(L"net.doh", CAT_NET, L"Шифрованный DNS (DoH)", L"Запросы к DNS-серверам Cloudflare, Google и Quad9 шифруются: провайдер не видит и не подменяет адреса. Первый запрос к сайту чуть дольше. Windows 11.", RISK_MED, true, { RDx(HKLM, CCS + L"Services\\Dnscache\\Parameters", L"EnableAutoDoh", 2) }).win11Only = true;
    A(L"net.rsscpu", CAT_EXPERT, L"Сетевые прерывания — не на нулевом ядре", L"Обработка сети начинается с ядра 1, а ядро 0, которое занято системой, разгружается. Имеет смысл на 6 ядрах и больше.", RISK_MED, true, { RDx(HKLM, CCS + L"Services\\NDIS\\Parameters", L"RssBaseCpu", 1) });
    A(L"net.ndistrack", CAT_EXPERT, L"Без отслеживания владельца сетевых пакетов", L"Отключает отладочный учёт NDIS (TrackNblOwner). Чуть меньше работы на каждый пакет; заметно только в синтетических тестах.", RISK_MED, true, { RDx(HKLM, CCS + L"Services\\NDIS\\Parameters", L"TrackNblOwner", 0) });
    D(L"net.delack", CAT_EXPERT, L"TCP: подтверждения без задержки (TcpDelAckTicks)", L"Дополняет отключение алгоритма Нейгла для игр на TCP. На современных Windows параметр часто не действует.", RISK_MED, true, [] {
        std::vector<RegOp> r; const std::wstring I = CCS + L"Services\\Tcpip\\Parameters\\Interfaces"; for (auto& k : RegSubkeys(HKEY_LOCAL_MACHINE, I)) { std::wstring ip; if (RegReadSz(HKEY_LOCAL_MACHINE, I + L"\\" + k, L"DhcpIPAddress", ip) && ip != L"0.0.0.0" && !ip.empty()) r.push_back(RDx(HKEY_LOCAL_MACHINE, I + L"\\" + k, L"TcpDelAckTicks", 0)); } return r; });
    A(L"net.tcpclassic", CAT_EXPERT, L"Классический набор TCP из старых паков", L"SackOpts, Tcp1323Opts, TcpMaxDupAcks и поиск MTU. Эти параметры советуют с времён Windows XP; Windows 10 и 11 большинство из них игнорирует. Добавлено для полноты, вреда нет.", RISK_MED, true,
      { RDx(HKLM, CCS + L"Services\\Tcpip\\Parameters", L"SackOpts", 1), RDx(HKLM, CCS + L"Services\\Tcpip\\Parameters", L"Tcp1323Opts", 1), RDx(HKLM, CCS + L"Services\\Tcpip\\Parameters", L"TcpMaxDupAcks", 2), RDx(HKLM, CCS + L"Services\\Tcpip\\Parameters", L"EnablePMTUDiscovery", 1) });

    // ==================================================== МЫШЬ И КЛАВИАТУРА
    A(L"input.usbsuspend", CAT_INPUT, L"USB: отключить приостановку на уровне драйвера", L"Запрещает приостановку USB-устройств для всей системы, независимо от схемы питания. Мышь и клавиатура не «просыпаются» с задержкой.", RISK_SAFE, true, { RDx(HKLM, CCS + L"Services\\USB", L"DisableSelectiveSuspend", 1) }).desktopOnly = true;
    A(L"input.hooks", CAT_INPUT, L"Зависшие программы не тормозят мышь", L"Программы-перехватчики ввода (макросы, оверлеи) обязаны отвечать за 1 секунду, иначе Windows их пропускает. Мышь не «залипает», если одна из них зависла.", RISK_MED, false, { RDx(HKCU, DESK, L"LowLevelHooksTimeout", 1000) });
    A(L"input.beep", CAT_INPUT, L"Без системного писка", L"Убирает писк Windows при ошибочных сочетаниях клавиш.", RISK_SAFE, false, { RS(HKCU, L"Control Panel\\Sound", L"Beep", L"no", L"yes") });
    A(L"input.autocorrect", CAT_INPUT, L"Без автоисправления и подсказок при вводе", L"Windows не исправляет слова и не показывает варианты при наборе на клавиатуре. Меньше фоновой работы службы ввода.", RISK_SAFE, false,
      { RD(HKCU, L"Software\\Microsoft\\TabletTip\\1.7", L"EnableAutocorrection", 0, 1), RD(HKCU, L"Software\\Microsoft\\TabletTip\\1.7", L"EnableSpellchecking", 0, 1), RD(HKCU, L"Software\\Microsoft\\TabletTip\\1.7", L"EnableTextPrediction", 0, 1), RDx(HKCU, L"Software\\Microsoft\\Input\\Settings", L"EnableHwkbTextPrediction", 0), RDx(HKCU, L"Software\\Microsoft\\Input\\Settings", L"MultilingualEnabled", 0) });
    A(L"input.wheel", CAT_INPUT, L"Колесо мыши прокручивает окно под курсором", L"Не нужно щёлкать по окну, чтобы его прокрутить.", RISK_SAFE, false, { RD(HKCU, DESK, L"MouseWheelRouting", 2, 2) });

    // ==================================================== ПАМЯТЬ И ДИСК
    A(L"mem.combine", CAT_MEM, L"Не искать одинаковые страницы памяти", L"Windows не тратит процессор на объединение одинаковых страниц ОЗУ. Имеет смысл при 16 ГБ и больше.", RISK_MED, true, { RDx(HKLM, MMGR, L"DisablePageCombining", 1) });
    A(L"mem.prefetch", CAT_MEM, L"Отключить Prefetch (только для SSD)", L"Windows не записывает, какие файлы нужны программам при запуске. Паки обещают прирост, но на деле повторный запуск программ может стать медленнее. Не включайте, если Windows на HDD.", RISK_MED, true,
      { RD(HKLM, MMGR + L"\\PrefetchParameters", L"EnablePrefetcher", 0, 3), RD(HKLM, MMGR + L"\\PrefetchParameters", L"EnableSuperfetch", 0, 3) });
    A(L"mem.efs", CAT_MEM, L"Отключить шифрование файлов EFS", L"NTFS не проверяет, нужно ли шифровать каждый файл. Включайте, только если не пользуетесь шифрованием папок (BitLocker это не затрагивает).", RISK_MED, true, { RD(HKLM, FS, L"NtfsDisableEncryption", 1, 0) });
    A(L"mem.mftzone", CAT_MEM, L"Больше места под таблицу файлов NTFS", L"Таблица файлов меньше дробится на дисках с сотнями тысяч мелких файлов (моды, проекты). Занятое место не растёт.", RISK_MED, true, { RD(HKLM, FS, L"NtfsMftZoneReservation", 2, 0) });
    A(L"mem.appprelaunch", CAT_MEM, L"Edge: не держать вкладки в памяти", L"Неактивные вкладки Edge засыпают через 5 минут и освобождают память.", RISK_SAFE, false, { RDx(HKLM, POL + L"Edge", L"SleepingTabsEnabled", 1), RDx(HKLM, POL + L"Edge", L"SleepingTabsTimeout", 300) });

    // ==================================================== ИНТЕРФЕЙС
    A(L"ui.snap", CAT_UI, L"Без подсказок при прикреплении окон", L"Окна прилипают к краям как раньше, но Windows не показывает варианты раскладок и соседние окна.", RISK_SAFE, false, { RD(HKCU, ADV, L"SnapAssist", 0, 1), RD(HKCU, ADV, L"EnableSnapAssistFlyout", 0, 1), RD(HKCU, ADV, L"EnableSnapBar", 0, 1) });
    A(L"ui.peek", CAT_UI, L"Без предпросмотра рабочего стола (Aero Peek)", L"Окна не становятся прозрачными при наведении на край панели задач.", RISK_SAFE, false, { RD(HKCU, L"Software\\Microsoft\\Windows\\DWM", L"EnableAeroPeek", 0, 1), RD(HKCU, ADV, L"DisablePreviewDesktop", 1, 1) });
    A(L"ui.listshadow", CAT_UI, L"Без теней и прозрачного выделения значков", L"Подписи на рабочем столе без тени, рамка выделения — простая. Чуть меньше работы на слабых ПК.", RISK_SAFE, false, { RD(HKCU, ADV, L"ListviewShadow", 0, 1), RD(HKCU, ADV, L"ListviewAlphaSelect", 0, 1) });
    A(L"ui.infotip", CAT_UI, L"Проводник без всплывающих описаний", L"Проводник не считает размер папки и не показывает подсказку при наведении — на медленных дисках курсор не «спотыкается».", RISK_SAFE, false, { RD(HKCU, ADV, L"ShowInfoTip", 0, 1), RD(HKCU, ADV, L"FolderContentsInfoTip", 0, 1) });
    A(L"ui.foldertype", CAT_UI, L"Папки открываются без угадывания типа", L"Проводник не просматривает содержимое, чтобы решить, музыка там или видео. Папка «Загрузки» с тысячами файлов открывается заметно быстрее. Вид папок станет одинаковым.", RISK_SAFE, false,
      { RSx(HKCU, L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\Shell\\Bags\\AllFolders\\Shell", L"FolderType", L"NotSpecified") }).rec = true;
    A(L"ui.deadlinks", CAT_UI, L"Не искать файлы потерянных ярлыков", L"Если ярлык сломан, Windows сразу скажет об этом, а не будет обыскивать диски.", RISK_SAFE, false, { RDx(HKCU, CV + L"Policies\\Explorer", L"NoResolveTrack", 1), RDx(HKCU, CV + L"Policies\\Explorer", L"NoResolveSearch", 1), RDx(HKCU, CV + L"Policies\\Explorer", L"LinkResolveIgnoreLinkInfo", 1) });
    A(L"ui.iconcache", CAT_UI, L"Больше кэш значков", L"Проводник запоминает до 4096 значков вместо 500 и реже перерисовывает их.", RISK_SAFE, true, { RSx(HKLM, CV + L"Explorer", L"Max Cached Icons", L"4096") });
    A(L"ui.wallquality", CAT_UI, L"Обои без сжатия", L"Windows сжимает картинку рабочего стола до 85% качества; с твиком показывает как есть. Применится при следующей смене обоев.", RISK_SAFE, false, { RDx(HKCU, DESK, L"JPEGImportQuality", 100) });
    A(L"ui.focus", CAT_UI, L"Запущенная программа сразу выходит вперёд", L"Новое окно не мигает на панели задач, а открывается поверх остальных. Программы смогут забирать фокус и во время игры.", RISK_MED, false, { RD(HKCU, DESK, L"ForegroundLockTimeout", 0, 200000) });
    if (!IsWin11()) A(L"ui.meetnow", CAT_UI, L"Убрать «Собрание» (Meet Now) из трея", L"Значок Skype рядом с часами в Windows 10.", RISK_SAFE, false, { RDx(HKCU, CV + L"Policies\\Explorer", L"HideSCAMeetNow", 1) });
    A(L"ui.smartclip", CAT_UI, L"Без «предлагаемых действий» при копировании", L"Windows 11 не показывает всплывающую панель, когда вы копируете дату или номер телефона.", RISK_SAFE, false, { RDx(HKCU, CV + L"SmartActionPlatform\\SmartClipboard", L"Disabled", 1) }).win11Only = true;
    A(L"ui.newapp", CAT_UI, L"Не спрашивать, чем открыть, после установки программ", L"Убирает уведомление «Установлено новое приложение, которое может открывать такие файлы».", RISK_SAFE, false, { RDx(HKLM, POL + L"Windows\\Explorer", L"NoNewAppAlert", 1) });
    A(L"ui.nolockscreen", CAT_UI, L"Сразу экран входа, без заставки блокировки", L"Не нужно смахивать картинку, чтобы ввести пароль. В Windows «Домашняя» может не сработать.", RISK_SAFE, false, { RDx(HKLM, POL + L"Windows\\Personalization", L"NoLockScreen", 1) });
    A(L"ui.verbose", CAT_UI, L"Подробные сообщения при включении и выключении", L"Вместо «Подождите» Windows пишет, что именно делает. Помогает понять, на чём зависает загрузка.", RISK_SAFE, false, { RDx(HKLM, CV + L"Policies\\System", L"VerboseStatus", 1) });
    A(L"ui.fullpath", CAT_UI, L"Полный путь в заголовке Проводника", L"В заголовке окна виден весь путь к папке.", RISK_SAFE, false, { RD(HKCU, CV + L"Explorer\\CabinetState", L"FullPath", 1, 0) });
    A(L"ui.dragoutline", CAT_UI, L"Перетаскивать окна рамкой", L"При перетаскивании видна только рамка окна. Заметно помогает на очень слабых видеокартах и по удалённому доступу. Нужно выйти и войти в систему.", RISK_SAFE, false, { RS(HKCU, DESK, L"DragFullWindows", L"0", L"1") });

    // ==================================================== КОНФИДЕНЦИАЛЬНОСТЬ
    A(L"priv.consumer", CAT_PRIVACY, L"Без рекламных приложений и советов Windows", L"Windows не ставит сама рекомендованные приложения и не показывает советы и предложения Microsoft.", RISK_SAFE, false,
      { RDx(HKLM, POL + L"Windows\\CloudContent", L"DisableWindowsConsumerFeatures", 1), RDx(HKLM, POL + L"Windows\\CloudContent", L"DisableSoftLanding", 1), RDx(HKLM, POL + L"Windows\\CloudContent", L"DisableCloudOptimizedContent", 1), RDx(HKLM, POL + L"Windows\\CloudContent", L"DisableConsumerAccountStateContent", 1) }).rec = true;
    A(L"priv.diagextra", CAT_PRIVACY, L"Телеметрия: без имени ПК, журналов и дампов", L"Дополняет «Минимальную телеметрию»: в Microsoft не уходят имя компьютера, диагностические журналы и дампы памяти.", RISK_SAFE, false,
      { RDx(HKLM, POL + L"Windows\\DataCollection", L"AllowDeviceNameInTelemetry", 0), RDx(HKLM, POL + L"Windows\\DataCollection", L"LimitDiagnosticLogCollection", 1), RDx(HKLM, POL + L"Windows\\DataCollection", L"LimitDumpCollection", 1), RDx(HKLM, POL + L"Windows\\DataCollection", L"DisableOneSettingsDownloads", 1), RDx(HKLM, POL + L"Windows\\DataCollection", L"DoNotShowFeedbackNotifications", 1) }).rec = true;
    A(L"priv.autologger", CAT_PRIVACY, L"Не записывать журнал телеметрии при загрузке", L"Отключает запись событий DiagTrack, которая начинается ещё до входа в систему.", RISK_SAFE, true, { RD(HKLM, CCS + L"Control\\WMI\\Autologger\\AutoLogger-Diagtrack-Listener", L"Start", 0, 1) });
    A(L"priv.copilot", CAT_PRIVACY, L"Отключить Windows Copilot", L"Политика запрещает запуск Copilot в Windows. Приложение Copilot, если оно установлено отдельно, удаляется в разделе «Приложения».", RISK_SAFE, false, { RDx(HKCU, L"Software\\Policies\\Microsoft\\Windows\\WindowsCopilot", L"TurnOffWindowsCopilot", 1), RDx(HKLM, POL + L"Windows\\WindowsCopilot", L"TurnOffWindowsCopilot", 1) });
    A(L"priv.aiapps", CAT_PRIVACY, L"Без ИИ в Paint и Блокноте", L"Убирает Cocreator, генеративную заливку и переписывание текста.", RISK_SAFE, false,
      { RDx(HKLM, CV + L"Policies\\Paint", L"DisableCocreator", 1), RDx(HKLM, CV + L"Policies\\Paint", L"DisableGenerativeFill", 1), RDx(HKLM, CV + L"Policies\\Paint", L"DisableImageCreator", 1), RDx(HKLM, L"SOFTWARE\\Policies\\WindowsNotepad", L"DisableAIFeatures", 1) }).win11Only = true;
    A(L"priv.clicktodo", CAT_PRIVACY, L"Отключить Click to Do", L"Windows 11 не анализирует содержимое экрана для подсказок ИИ.", RISK_SAFE, false, { RDx(HKLM, POL + L"Windows\\WindowsAI", L"DisableClickToDo", 1) }).win11Only = true;
    A(L"priv.edgeads", CAT_PRIVACY, L"Edge: без покупок, наград и новостей", L"Убирает купоны, Microsoft Rewards, виджет поиска и ленту новостей на новой вкладке.", RISK_SAFE, false,
      { RDx(HKLM, POL + L"Edge", L"EdgeShoppingAssistantEnabled", 0), RDx(HKLM, POL + L"Edge", L"ShowMicrosoftRewards", 0), RDx(HKLM, POL + L"Edge", L"SpotlightExperiencesAndRecommendationsEnabled", 0), RDx(HKLM, POL + L"Edge", L"NewTabPageContentEnabled", 0), RDx(HKLM, POL + L"Edge", L"WebWidgetAllowed", 0) });
    A(L"priv.langlist", CAT_PRIVACY, L"Сайты не видят список ваших языков", L"Windows не передаёт сайтам языки системы через приложения Microsoft.", RISK_SAFE, false, { RDx(HKCU, L"Control Panel\\International\\User Profile", L"HttpAcceptLanguageOptOut", 1) });
    A(L"priv.devicemeta", CAT_PRIVACY, L"Не скачивать картинки и описания устройств", L"Windows не загружает из интернета значки и программы производителей для подключённых устройств. Драйверы это не затрагивает.", RISK_SAFE, false, { RDx(HKLM, CV + L"Device Metadata", L"PreventDeviceMetadataFromNetwork", 1) });
    A(L"priv.btads", CAT_PRIVACY, L"Bluetooth без рекламных сигналов", L"Компьютер не рассылает и не принимает рекламные сообщения Bluetooth.", RISK_SAFE, false, { RDx(HKLM, L"SOFTWARE\\Microsoft\\PolicyManager\\current\\device\\Bluetooth", L"AllowAdvertising", 0) });
    A(L"priv.lockcam", CAT_PRIVACY, L"Без камеры на экране блокировки", L"Камеру нельзя включить, не войдя в систему.", RISK_SAFE, false, { RDx(HKLM, POL + L"Windows\\Personalization", L"NoLockScreenCamera", 1) });
    A(L"priv.speechmodel", CAT_PRIVACY, L"Не обновлять голосовые модели", L"Windows не скачивает в фоне данные для распознавания и синтеза речи.", RISK_SAFE, false, { RDx(HKLM, POL + L"Speech", L"AllowSpeechModelUpdate", 0) });
    A(L"priv.mrtreport", CAT_PRIVACY, L"Средство удаления вредоносных программ без отчётов", L"Ежемесячная проверка MRT остаётся, но её результаты не отправляются в Microsoft.", RISK_SAFE, false, { RDx(HKLM, POL + L"MRT", L"DontReportInfectionInformation", 1) });
    {
        static const wchar_t* TASKS[] = { L"\\Microsoft\\Windows\\Application Experience\\Microsoft Compatibility Appraiser", L"\\Microsoft\\Windows\\Application Experience\\Microsoft Compatibility Appraiser Exp", L"\\Microsoft\\Windows\\Application Experience\\ProgramDataUpdater", L"\\Microsoft\\Windows\\Application Experience\\StartupAppTask",
            L"\\Microsoft\\Windows\\Autochk\\Proxy", L"\\Microsoft\\Windows\\Customer Experience Improvement Program\\Consolidator", L"\\Microsoft\\Windows\\Customer Experience Improvement Program\\UsbCeip", L"\\Microsoft\\Windows\\DiskDiagnostic\\Microsoft-Windows-DiskDiagnosticDataCollector",
            L"\\Microsoft\\Windows\\Feedback\\Siuf\\DmClient", L"\\Microsoft\\Windows\\Feedback\\Siuf\\DmClientOnScenarioDownload", L"\\Microsoft\\Windows\\Maps\\MapsToastTask", L"\\Microsoft\\Windows\\Maps\\MapsUpdateTask" };
        bool any = false; for (auto x : TASKS) if (TaskOn(x) >= 0) any = true;
        if (any) {
            Tweak& t = A(L"priv.tasks", CAT_PRIVACY, L"Отключить задачи телеметрии в Планировщике", L"Проверка совместимости, сбор статистики и отзывов, обновление карт запускаются по расписанию и грузят диск и процессор — иногда посреди игры. Выключается до 12 задач, откат включает их обратно.", RISK_SAFE, false, {});
            t.rec = true;
            t.check = [] { bool has = false; for (auto x : TASKS) { int s = TaskOn(x); if (s == 1) return false; if (s == 0) has = true; } return has; };
            t.apply = [] { std::vector<std::wstring> done; for (auto x : TASKS) if (TaskOn(x) == 1) { TaskSet(x, false); done.push_back(x); } if (!done.empty() && !BackupHas(L"K", L"priv.tasks")) BackupPut(L"K", L"priv.tasks", done); };
            t.revert = [] { std::vector<std::wstring> f; if (BackupGet(L"K", L"priv.tasks", f)) { for (auto& x : f) TaskSet(x, true); BackupErase(L"K", L"priv.tasks"); } else for (auto x : TASKS) if (TaskOn(x) == 0) TaskSet(x, true); };
        }
    }

    // ==================================================== 3.6: то, что видно на снимках экрана платных программ и чего у нас не было
    AddNvProfileTweaks(all);
    P(L"perf.intsteer", L"Закрепить прерывания за ядрами", L"Windows не переносит сигналы устройств с ядра на ядро. В паках — «Interrupt Steering». Эффект зависит от ПК: проверяйте замером FPS.", RISK_MED, true, { { { 0x48672f38, 0x7a9a, 0x4bb2, { 0x8b, 0xf8, 0x3d, 0x85, 0xbe, 0x19, 0xde, 0x4e } }, { 0x2bfc24f9, 0x5ea2, 0x4801, { 0x82, 0x13, 0x3d, 0xba, 0xe0, 0x1a, 0xa3, 0x9d } }, 4, 0 } });
    A(L"perf.nodrvsearch", CAT_PERF, L"Не искать драйверы в интернете для новых устройств", L"Windows не ставит сама драйвер при подключении устройства и не заменяет ваш. Новому устройству драйвер придётся поставить самому.", RISK_MED, false, { RD(HKLM, CV + L"DriverSearching", L"SearchOrderConfig", 0, 1) });
    A(L"perf.deferfeature", CAT_PERF, L"Отложить крупные обновления Windows на год", L"Новая версия Windows придёт через 365 дней после выхода, когда ошибки исправят. Обновления безопасности ставятся как обычно. В Windows «Домашняя» не действует.", RISK_SAFE, false,
      { RDx(HKLM, POL + L"Windows\\WindowsUpdate", L"DeferFeatureUpdates", 1), RDx(HKLM, POL + L"Windows\\WindowsUpdate", L"DeferFeatureUpdatesPeriodInDays", 365), RDx(HKLM, POL + L"Windows\\WindowsUpdate", L"BranchReadinessLevel", 16) });
    A(L"perf.nopreload", CAT_PERF, L"Chrome и Edge: не загружать страницы заранее", L"Браузер не открывает в фоне страницы, на которые вы, возможно, перейдёте. Меньше памяти и трафика, но сайты открываются чуть дольше. В браузере появится надпись «Управляется организацией».", RISK_SAFE, false,
      { RDx(HKLM, POL + L"Edge", L"NetworkPredictionOptions", 2), RDx(HKLM, L"SOFTWARE\\Policies\\Google\\Chrome", L"NetworkPredictionOptions", 2) });
    A(L"priv.linguistic", CAT_PRIVACY, L"Не отправлять образцы набора текста", L"Windows не собирает введённый текст для улучшения распознавания языка.", RISK_SAFE, false, { RDx(HKLM, POL + L"Windows\\TextInput", L"AllowLinguisticDataCollection", 0) });
    A(L"priv.cliphistory", CAT_PRIVACY, L"Отключить журнал буфера обмена", L"Windows не хранит список скопированного: пароли и тексты не остаются в памяти. Сочетание Win+V перестанет показывать историю.", RISK_MED, false, { RDx(HKLM, POL + L"Windows\\System", L"AllowClipboardHistory", 0) });
    A(L"priv.remotehelp", CAT_PRIVACY, L"Отключить удалённого помощника", L"Никто не сможет подключиться к ПК через «Удалённый помощник» Windows. AnyDesk, Discord и другие программы работают.", RISK_SAFE, false, { RD(HKLM, CCS + L"Control\\Remote Assistance", L"fAllowToGetHelp", 0, 1) });
    A(L"priv.arso", CAT_PRIVACY, L"Не входить в Windows самой после обновления", L"После перезагрузки из-за обновления Windows не входит в ваш аккаунт за вас и не запускает программы до ввода пароля.", RISK_SAFE, false, { RDx(HKLM, CV + L"Policies\\System", L"DisableAutomaticRestartSignOn", 1) });
    A(L"ui.onlinetips", CAT_UI, L"«Параметры» без советов из интернета", L"Окно «Параметры» не загружает советы и видео с серверов Microsoft.", RISK_SAFE, false, { RDx(HKLM, CV + L"Policies\\Explorer", L"AllowOnlineTips", 0) });
    A(L"ui.photoviewer", CAT_UI, L"Вернуть классический просмотр фотографий", L"Быстрое «Средство просмотра фотографий» из Windows 7 снова появится в меню «Открыть с помощью» для JPG, PNG, BMP и GIF. Программу по умолчанию твик не меняет.", RISK_SAFE, false, [] {
        std::vector<RegOp> r; for (auto e : { L".jpg", L".jpeg", L".png", L".bmp", L".gif" }) r.push_back(RSx(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows Photo Viewer\\Capabilities\\FileAssociations", e, L"PhotoViewer.FileAssoc.Tiff")); return r; }());
    A(L"ui.lighting", CAT_UI, L"Отключить подсветку устройств из Windows", L"Windows 11 не управляет подсветкой клавиатуры, мыши и платы и не спорит с программой производителя. Программы, которые меняют цвет через Windows (в том числе FullFan), не смогут этого делать.", RISK_MED, false, { RD(HKCU, L"Software\\Microsoft\\Lighting", L"AmbientLightingEnabled", 0, 1) }).win11Only = true;
    {
        auto list = [] { std::vector<std::wstring> r; for (auto m : { L"NvDriverUpdateCheckDaily_*", L"NVIDIA App SelfUpdate_*", L"NVIDIA GeForce Experience SelfUpdate_*", L"NvTmRep_*", L"NvProfileUpdater*", L"NvNodeLauncher_*", L"AMDInstallLauncher*", L"AMDLinkUpdate*", L"ModifyLinkUpdate*" }) {
            WIN32_FIND_DATAW d; HANDLE h = FindFirstFileW(TaskFile(std::wstring(L"\\") + m).c_str(), &d); if (h == INVALID_HANDLE_VALUE) continue;
            do if (!(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) r.push_back(std::wstring(L"\\") + d.cFileName); while (FindNextFileW(h, &d)); FindClose(h); } return r; };
        if (!list().empty()) {
            Tweak& t = A(L"gpu.vendortasks", CAT_GPU, L"NVIDIA и AMD: без фоновых задач обновления", L"Планировщик не запускает проверку обновлений и отчёты производителя видеокарты. О новых драйверах программа NVIDIA или AMD сама не напомнит — проверяйте вручную.", RISK_SAFE, false, {});
            t.check = [list] { for (auto& x : list()) if (TaskOn(x) == 1) return false; return true; };
            t.apply = [list] { std::vector<std::wstring> done; for (auto& x : list()) if (TaskOn(x) == 1) { TaskSet(x, false); done.push_back(x); } if (!done.empty() && !BackupHas(L"K", L"gpu.vendortasks")) BackupPut(L"K", L"gpu.vendortasks", done); };
            t.revert = [list] { std::vector<std::wstring> f; if (BackupGet(L"K", L"gpu.vendortasks", f)) { for (auto& x : f) TaskSet(x, true); BackupErase(L"K", L"gpu.vendortasks"); } else for (auto& x : list()) if (TaskOn(x) == 0) TaskSet(x, true); };
        }
    }

    // ==================================================== СЛУЖБЫ
    S(L"svc.nahimic", L"Отключить Nahimic", L"Звуковая служба, которую ставят платы и ноутбуки MSI, ASRock и других. Встраивается в игры и известна вылетами и падением FPS. Пропадут звуковые эффекты Nahimic.", RISK_MED, { { L"NahimicService", OFF, AUTO, false } });
    S(L"svc.inventory", L"Инвентаризация и проверка совместимости", L"Собирает сведения об установленных программах для обновления до новой Windows.", RISK_SAFE, { { L"InventorySvc", MAN, AUTO, false } });
    S(L"svc.rdp", L"Удалённый рабочий стол", L"К этому компьютеру нельзя будет подключиться по RDP. Сами вы подключаться к другим сможете.", RISK_MED, { { L"TermService", OFF, MAN, false }, { L"SessionEnv", OFF, MAN, false }, { L"UmRdpService", OFF, MAN, false } });
    S(L"svc.winrm", L"Удалённое управление Windows (WinRM)", L"Нужно только администраторам сетей.", RISK_SAFE, { { L"WinRM", OFF, MAN, false } });
    S(L"svc.webclient", L"Веб-клиент (WebDAV)", L"Доступ к папкам на серверах WebDAV. Дома почти не используется.", RISK_SAFE, { { L"WebClient", OFF, MAN, false } });
    S(L"svc.branchcache", L"BranchCache", L"Кэш обновлений для офисных сетей.", RISK_SAFE, { { L"PeerDistSvc", OFF, MAN, false } });
    S(L"svc.lltd", L"Обнаружение топологии сети", L"Рисует карту домашней сети. Общие папки продолжат работать.", RISK_SAFE, { { L"lltdsvc", OFF, MAN, false } });
    S(L"svc.scanner", L"Служба сканеров (WIA)", L"Включайте, если у вас нет сканера и МФУ.", RISK_MED, { { L"StiSvc", OFF, MAN, false } });
    S(L"svc.rasauto", L"Автоподключение удалённого доступа", L"Старые модемные подключения. На обычный VPN не влияет.", RISK_SAFE, { { L"RasAuto", OFF, MAN, false } });
    S(L"svc.datausage", L"Учёт трафика", L"Раздел «Использование данных» перестанет считать трафик программ, лимитные подключения не будут ограничиваться.", RISK_MED, { { L"DusmSvc", OFF, AUTO, false } });
    S(L"svc.adobe", L"Фоновые службы Adobe — вручную", L"Обновление и проверка Adobe не работают постоянно. Программы Adobe запустят их сами, когда нужно.", RISK_SAFE, { { L"AdobeARMservice", MAN, AUTO, false }, { L"AdobeUpdateService", MAN, AUTO, false }, { L"AGSService", MAN, AUTO, false }, { L"AGMService", MAN, AUTO, false } });
    D(L"svc.sync", CAT_SERVICES, L"Синхронизация почты, календаря и контактов", L"Фоновые службы приложений «Почта», «Календарь» и «Люди». Outlook и почта в браузере работают без них.", RISK_MED, true, [] {
        std::vector<RegOp> r; struct X { const wchar_t* n; DWORD d; }; for (auto& x : { X{ L"OneSyncSvc", 2 }, X{ L"PimIndexMaintenanceSvc", 3 }, X{ L"UnistoreSvc", 3 }, X{ L"UserDataSvc", 3 } }) { DWORD v; std::wstring p = CCS + L"Services\\" + x.n; if (RegReadDword(HKEY_LOCAL_MACHINE, p, L"Start", v)) r.push_back(RD(HKEY_LOCAL_MACHINE, p, L"Start", 4, x.d)); } return r; });

    // ==================================================== ЭКСПЕРИМЕНТАЛЬНЫЕ
    auto Irq = [&](const wchar_t* id, const wchar_t* title, const wchar_t* desc, const wchar_t* cls) {
        std::wstring c = cls; D(id, CAT_EXPERT, title, desc, RISK_MED, true, [c] { std::vector<RegOp> r; for (auto& p : PciIrq(c.c_str())) r.push_back(RDx(HKEY_LOCAL_MACHINE, p + L"\\Affinity Policy", L"DevicePriority", 3)); return r; });
    };
    Irq(L"exp.gpuirq", L"Высокий приоритет прерываний видеокарты", L"Windows обрабатывает сигналы видеокарты раньше остальных устройств. Не включайте вместе с таким же твиком для сети и USB: приоритет всем сразу — это приоритет никому.", CLS_GPU);
    Irq(L"exp.nicirq", L"Высокий приоритет прерываний сетевой карты", L"Сетевые пакеты обрабатываются раньше. Может уменьшить разброс пинга, но отнять время у видеокарты.", CLS_NIC);
    Irq(L"exp.usbirq", L"Высокий приоритет прерываний USB", L"Сигналы мыши и клавиатуры обрабатываются раньше. Заметно разве что на мышах с частотой 4000–8000 Гц.", CLS_USB);
    auto Msi = [&](const wchar_t* id, const wchar_t* title, const wchar_t* desc, const wchar_t* cls) {   // только если драйвер сам объявил поддержку MSI
        std::wstring c = cls; D(id, CAT_EXPERT, title, desc, RISK_MED, true, [c] { std::vector<RegOp> r; for (auto& p : PciIrq(c.c_str())) { DWORD v; if (RegReadDword(HKEY_LOCAL_MACHINE, p + L"\\MessageSignaledInterruptProperties", L"MSISupported", v)) r.push_back(RD(HKEY_LOCAL_MACHINE, p + L"\\MessageSignaledInterruptProperties", L"MSISupported", 1, v)); } return r; });
    };
    Msi(L"exp.nicmsi", L"MSI-режим прерываний для сетевой карты", L"Устройство не делит линию прерываний с другими. Применяется только к картам, драйвер которых сам поддерживает MSI; у современных обычно уже включено.", CLS_NIC);
    Msi(L"exp.usbmsi", L"MSI-режим прерываний для USB", L"То же для контроллеров USB, к которым подключены мышь и клавиатура.", CLS_USB);
    A(L"exp.workers", CAT_EXPERT, L"Больше системных рабочих потоков", L"Добавляет по 6 потоков для фоновой работы ядра. Совет из серверных руководств Microsoft; на домашнем ПК прирост не доказан.", RISK_MED, true,
      { RD(HKLM, CCS + L"Control\\Session Manager\\Executive", L"AdditionalCriticalWorkerThreads", 6, 0), RD(HKLM, CCS + L"Control\\Session Manager\\Executive", L"AdditionalDelayedWorkerThreads", 6, 0) });
    A(L"exp.dwmprio", CAT_EXPERT, L"Высокий приоритет диспетчера окон (dwm.exe)", L"Полезно для игр в оконном режиме: вывод кадра на экран не ждёт других программ. В полноэкранных играх не действует.", RISK_MED, true, { RDx(HKLM, NT + L"Image File Execution Options\\dwm.exe\\PerfOptions", L"CpuPriorityClass", 3) });
}

// ============================================================ проверка: применить и вернуть каждый новый твик, реестр и питание должны совпасть до бита
static std::wstring Raw(HKEY root, const std::wstring& p, const std::wstring& n) {
    HKEY k; if (RegOpenKeyExW(root, p.c_str(), 0, KEY_READ | KEY_WOW64_64KEY, &k) != ERROR_SUCCESS) return L"-";
    DWORD t = 0, sz = 0; std::wstring r = L"-"; if (RegQueryValueExW(k, n.c_str(), nullptr, &t, nullptr, &sz) == ERROR_SUCCESS) { std::vector<BYTE> b(sz + 2); RegQueryValueExW(k, n.c_str(), nullptr, &t, b.data(), &sz); r = Fmt(L"%u:", t); for (DWORD i = 0; i < sz && i < 400; i++) r += Fmt(L"%02x", b[i]); }
    RegCloseKey(k); return r;
}
void SetBackupPath(const std::wstring& p);
bool ProTweakTest(std::wstring& out) {
    std::vector<Tweak> nw; AddProTweaks(nw); std::set<std::wstring> ids, dup; int ok = 0, bad = 0, na = 0, was = 0;
    std::map<std::wstring, std::wstring> owners;   // два твика не должны спорить за одно значение
    for (auto& t : Tweaks()) { if (!ids.insert(t.id).second) dup.insert(t.id); auto ops = t.reg; if (t.dyn) { auto d = t.dyn(); ops.insert(ops.end(), d.begin(), d.end()); }
        for (auto& o : ops) { std::wstring k = (o.root == HKCU ? L"U\\" : L"M\\") + o.path + L"\\" + o.name; for (auto& c : k) c = towlower(c); auto it = owners.find(k); if (it != owners.end() && it->second != t.id) out += L"общий параметр: " + it->second + L" и " + t.id + L" → " + o.name + L"\r\n"; else owners[k] = t.id; } }
    for (auto& d : dup) out += L"ПОВТОР id: " + d + L"\r\n";
    SetBackupPath(ExpandEnv(L"%TEMP%\\fo_protest_backup.dat"));
    for (auto& n : nw) {
        Tweak* t = nullptr; for (auto& x : Tweaks()) if (x.id == n.id) t = &x; if (!t) { out += L"НЕТ в списке: " + n.id + L"\r\n"; bad++; continue; }
        if (!TweakIsAvailable(*t)) { na++; out += L"  н/д   " + t->id + L"\r\n"; continue; }
        bool before = TweakIsApplied(*t); auto ops = t->reg; if (t->dyn) { auto d = t->dyn(); ops.insert(ops.end(), d.begin(), d.end()); }
        bool nvp = !NvProfileRaw(t->id).empty(); if (!t->svc.empty() || (t->check && !nvp)) { out += L"  пропуск (службы и задачи на живой системе не трогаю) " + t->id + (before ? L" [включён]" : L"") + L"\r\n"; continue; }
        auto snap = [&] { std::wstring s = NvProfileRaw(t->id); for (auto& o : ops) s += Raw(o.root, o.path, o.name) + L"|"; GUID g = ActiveScheme(); for (auto& p : t->pow) { DWORD v = 0; PowerReadACValueIndex(nullptr, &g, &p.sub, &p.setting, &v); s += std::to_wstring(v) + L"|"; } return s; };
        std::wstring a = snap(); bool ap = ApplyTweak(*t); std::wstring mid = nvp ? NvProfileRaw(t->id) : L""; bool on = TweakIsApplied(*t); RevertTweak(*t); std::wstring b = snap(); bool good = ap && on && a == b;
        if (before) was++; good ? ok++ : bad++; out += Fmt(L"  %s %s%s%s\r\n", good ? L"PASS " : L"FAIL ", t->id.c_str(), (nvp ? L" [" + a + L" → " + mid + L" → " + b + L"]" : std::wstring(before ? L" [уже был включён]" : L"")).c_str(), good ? L"" : Fmt(L" применён=%d виден=%d вернулся=%d", ap, on, a == b).c_str());
    }
    DeleteFileW(ExpandEnv(L"%TEMP%\\fo_protest_backup.dat").c_str()); SetBackupPath(L"");
    out += Fmt(L"новых твиков %d: проверено %d, ошибок %d, недоступно на этом ПК %d, уже были включены %d; всего в программе %d\r\n", (int)nw.size(), ok, bad, na, was, (int)Tweaks().size());
    return !bad && dup.empty();
}
