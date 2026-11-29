#include "app.h"
#include <cwctype>

static std::vector<Pkg> g_pkgs;
std::vector<Pkg>& Packages() { return g_pkgs; }

static const wchar_t* GROUPS[] = {
    L"Игры и лаунчеры", L"Браузеры", L"Общение", L"Музыка и видео", L"Запись и стриминг", L"Графика и монтаж", L"Утилиты",
    L"Файлы и облака", L"Безопасность и удаление", L"Сеть, VPN и удалёнка", L"Для геймера", L"Офис и документы", L"Разработка", L"Библиотеки для игр",
};
const wchar_t* PkgGroupName(int g) { return GROUPS[g]; }
int PkgGroupCount() { return (int)(sizeof GROUPS / sizeof GROUPS[0]); }

void InitPackages() {
    g_pkgs.clear(); g_pkgs.reserve(200);
    int g = 0;
    auto P = [&](const wchar_t* id, const wchar_t* name, const wchar_t* desc) { Pkg p; p.id = id; p.name = name; p.desc = desc; p.group = g; g_pkgs.push_back(p); };

    g = 0; // игры
    P(L"Valve.Steam", L"Steam", L"Магазин и лаунчер игр Valve");
    P(L"EpicGames.EpicGamesLauncher", L"Epic Games Launcher", L"Fortnite и бесплатные игры каждую неделю");
    P(L"ElectronicArts.EADesktop", L"EA app", L"Battlefield, EA FC, Apex Legends");
    P(L"Ubisoft.Connect", L"Ubisoft Connect", L"Rainbow Six, Assassin's Creed");
    P(L"Blizzard.BattleNet", L"Battle.net", L"Overwatch 2, Diablo, WoW, Call of Duty");
    P(L"GOG.Galaxy", L"GOG Galaxy", L"Игры без DRM от GOG");
    P(L"Amazon.Games", L"Amazon Games", L"Бесплатные игры Prime Gaming");
    P(L"ItchIo.Itch", L"itch.io", L"Инди-игры от независимых разработчиков");
    P(L"Wargaming.GameCenter", L"Wargaming Game Center", L"World of Tanks, World of Warships");
    P(L"RiotGames.Valorant.EU", L"VALORANT", L"Тактический шутер Riot Games");
    P(L"RiotGames.LeagueOfLegends.EUW", L"League of Legends", L"MOBA от Riot Games");
    P(L"Roblox.Roblox", L"Roblox", L"Roblox Player");
    P(L"Mojang.MinecraftLauncher", L"Minecraft Launcher", L"Официальный лаунчер Minecraft");
    P(L"PrismLauncher.PrismLauncher", L"Prism Launcher", L"Лаунчер Minecraft со сборками модов");
    P(L"Playnite.Playnite", L"Playnite", L"Все библиотеки игр в одном лаунчере");
    P(L"HeroicGamesLauncher.HeroicGamesLauncher", L"Heroic Games Launcher", L"Лёгкая замена Epic и GOG");
    P(L"Libretro.RetroArch", L"RetroArch", L"Эмулятор ретро-консолей");
    P(L"PCSX2Team.PCSX2", L"PCSX2", L"Эмулятор PlayStation 2");

    g = 1; // браузеры
    P(L"Google.Chrome", L"Google Chrome", L"Браузер Google");
    P(L"Mozilla.Firefox", L"Firefox", L"Браузер Mozilla");
    P(L"Brave.Brave", L"Brave", L"Встроенная блокировка рекламы");
    P(L"Opera.OperaGX", L"Opera GX", L"Игровой браузер с лимитом RAM и CPU");
    P(L"Opera.Opera", L"Opera", L"Браузер со встроенным VPN");
    P(L"Vivaldi.Vivaldi", L"Vivaldi", L"Гибко настраиваемый браузер");
    P(L"Zen-Team.Zen-Browser", L"Zen Browser", L"Красивый браузер на базе Firefox");
    P(L"LibreWolf.LibreWolf", L"LibreWolf", L"Firefox без телеметрии");
    P(L"Mozilla.Firefox.ESR", L"Firefox ESR", L"Firefox с долгой поддержкой");
    P(L"TorProject.TorBrowser", L"Tor Browser", L"Анонимный браузер");

    g = 2; // общение
    P(L"Discord.Discord", L"Discord", L"Голосовой чат для игр");
    P(L"Telegram.TelegramDesktop", L"Telegram", L"Мессенджер");
    P(L"Telegram.Unigram", L"Unigram", L"Telegram в стиле Windows 11");
    P(L"WhatsApp.WhatsApp", L"WhatsApp", L"Мессенджер WhatsApp");
    P(L"Viber.Viber", L"Viber", L"Мессенджер и звонки");
    P(L"OpenWhisperSystems.Signal", L"Signal", L"Защищённый мессенджер");
    P(L"TeamSpeakSystems.TeamSpeakClient", L"TeamSpeak", L"Голосовая связь для кланов");
    P(L"Mumble.Mumble.Client", L"Mumble", L"Голосовой чат с низкой задержкой");
    P(L"Zoom.Zoom", L"Zoom", L"Видеозвонки и конференции");
    P(L"Microsoft.Teams", L"Microsoft Teams", L"Работа и учёба");
    P(L"SlackTechnologies.Slack", L"Slack", L"Рабочий мессенджер");
    P(L"Element.Element", L"Element", L"Мессенджер на протоколе Matrix");
    P(L"Mozilla.Thunderbird", L"Thunderbird", L"Почтовый клиент");
    P(L"Proton.ProtonMail", L"Proton Mail", L"Зашифрованная почта");

    g = 3; // музыка и видео
    P(L"VideoLAN.VLC", L"VLC", L"Плеер, открывающий любые видео");
    P(L"Daum.PotPlayer", L"PotPlayer", L"Мощный видеоплеер");
    P(L"MPC-BE.MPC-BE", L"MPC-BE", L"Классический лёгкий плеер");
    P(L"mpv.net", L"mpv.net", L"Минималистичный плеер mpv");
    P(L"CodecGuide.K-LiteCodecPack.Standard", L"K-Lite Codec Pack", L"Кодеки для всех форматов");
    P(L"AIMP.AIMP", L"AIMP", L"Музыкальный плеер");
    P(L"PeterPawlowski.foobar2000", L"foobar2000", L"Аудиоплеер для меломанов");
    P(L"Audacious.Audacious", L"Audacious", L"Лёгкий аудиоплеер");
    P(L"Stremio.Stremio", L"Stremio", L"Фильмы и сериалы в одном месте");
    P(L"Plex.Plex", L"Plex", L"Домашний медиацентр");
    P(L"Jellyfin.JellyfinMediaPlayer", L"Jellyfin Player", L"Плеер для сервера Jellyfin");

    g = 4; // запись и стриминг
    P(L"OBSProject.OBSStudio", L"OBS Studio", L"Стримы и запись экрана");
    P(L"Streamlabs.Streamlabs", L"Streamlabs", L"Стриминг с оверлеями и донатами");
    P(L"Medal.TV", L"Medal", L"Клипы лучших игровых моментов");
    P(L"Nvidia.Broadcast", L"NVIDIA Broadcast", L"ИИ-шумоподавление (видеокарты RTX)");
    P(L"ShareX.ShareX", L"ShareX", L"Скриншоты, запись экрана и GIF");
    P(L"Greenshot.Greenshot", L"Greenshot", L"Скриншоты с пометками");
    P(L"Skillbrains.Lightshot", L"Lightshot", L"Быстрые скриншоты по PrintScreen");
    P(L"VB-Audio.Voicemeeter", L"Voicemeeter", L"Виртуальный микшер звука");
    P(L"Audacity.Audacity", L"Audacity", L"Запись и обработка звука");

    g = 5; // графика и монтаж
    P(L"GIMP.GIMP.3", L"GIMP", L"Бесплатный аналог Photoshop");
    P(L"KDE.Krita", L"Krita", L"Рисование и цифровая живопись");
    P(L"dotPDN.PaintDotNet", L"Paint.NET", L"Простой редактор изображений");
    P(L"Inkscape.Inkscape", L"Inkscape", L"Векторная графика");
    P(L"BlenderFoundation.Blender", L"Blender", L"3D-моделирование и анимация");
    P(L"Meltytech.Shotcut", L"Shotcut", L"Монтаж видео");
    P(L"KDE.Kdenlive", L"Kdenlive", L"Монтаж видео");
    P(L"HandBrake.HandBrake", L"HandBrake", L"Сжатие и конвертация видео");
    P(L"Upscayl.Upscayl", L"Upscayl", L"ИИ-увеличение картинок");
    P(L"XnSoft.XnViewMP", L"XnView MP", L"Просмотр и пакетная обработка фото");
    P(L"DuongDieuPhap.ImageGlass", L"ImageGlass", L"Быстрый просмотрщик картинок");
    P(L"IrfanSkiljan.IrfanView", L"IrfanView", L"Классический просмотрщик");

    g = 6; // утилиты
    P(L"7zip.7zip", L"7-Zip", L"Архиватор: zip, rar, 7z");
    P(L"M2Team.NanaZip", L"NanaZip", L"7-Zip в стиле Windows 11");
    P(L"RARLab.WinRAR", L"WinRAR", L"Архиватор RAR");
    P(L"Bandisoft.Bandizip", L"Bandizip", L"Быстрый архиватор");
    P(L"Notepad++.Notepad++", L"Notepad++", L"Продвинутый блокнот");
    P(L"voidtools.Everything", L"Everything", L"Мгновенный поиск файлов");
    P(L"Microsoft.PowerToys", L"PowerToys", L"Утилиты от Microsoft");
    P(L"Flow-Launcher.Flow-Launcher", L"Flow Launcher", L"Быстрый запуск программ с клавиатуры");
    P(L"AutoHotkey.AutoHotkey", L"AutoHotkey", L"Макросы и горячие клавиши");
    P(L"Ditto.Ditto", L"Ditto", L"Расширенный буфер обмена");
    P(L"File-New-Project.EarTrumpet", L"EarTrumpet", L"Громкость каждого приложения в трее");
    P(L"CharlesMilette.TranslucentTB", L"TranslucentTB", L"Прозрачная панель задач");
    P(L"xanderfrangos.twinkletray", L"Twinkle Tray", L"Яркость мониторов из трея");
    P(L"Microsoft.WindowsTerminal", L"Windows Terminal", L"Современная командная строка");
    P(L"Microsoft.PowerShell", L"PowerShell 7", L"Новая версия PowerShell");
    P(L"WinMerge.WinMerge", L"WinMerge", L"Сравнение файлов и папок");

    g = 7; // файлы и облака
    P(L"FilesCommunity.Files", L"Files", L"Современный файловый менеджер");
    P(L"AntibodySoftware.WizTree", L"WizTree", L"Что занимает место на диске");
    P(L"JAMSoftware.TreeSize.Free", L"TreeSize Free", L"Размеры папок деревом");
    P(L"qBittorrent.qBittorrent", L"qBittorrent", L"Торрент-клиент без рекламы");
    P(L"Google.GoogleDrive", L"Google Drive", L"Облако Google");
    P(L"Dropbox.Dropbox", L"Dropbox", L"Облачное хранилище");
    P(L"Yandex.Disk", L"Яндекс Диск", L"Облако Яндекса");
    P(L"TimKosse.FileZilla.Client", L"FileZilla", L"FTP-клиент");
    P(L"WinSCP.WinSCP", L"WinSCP", L"SFTP и FTP для Windows");
    P(L"PuTTY.PuTTY", L"PuTTY", L"SSH-клиент");
    P(L"Rufus.Rufus", L"Rufus", L"Загрузочная флешка Windows");
    P(L"Ventoy.Ventoy", L"Ventoy", L"Мультизагрузочная флешка");

    g = 8; // безопасность и удаление
    P(L"Malwarebytes.Malwarebytes", L"Malwarebytes", L"Проверка на вирусы и рекламное ПО");
    P(L"Bitwarden.Bitwarden", L"Bitwarden", L"Менеджер паролей");
    P(L"KeePassXCTeam.KeePassXC", L"KeePassXC", L"Офлайн-менеджер паролей");
    P(L"Proton.ProtonPass", L"Proton Pass", L"Менеджер паролей Proton");
    P(L"RevoUninstaller.RevoUninstaller", L"Revo Uninstaller", L"Удаление программ с хвостами");
    P(L"Klocman.BulkCrapUninstaller", L"Bulk Crap Uninstaller", L"Массовое удаление программ");
    P(L"BleachBit.BleachBit", L"BleachBit", L"Глубокая очистка мусора");
    P(L"Microsoft.Sysinternals.Autoruns", L"Autoruns", L"Вся автозагрузка Windows (Sysinternals)");
    P(L"Microsoft.Sysinternals.ProcessExplorer", L"Process Explorer", L"Продвинутый диспетчер задач");

    g = 9; // сеть
    P(L"AnyDesk.AnyDesk", L"AnyDesk", L"Удалённый доступ");
    P(L"RustDesk.RustDesk", L"RustDesk", L"Открытый аналог AnyDesk");
    P(L"TeamViewer.TeamViewer", L"TeamViewer", L"Удалённая помощь");
    P(L"Parsec.Parsec", L"Parsec", L"Игры на чужом ПК с низкой задержкой");
    P(L"Famatech.RadminVPN", L"Radmin VPN", L"Локальная сеть для игр с друзьями");
    P(L"ZeroTier.ZeroTierOne", L"ZeroTier", L"Виртуальная локальная сеть");
    P(L"LogMeIn.Hamachi", L"Hamachi", L"Классическая «локалка» через интернет");
    P(L"Tailscale.Tailscale", L"Tailscale", L"Своя сеть через WireGuard");
    P(L"MullvadVPN.MullvadVPN", L"Mullvad VPN", L"VPN без регистрации");
    P(L"Proton.ProtonVPN", L"Proton VPN", L"VPN с бесплатным тарифом");
    P(L"WireGuard.WireGuard", L"WireGuard", L"Клиент протокола WireGuard");

    g = 10; // для геймера
    P(L"Guru3D.Afterburner", L"MSI Afterburner", L"FPS и температуры поверх игры");
    P(L"Guru3D.RTSS", L"RivaTuner Statistics Server", L"Лимит FPS и оверлей");
    P(L"CXWorld.CapFrameX", L"CapFrameX", L"Точный замер FPS и 1% low");
    P(L"REALiX.HWiNFO", L"HWiNFO", L"Все датчики и троттлинг");
    P(L"CPUID.HWMonitor", L"HWMonitor", L"Температуры и напряжения");
    P(L"CPUID.CPU-Z", L"CPU-Z", L"Процессор и частота памяти");
    P(L"TechPowerUp.GPU-Z", L"GPU-Z", L"Подробно о видеокарте");
    P(L"CrystalDewWorld.CrystalDiskInfo", L"CrystalDiskInfo", L"Здоровье SSD и HDD");
    P(L"CrystalDewWorld.CrystalDiskMark", L"CrystalDiskMark", L"Тест скорости диска");
    P(L"Rem0o.FanControl", L"Fan Control", L"Гибкая настройка вентиляторов");
    P(L"BitSum.ProcessLasso", L"Process Lasso", L"Приоритеты и ядра для программ");
    P(L"Resplendence.LatencyMon", L"LatencyMon", L"Поиск причин заиканий звука и фризов");
    P(L"Wagnardsoft.DisplayDriverUninstaller", L"DDU", L"Чистое удаление драйвера видеокарты");
    P(L"TechPowerUp.NVCleanstall", L"NVCleanstall", L"Драйвер NVIDIA без лишнего");
    P(L"Nvidia.NVIDIAApp", L"NVIDIA App", L"Драйверы NVIDIA, оверлей, запись");
    P(L"Logitech.GHUB", L"Logitech G HUB", L"Мыши и гарнитуры Logitech G");
    P(L"Logitech.OptionsPlus", L"Logi Options+", L"Мыши и клавиатуры Logitech MX");
    P(L"RazerInc.RazerInstaller", L"Razer Synapse", L"Периферия Razer");
    P(L"SteelSeries.GG", L"SteelSeries GG", L"Периферия SteelSeries");
    P(L"Corsair.iCUE.5", L"Corsair iCUE", L"Периферия и подсветка Corsair");
    P(L"HyperX.NGENUITY", L"HyperX NGENUITY", L"Периферия HyperX");
    P(L"CalcProgrammer1.OpenRGB", L"OpenRGB", L"Подсветка всех устройств в одной программе");

    g = 11; // офис
    P(L"TheDocumentFoundation.LibreOffice", L"LibreOffice", L"Бесплатный офис");
    P(L"ONLYOFFICE.DesktopEditors", L"ONLYOFFICE", L"Офис, совместимый с Word и Excel");
    P(L"Adobe.Acrobat.Reader.64-bit", L"Adobe Acrobat Reader", L"Просмотр и подпись PDF");
    P(L"SumatraPDF.SumatraPDF", L"SumatraPDF", L"Лёгкая читалка PDF и книг");
    P(L"PDFsam.PDFsam", L"PDFsam", L"Склейка и разрезание PDF");
    P(L"Calibre.Calibre", L"Calibre", L"Библиотека электронных книг");
    P(L"Obsidian.Obsidian", L"Obsidian", L"Заметки и база знаний");
    P(L"Notion.Notion", L"Notion", L"Заметки, задачи и документы");

    g = 12; // разработка
    P(L"Microsoft.VisualStudioCode", L"Visual Studio Code", L"Редактор кода");
    P(L"Git.Git", L"Git", L"Система контроля версий");
    P(L"GitHub.GitHubDesktop", L"GitHub Desktop", L"Git с понятным интерфейсом");
    P(L"Python.Python.3.13", L"Python 3.13", L"Язык программирования Python");
    P(L"OpenJS.NodeJS.LTS", L"Node.js LTS", L"JavaScript вне браузера");
    P(L"EclipseAdoptium.Temurin.21.JDK", L"Java 21 (Temurin)", L"Java для Minecraft-модов и разработки");
    P(L"JetBrains.Toolbox", L"JetBrains Toolbox", L"Установка IDE от JetBrains");
    P(L"Docker.DockerDesktop", L"Docker Desktop", L"Контейнеры");

    g = 13; // библиотеки
    P(L"Microsoft.VCRedist.2015+.x64", L"Visual C++ 2015–2022", L"Нужен почти всем играм");
    P(L"Microsoft.VCRedist.2013.x64", L"Visual C++ 2013", L"Для игр 2013–2016 годов");
    P(L"Microsoft.VCRedist.2010.x64", L"Visual C++ 2010", L"Для старых игр");
    P(L"Microsoft.DirectX", L"DirectX Runtime", L"Старые DLL DirectX 9–11");
    P(L"Microsoft.DotNet.DesktopRuntime.8", L".NET Desktop Runtime 8", L"Для программ на .NET");
    P(L"Microsoft.DotNet.DesktopRuntime.9", L".NET Desktop Runtime 9", L"Новая версия .NET");
    P(L"Microsoft.DotNet.Framework.DeveloperPack_4", L".NET Framework 4.8", L"Для старых программ и лаунчеров");
    P(L"Oracle.JavaRuntimeEnvironment", L"Java Runtime (Oracle)", L"Java-программы и старые игры");
    P(L"Microsoft.XNARedist", L"XNA Framework", L"Terraria, Stardew Valley (старые версии)");
    P(L"OpenAL.OpenAL", L"OpenAL", L"Звуковая библиотека для игр");
}

