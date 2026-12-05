// «Возможные проблемы»: что мешает компьютеру работать быстро и стабильно, и как это исправить
#include "app.h"
#include <setupapi.h>
#include <cfgmgr32.h>
#include <wininet.h>
#include <fstream>
#include <sstream>
#include <ctime>
#include <algorithm>
#include <powrprof.h>

#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "cfgmgr32.lib")
#pragma comment(lib, "wininet.lib")

static Tweak* FindTw(const wchar_t* id) { for (auto& t : Tweaks()) if (t.id == id) return &t; return nullptr; }

// проблема = не применён «правильный» твик; исправление = применить его (с обычным бэкапом)
static void FromTweak(std::vector<Problem>& out, const wchar_t* id, int level, const std::wstring& title, const std::wstring& desc) {
    Tweak* t = FindTw(id);
    if (!t || !t->available || TweakIsApplied(*t) || (t->desktopOnly && Sys().laptop)) return;
    Problem p; p.id = id; p.level = level; p.title = title; p.desc = desc; p.kind = FIX_TASK; p.fixLabel = L"Исправить"; p.reboot = t->reboot;
    std::wstring tid = id;
    p.fix = [tid](std::wstring& err) {
        for (auto& t : Tweaks()) if (t.id == tid) { bool ok = ApplyTweak(t); t.applied = TweakIsApplied(t); if (!ok) err = L"часть параметров не записалась (нет прав?)"; return ok; }
        err = L"твик не найден"; return false;
    };
    out.push_back(p);
}

bool SetMaxRefreshRate(std::wstring& err) {
    DEVMODEW cur{}; cur.dmSize = sizeof cur;
    if (!EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &cur)) { err = L"не удалось прочитать режим экрана"; return false; }
    DEVMODEW best = cur, m{}; m.dmSize = sizeof m;
    for (DWORD i = 0; EnumDisplaySettingsW(nullptr, i, &m); i++)
        if (m.dmPelsWidth == cur.dmPelsWidth && m.dmPelsHeight == cur.dmPelsHeight && m.dmBitsPerPel == cur.dmBitsPerPel && m.dmDisplayFrequency > best.dmDisplayFrequency) best = m;
    if (best.dmDisplayFrequency <= cur.dmDisplayFrequency) { err = L"при текущем разрешении более высокой частоты нет — проверьте кабель (DisplayPort/HDMI 2.0+) и драйвер"; return false; }
    best.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL | DM_DISPLAYFREQUENCY;
    LONG r = ChangeDisplaySettingsExW(nullptr, &best, nullptr, CDS_UPDATEREGISTRY, nullptr);
    if (r != DISP_CHANGE_SUCCESSFUL) { err = Fmt(L"Windows не приняла режим %u Гц (код %d)", best.dmDisplayFrequency, (int)r); return false; }
    Sys().monHz = (int)best.dmDisplayFrequency;
    return true;
}

static std::wstring ReadMultiSz(HKEY root, const wchar_t* path, const wchar_t* name, bool& exists) {
    wchar_t buf[2048]{}; DWORD sz = sizeof buf - 4;
    exists = RegGetValueW(root, path, name, RRF_RT_REG_MULTI_SZ, nullptr, buf, &sz) == ERROR_SUCCESS;
    return buf;
}