static std::wstring Lower(std::wstring s) { for (auto& c : s) c = towlower(c); return s; }

// ищем Id как отдельное слово в таблице winget
static bool ListHas(const std::wstring& out, const std::wstring& id) {
    size_t p = 0;
    while ((p = out.find(id, p)) != std::wstring::npos) {
        bool l = p == 0 || iswspace(out[p - 1]);
        size_t e = p + id.size();
        bool r = e >= out.size() || iswspace(out[e]);
        if (l && r) return true;
        p = e;
    }
    return false;
}

int WingetDetect() {
    for (auto& p : g_pkgs) { p.state = PKG_CHECKING; p.upgrade = false; }
    std::wstring out;
    DWORD rc = RunHidden(L"winget list -s winget --disable-interactivity --accept-source-agreements", &out, 180000);
    if (rc == (DWORD)-1 || out.find(L"Id") == std::wstring::npos) {
        for (auto& p : g_pkgs) p.state = PKG_ABSENT;
        return 0;
    }
    std::wstring lo = Lower(out);
    for (auto& p : g_pkgs) p.state = ListHas(lo, Lower(p.id)) ? PKG_INSTALLED : PKG_ABSENT;
    // доступные обновления
    std::wstring up;
    RunHidden(L"winget upgrade -s winget --include-unknown --disable-interactivity --accept-source-agreements", &up, 180000);
    std::wstring ul = Lower(up);
    for (auto& p : g_pkgs) if (p.state == PKG_INSTALLED && ListHas(ul, Lower(p.id))) p.upgrade = true;
    return 1;
}

static bool RunWinget(const std::wstring& verb, const Pkg& p, const std::wstring& extra, std::wstring& err) {
    std::wstring out;
    DWORD rc = RunHidden(L"winget " + verb + L" --id " + p.id + L" -e -s winget --silent --disable-interactivity " + extra, &out, 30 * 60 * 1000);
    if (rc == 0 || rc == 0x8A15002B) return true;   // 0x8A15002B — уже установлено / обновлений нет
    err = rc == (DWORD)-1 ? L"winget не найден" : Fmt(L"winget вернул код 0x%08X", rc);
    return false;
}
bool WingetInstall(Pkg& p, std::wstring& err) { return RunWinget(L"install", p, L"--accept-package-agreements --accept-source-agreements", err); }
bool WingetUpgrade(Pkg& p, std::wstring& err) { return RunWinget(L"upgrade", p, L"--accept-package-agreements --accept-source-agreements", err); }
bool WingetUninstall(Pkg& p, std::wstring& err) { return RunWinget(L"uninstall", p, L"--accept-source-agreements", err); }