// устройства с ошибкой драйвера (жёлтый треугольник в диспетчере устройств)
static std::vector<std::wstring> BrokenDevices() {
    std::vector<std::wstring> r;
    HDEVINFO h = SetupDiGetClassDevsW(nullptr, nullptr, nullptr, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (h == INVALID_HANDLE_VALUE) return r;
    SP_DEVINFO_DATA d{ sizeof d };
    for (DWORD i = 0; SetupDiEnumDeviceInfo(h, i, &d); i++) {
        ULONG st = 0, prob = 0;
        if (CM_Get_DevNode_Status(&st, &prob, d.DevInst, 0) != CR_SUCCESS || !(st & DN_HAS_PROBLEM)) continue;
        if (prob == CM_PROB_DISABLED || prob == CM_PROB_HARDWARE_DISABLED || prob == CM_PROB_PHANTOM) continue;   // выключено намеренно
        wchar_t name[256]{};
        if (!SetupDiGetDeviceRegistryPropertyW(h, &d, SPDRP_FRIENDLYNAME, nullptr, (BYTE*)name, sizeof name - 2, nullptr))
            SetupDiGetDeviceRegistryPropertyW(h, &d, SPDRP_DEVICEDESC, nullptr, (BYTE*)name, sizeof name - 2, nullptr);
        r.push_back(*name ? name : L"Неизвестное устройство");
    }
    SetupDiDestroyDeviceInfoList(h);
    return r;
}

// драйвер видеокарты: название и дата
struct GpuDrv { std::wstring name; int ageDays = -1; };
static std::vector<GpuDrv> GpuDrivers() {
    std::vector<GpuDrv> r;
    const std::wstring DC = L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}";
    for (auto& k : RegSubkeys(HKEY_LOCAL_MACHINE, DC)) {
        if (k.size() != 4) continue;
        GpuDrv g; std::wstring date;
        if (!RegReadSz(HKEY_LOCAL_MACHINE, DC + L"\\" + k, L"DriverDesc", g.name)) continue;
        if (RegReadSz(HKEY_LOCAL_MACHINE, DC + L"\\" + k, L"DriverDate", date)) {   // «M-D-YYYY»
            int m = 0, d = 0, y = 0;
            if (swscanf_s(date.c_str(), L"%d-%d-%d", &m, &d, &y) == 3 && y > 2000) {
                std::tm tm{}; tm.tm_year = y - 1900; tm.tm_mon = m - 1; tm.tm_mday = d;
                time_t t = mktime(&tm); if (t > 0) g.ageDays = (int)((time(nullptr) - t) / 86400);
            }
        }
        r.push_back(g);
    }
    return r;
}

// одна вызов PowerShell на несколько медленных проверок
struct PsInfo { std::wstring tcp, rtp; std::vector<std::wstring> badDisks; };
static PsInfo PowerShellChecks() {
    PsInfo r; std::wstring o;
    RunHidden(L"powershell.exe -NoProfile -ExecutionPolicy Bypass -Command \""
              L"try{ 'TCP=' + (Get-NetTCPSetting -SettingName Internet -ErrorAction Stop).AutoTuningLevelLocal }catch{};"
              L"try{ 'RTP=' + (Get-MpComputerStatus -ErrorAction Stop).RealTimeProtectionEnabled }catch{};"
              L"try{ Get-PhysicalDisk -ErrorAction Stop | Where-Object { $_.HealthStatus -ne 'Healthy' } | ForEach-Object { 'DISK=' + $_.FriendlyName + ' (' + $_.HealthStatus + ')' } }catch{}\"",
              &o, 60000);
    std::wstringstream ss(o); std::wstring l;
    while (std::getline(ss, l)) {
        while (!l.empty() && (l.back() == L'\r' || l.back() == L' ')) l.pop_back();
        if (l.rfind(L"TCP=", 0) == 0) r.tcp = l.substr(4);
        else if (l.rfind(L"RTP=", 0) == 0) r.rtp = l.substr(4);
        else if (l.rfind(L"DISK=", 0) == 0) r.badDisks.push_back(l.substr(5));
    }
    return r;
}

static int HostsEntries() {
    std::ifstream f(ExpandEnv(L"%WINDIR%\\System32\\drivers\\etc\\hosts"));
    std::string l; int n = 0;
    while (std::getline(f, l)) {
        size_t a = l.find_first_not_of(" \t\r"); if (a == std::string::npos || l[a] == '#') continue;
        if (l.find("localhost") != std::string::npos) continue;
        n++;
    }
    return n;
}

static bool Reboot(std::wstring& err) { if (ScheduleShutdown(1, true)) return true; err = L"не удалось запланировать перезагрузку"; return false; }

std::vector<Problem> DetectProblems() {
    std::vector<Problem> out;
    auto& s = Sys();
    auto add = [&](const wchar_t* id, int level, const std::wstring& title, const std::wstring& desc) -> Problem& {
        Problem p; p.id = id; p.level = level; p.title = title; p.desc = desc; out.push_back(p); return out.back();
    };

    // --- экран и железо
    if (s.monMaxHz > s.monHz && s.monHz > 0) {
        auto& p = add(L"monitor.hz", 2, Fmt(L"Монитор работает на %d Гц вместо %d Гц", s.monHz, s.monMaxHz),
                      L"Вы видите меньше кадров, чем может показать монитор, — картинка менее плавная, а в играх выше задержка. Частоту можно поднять одним нажатием.");
        p.kind = FIX_TASK; p.fixLabel = Fmt(L"Включить %d Гц", s.monMaxHz); p.fix = SetMaxRefreshRate;
    }
    bool ddr4 = s.ramType == L"DDR4", ddr5 = s.ramType == L"DDR5";
    if (s.ramSpeed && ((ddr4 && s.ramSpeed <= 2666) || (ddr5 && s.ramSpeed <= 4800)) && !s.laptop)
        add(L"ram.xmp", 2, Fmt(L"Память работает на %d МТ/с — похоже, XMP/EXPO выключен", s.ramSpeed),
            L"Включается только в BIOS: раздел Ai Tweaker / OC / Extreme Tweaker → XMP (Intel) или EXPO/DOCP (AMD) → Profile 1. Даёт +10–20% FPS в играх, которые упираются в процессор. Программа сама это изменить не может.");
    if (s.ramModules == 1 && !s.laptop)
        add(L"ram.single", 1, L"Одна планка оперативной памяти",
            L"Память работает в одноканальном режиме. Вторая такая же планка (в слот через один, обычно A2 + B2) заметно поднимает минимальный FPS. Это вопрос железа, а не настройки.");
    if (s.onBattery)
        add(L"power.battery", 1, L"Ноутбук работает от батареи", L"Windows и видеокарта ограничивают производительность, чтобы сберечь заряд. Для игр подключите зарядку.");

    for (auto& g : GpuDrivers()) {
        std::wstring low = g.name; for (auto& c : low) c = towlower(c);
        if (low.find(L"basic display") != std::wstring::npos || low.find(L"базовый видеоадаптер") != std::wstring::npos) {
            auto& p = add(L"gpu.nodriver", 2, L"Не установлен драйвер видеокарты",
                          L"Работает стандартный видеоадаптер Microsoft: нет аппаратного ускорения, игры либо не запустятся, либо будут работать очень медленно. Установите драйвер с сайта производителя видеокарты.");
            p.kind = FIX_OPEN; p.fixLabel = L"Где скачать"; p.target = L"https://www.nvidia.com/ru-ru/drivers/";
        } else if (g.ageDays > 365) {
            const wchar_t* url = low.find(L"nvidia") != std::wstring::npos ? L"https://www.nvidia.com/ru-ru/drivers/"
                               : low.find(L"amd") != std::wstring::npos || low.find(L"radeon") != std::wstring::npos ? L"https://www.amd.com/en/support/download/drivers.html"
                               : low.find(L"intel") != std::wstring::npos ? L"https://www.intel.com/content/www/us/en/download-center/home.html" : nullptr;
            if (!url) continue;
            auto& p = add(L"gpu.old", 1, Fmt(L"Драйвер видеокарты старше %d мес.", g.ageDays / 30),
                          g.name + L": новые драйверы исправляют вылеты и часто ускоряют свежие игры. Скачайте драйвер с официального сайта.");
            p.kind = FIX_OPEN; p.fixLabel = L"Открыть сайт"; p.target = url;
        }
    }
    {
        auto bad = BrokenDevices();
        if (!bad.empty()) {
            std::wstring names; for (size_t i = 0; i < bad.size() && i < 3; i++) names += (i ? L", " : L"") + bad[i];
            if (bad.size() > 3) names += Fmt(L" и ещё %d", (int)bad.size() - 3);
            auto& p = add(L"dev.errors", 2, Fmt(L"Устройства с ошибкой драйвера: %d", (int)bad.size()),
                          names + L". Такое устройство не работает или работает неправильно. Откройте диспетчер устройств (жёлтый треугольник) и обновите или переустановите драйвер.");
            p.kind = FIX_OPEN; p.fixLabel = L"Диспетчер устройств"; p.target = L"devmgmt.msc";
        }
    }

    // --- диск и память
    if (s.diskTotal) {
        uint64_t pct = s.diskFree * 100 / s.diskTotal;
        if (pct < 10 || s.diskFree < (15ull << 30)) {
            auto& p = add(L"disk.low", pct < 5 ? 2 : 1, L"Мало места на системном диске: свободно " + FormatSize(s.diskFree),
                          L"Когда на диске C: меньше 10–15 ГБ, Windows тормозит, обновления не ставятся, а игры могут вылетать при записи кэша. Начните с очистки.");
            p.kind = FIX_PAGE; p.fixLabel = L"К очистке"; p.target = L"clean";
        }
    }
    {
        bool ex = false; std::wstring pf = ReadMultiSz(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Memory Management", L"PagingFiles", ex);
        if (ex && pf.empty()) {
            auto& p = add(L"mem.pagefile", 2, L"Файл подкачки выключен",
                          L"Многие «твик-паки» его отключают, но без него игры и браузер вылетают, когда заканчивается память, даже при 16–32 ГБ. Вернём автоматический размер (как в Windows по умолчанию). Нужна перезагрузка.");
            p.kind = FIX_TASK; p.fixLabel = L"Включить"; p.reboot = true;
            p.fix = [](std::wstring& err) {
                const wchar_t v[] = L"?:\\pagefile.sys\0";
                HKEY k; if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Memory Management", 0, KEY_SET_VALUE, &k) != ERROR_SUCCESS) { err = L"нет доступа"; return false; }
                LONG e = RegSetValueExW(k, L"PagingFiles", 0, REG_MULTI_SZ, (const BYTE*)v, sizeof v); RegCloseKey(k);
                if (e != ERROR_SUCCESS) { err = L"не удалось записать"; return false; }
                return true;
            };
        }
    }

    // --- последствия неудачных твиков
    {
        DWORD kq = 0, mq = 0;
        bool kb = RegReadDword(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\kbdclass\\Parameters", L"KeyboardDataQueueSize", kq) && kq < 50;
        bool ms = RegReadDword(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\mouclass\\Parameters", L"MouseDataQueueSize", mq) && mq < 50;
        bool junk = RegKeyExists(HKEY_CURRENT_USER, L"Control PanelKeyboard") || RegKeyExists(HKEY_CURRENT_USER, L"Keyboard LayoutToggle");
        if (kb || ms || junk) {
            auto& p = add(L"input.queue", 2, kb || ms ? L"Слишком маленький буфер клавиатуры или мыши" : L"Остатки неудачного сброса ввода (FullOptimizer 2.5)",
                          kb || ms ? Fmt(L"Сейчас клавиатура — %u, мышь — %u (стандарт Windows — 100). При малом буфере нажатия теряются или срабатывают не те клавиши. Вернём стандартные значения ввода. Нужна перезагрузка.", kq, mq)
                                   : L"Версия 2.5 записывала настройки ввода не туда. Уберём лишние ключи и вернём стандартные настройки клавиатуры.");
            p.kind = FIX_TASK; p.fixLabel = L"Исправить"; p.reboot = kb || ms;
            p.fix = [](std::wstring&) { ResetInputDefaults(); return true; };
        }
    }
    if (RegKeyExists(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Image File Execution Options\\csrss.exe\\PerfOptions") && !BackupHas(L"T", L"exp.csrss")) {
        auto& p = add(L"input.csrss", 1, L"Изменён приоритет системного процесса csrss.exe",
                      L"Так делают некоторые твик-паки «для отзывчивости мыши». Реальной пользы нет, а на части систем это даёт подёргивания. Вернём как в Windows. Нужна перезагрузка.");
        p.kind = FIX_TASK; p.fixLabel = L"Вернуть"; p.reboot = true;
        p.fix = [](std::wstring& err) {
            LONG e = RegDeleteTreeW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Image File Execution Options\\csrss.exe\\PerfOptions");
            if (e != ERROR_SUCCESS && e != ERROR_FILE_NOT_FOUND) { err = L"нет доступа"; return false; }
            return true;
        };
    }
    FromTweak(out, L"exp.hpet", 2, L"Принудительно включён таймер HPET (useplatformclock)",
              L"Старый «совет» из твик-паков: на современных процессорах он увеличивает задержку и снижает FPS. Удалим параметр — Windows сама выберет таймер. Нужна перезагрузка.");

    // --- Windows и игры
    {
        GUID act = ActiveScheme();
        static const GUID SAVER = { 0xa1841308, 0x3541, 0x4fab, { 0xbc, 0x81, 0xf7, 0x15, 0x56, 0xf2, 0x0b, 0x4a } };
        if (IsEqualGUID(act, SAVER)) {
            auto& p = add(L"power.saver", 2, L"Включена схема питания «Экономия энергии»",
                          L"Процессор и диски работают на пониженной частоте — всё медленнее, особенно игры. Переключим на «Сбалансированную».");
            p.kind = FIX_TASK; p.fixLabel = L"Переключить";
            p.fix = [](std::wstring& err) {
                static const GUID BAL = { 0x381b4222, 0xf694, 0x41f0, { 0x96, 0x85, 0xff, 0x5b, 0xb2, 0x60, 0xdf, 0x2e } };
                if (PowerSetActiveScheme(nullptr, &BAL) != ERROR_SUCCESS) { err = L"не удалось сменить схему"; return false; }
                return true;
            };
        }
    }
    FromTweak(out, L"games.dvr", 1, L"Xbox Game Bar записывает игры в фоне",
              L"Фоновая запись (Game DVR) постоянно держит кодирование видео наготове и отнимает несколько процентов FPS. Сама Game Bar по Win+G останется.");
    FromTweak(out, L"games.mode", 1, L"Игровой режим Windows выключен",
              L"В игровом режиме Windows откладывает обновления и фоновые задачи, пока вы играете.");
    FromTweak(out, L"input.sticky", 1, L"Залипание клавиш может включиться посреди игры",
              L"Если 5 раз нажать Shift, Windows сворачивает игру с вопросом о залипании клавиш. Отключим это сочетание.");
    {
        DWORD start = 0;
        if (RegReadDword(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\wuauserv", L"Start", start) && start == 4) {
            auto& p = add(L"wu.disabled", 1, L"Служба обновлений Windows отключена",
                          L"Без обновлений не приходят исправления безопасности, новые драйверы и поддержка новых игр (DirectX, античиты). Вернём обычный запуск службы — когда ставить обновления, решаете вы.");
            p.kind = FIX_TASK; p.fixLabel = L"Включить"; p.confirm = true;
            p.fix = [](std::wstring& err) { if (RunHidden(L"sc.exe config wuauserv start= demand") != 0) { err = L"не удалось изменить службу"; return false; } return true; };
        }
    }
    {
        bool pend = RegKeyExists(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\WindowsUpdate\\Auto Update\\RebootRequired") ||
                    RegKeyExists(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Component Based Servicing\\RebootPending");
        ULONGLONG days = GetTickCount64() / 86400000ull;
        if (pend || days >= 7) {
            auto& p = add(L"reboot", 1, pend ? L"Windows ждёт перезагрузки" : Fmt(L"Компьютер не перезагружался %d дн.", (int)days),
                          pend ? L"Обновления установлены не до конца: пока нет перезагрузки, часть системных файлов старая, а Windows может тормозить."
                               : L"«Завершение работы» при включённом быстром запуске не обнуляет систему. Перезагрузка очищает память драйверов и фоновых служб.");
            p.kind = FIX_TASK; p.fixLabel = L"Перезагрузить"; p.confirm = true; p.fix = Reboot;
        }
    }
    {
        int on = 0; for (auto& it : EnumStartup()) if (it.enabled) on++;
        if (on >= 10) {
            auto& p = add(L"startup.many", 1, Fmt(L"В автозагрузке %d программ", on),
                          L"Каждая из них запускается вместе с Windows и работает в фоне: дольше включение, меньше свободной памяти. Отключите ненужные.");
            p.kind = FIX_PAGE; p.fixLabel = L"Открыть"; p.target = L"startup";
        }
    }
    {
        auto fi = FortniteScan();
        if (fi.iniFound && !fi.perfMode) {
            auto& p = add(L"fortnite.dx", 1, L"Fortnite работает на " + fi.mode,
                          L"Режим производительности — облегчённый рендер от Epic для соревновательной игры, обычно даёт в 2–3 раза больше FPS.");
            p.kind = FIX_PAGE; p.fixLabel = L"Fortnite буст"; p.target = L"fortnite";
        }
    }

    // --- интернет и безопасность
    {
        auto conns = ActiveConnections();
        const NetConn* c = nullptr; for (auto& x : conns) if (!x.virt) { c = &x; break; }
        if (!c && !conns.empty()) c = &conns[0];
        if (!c) add(L"net.none", 2, L"Нет подключения к интернету", L"Не найден сетевой адаптер со шлюзом. Проверьте кабель или Wi‑Fi.");
        else if (c->wifi)
            add(L"net.wifi", 1, L"Интернет по Wi‑Fi",
                L"Wi‑Fi даёт скачки пинга из-за помех и соседних сетей. Для игр стабильнее кабель. Если кабель невозможен — ставьте ПК ближе к роутеру и используйте диапазон 5 ГГц.");
        else if (c->ethernet && c->speed && c->speed <= 100000000ull)
            add(L"net.100m", c->speed <= 10000000ull ? 2 : 1, Fmt(L"Сетевая карта подключена на %d Мбит/с", (int)(c->speed / 1000000)),
                L"Обычно должно быть 1000 Мбит/с. Причина почти всегда в кабеле (повреждён или 4-жильный) или порте роутера. Если тариф больше 100 Мбит/с — вы его не получаете.");
    }
    {
        DWORD pe = 0;
        if (RegReadDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings", L"ProxyEnable", pe) && pe == 1) {
            std::wstring srv; RegReadSz(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings", L"ProxyServer", srv);
            auto& p = add(L"net.proxy", 1, L"Включён прокси-сервер" + (srv.empty() ? L"" : L": " + srv),
                          L"Весь трафик браузера идёт через посредника — это замедляет сайты. Если вы не ставили прокси сами (рабочая сеть, VPN-программа), его могла включить реклама или вредоносная программа.");
            p.kind = FIX_TASK; p.fixLabel = L"Выключить"; p.confirm = true;
            p.fix = [](std::wstring& err) {
                if (!RegWriteDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings", L"ProxyEnable", 0)) { err = L"не удалось записать"; return false; }
                InternetSetOptionW(nullptr, INTERNET_OPTION_SETTINGS_CHANGED, nullptr, 0);
                InternetSetOptionW(nullptr, INTERNET_OPTION_REFRESH, nullptr, 0);
                return true;
            };
        }
    }
    if (int h = HostsEntries()) {
        auto& p = add(L"net.hosts", 1, Fmt(L"В файле hosts есть записи: %d", h),
                      L"Hosts может блокировать сайты, обновления или игровые серверы. Если вы (или блокировщик рекламы) не добавляли эти строки сами — посмотрите, что там.");
        p.kind = FIX_OPEN; p.fixLabel = L"Открыть hosts"; p.target = L"notepad.exe|" + ExpandEnv(L"%WINDIR%\\System32\\drivers\\etc\\hosts");
    }
    PsInfo ps = PowerShellChecks();
    if (!ps.tcp.empty() && !IEq(ps.tcp, L"Normal")) {
        auto& p = add(L"net.autotuning", 2, L"Автонастройка окна TCP: " + ps.tcp,
                      L"Так делают некоторые «ускорители интернета», но в итоге скачивание упирается в 5–50 Мбит/с даже на быстром тарифе. Вернём значение Windows по умолчанию (Normal).");
        p.kind = FIX_TASK; p.fixLabel = L"Исправить";
        p.fix = [](std::wstring& err) { if (RunHidden(L"netsh.exe int tcp set global autotuninglevel=normal") != 0) { err = L"netsh вернул ошибку"; return false; } return true; };
    }
    if (IEq(ps.rtp, L"False")) {
        auto& p = add(L"sec.defender", 1, L"Защита в реальном времени выключена",
                      L"Защитник Windows не проверяет файлы при запуске. Если у вас нет другого антивируса, включите её в «Безопасность Windows».");
        p.kind = FIX_OPEN; p.fixLabel = L"Открыть"; p.target = L"windowsdefender://threat";
    }
    for (auto& d : ps.badDisks)
        add(L"disk.health", 2, L"Диск сообщает о неисправности: " + d,
            L"Сам диск предупреждает о проблемах (SMART). Срочно сделайте копию важных файлов на другой носитель и проверьте диск программой производителя или CrystalDiskInfo.");

    std::stable_sort(out.begin(), out.end(), [](const Problem& a, const Problem& b) { return a.level > b.level; });
    return out;
}
