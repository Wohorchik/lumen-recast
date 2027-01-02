// Lumen Recast launcher: the start screen with a picture (Play, Settings before play, Exit) and the settings screen for
// the Z-A PC port. It edits lumen.ini next to lumen.exe (an older install: totk.ini) and starts the game from that folder; it does not set TOTK_*
// variables, because the runtime lets the environment override lumen.ini and the F1 menu treats such keys as fixed
// (runtime/cfg.c, raw_get and cfg_from_env).
//
// Design: mockups A1 and A2, approved 2026-11-26.
//
// Command line:
//   --dir <folder>        game folder (default: the launcher's own folder)
//   --screenshot <png>    render one frame off screen to a PNG and exit (no window, no input)
//   --page start|settings, --section <0-7>, --size <W>x<H>, --scale <1.25>   what the screenshot shows
//   --set key=value       change a setting as the settings screen would (repeatable; for tests)
//   --headless save|play  press Save or Play without a window; --result <file> gets one line per step
//   --base/--update/--keys <file>, --dlc <file>, --ooz, --autosetup   the setup screen's files; --autosetup starts it, --headless setup runs it
//   --modzip <file>       the Mods section (--page settings --section 7) with this archive picked
//   --demo running|unpack|failed|done   the setup screen in that state (screenshots)
//   --demo update-idle|check|found|download|nokey|offline|back|damaged|done   the start screen's update panel in that state
//   --demo crash-internal|driver|memory|hang|cut|sent   the window that says why the game ended (screenshots)
//   --pos <X>,<Y>         open the window at this screen position (tests keep it off the player's monitor)
//   --script <file>       drive the screens off screen (no window; the player's mouse and focus are not touched); needs
//                         --dir with a copy of the game folder. Lines: click X Y, text <chars>, wheel X Y <steps>, wait <frames>,
//                         shot <file.png>. --size/--scale/--page as for --screenshot, --result <file> gets the log.
//                         Explorer, file pickers, message boxes, setup, updates, reports and starting the game are only logged.
//   --smoke <N>           run the windowed path (Win32 + swap chain) for N frames without showing the window
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <climits>
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <tlhelp32.h>
#include <wincodec.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "imgui.h"
#include "backends/imgui_impl_dx11.h"
#include "backends/imgui_impl_win32.h"
#include "backup.hpp"
#include "cmdline.hpp"
#include "crash_explain.hpp"
#include "ini.h"
#include "input_bindings.hpp"
#include "lang.hpp"
#include "pad_capture.hpp"
extern "C" {
#include "input_vk.h"
}
#include "slots/profile_hold.hpp"
#include "slots/slots.hpp"
#include "slots/auto_res.hpp"
#include "report.hpp"
#include "update_result.hpp"
#include "mods/mod_install.hpp"

#include <filesystem>
#include <thread>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

// --script: nothing outside the launcher's own screens happens; what would have happened goes to the log.
static bool g_script;
static std::string g_script_log;
static std::string narrow(const std::wstring &w);

static bool blocked(const char *what, const wchar_t *detail) {
    if (g_script) g_script_log += std::string("blocked ") + what + (detail ? " " + narrow(detail) : std::string()) + "\n";
    return g_script;
}
static void open_path(const wchar_t *path) {
    if (!blocked("open", path)) ShellExecuteW(nullptr, L"open", path, nullptr, nullptr, SW_SHOWNORMAL);
}
static int message_box(HWND owner, const wchar_t *text, const wchar_t *title, UINT flags) {
    return blocked("message", text) ? IDNO : MessageBoxW(owner, text, title, flags);
}

static std::string g_release;   // the release's VERSION file, "" without one
static std::string version_line() {
    const std::string game = tr("игра 2.0.2", "game 2.0.2");
    return g_release.empty() ? game : tr("версия ", "version ") + g_release + " · " + game;
}
#define WM_APP_GAME_EXIT (WM_APP + 1)

// ---------------------------------------------------------------------------------------------------- text and paths

static std::wstring widen(const std::string &s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}

static std::string narrow(const std::wstring &w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

static bool is_abs(const std::wstring &p) {
    return p.size() >= 2 && (p[1] == L':' || (p[0] == L'\\' && p[1] == L'\\') || p[0] == L'\\' || p[0] == L'/');
}

static std::wstring join(const std::wstring &dir, const std::wstring &rel) {
    if (rel.empty()) return dir;
    if (is_abs(rel)) return rel;
    return dir + L"\\" + rel;
}

static bool file_exists(const std::wstring &p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static std::wstring game_exe_in(const std::wstring &dir) {
    return dir + L"\\lumen.exe";
}

// lumen.ini beside the game; an old totk.ini is copied to it once (the runtime does the same).
static std::wstring ini_in(const std::wstring &dir) {
    std::wstring now = dir + L"\\lumen.ini", old = dir + L"\\totk.ini";
    if (!file_exists(now) && file_exists(old)) CopyFileW(old.c_str(), now.c_str(), TRUE);
    return file_exists(now) || !file_exists(old) ? now : old;
}

static bool dir_exists(const std::wstring &p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

static std::wstring exe_dir() {
    wchar_t buf[MAX_PATH * 4];
    DWORD n = GetModuleFileNameW(nullptr, buf, (DWORD)(sizeof buf / sizeof *buf));
    std::wstring p(buf, n);
    size_t cut = p.find_last_of(L"\\/");
    return cut == std::wstring::npos ? L"." : p.substr(0, cut);
}

// ---------------------------------------------------------------------------------------------------- settings model

// K_MOD: a checkbox for a mod the launcher makes itself; its state is the mod folder and mods_disabled, not a key.
enum Kind { K_BOOL, K_CHOICE, K_INT, K_FLOAT, K_PATH, K_FIXED, K_MOD };
struct Choice {
    const char *value;
    Text label;
};

enum Page { P_MAIN, P_GFX, P_LANG, P_INPUT, P_AUDIO, P_PATHS, P_FIXES, P_MODS, P_COUNT };
static const Text kPageNames[P_COUNT] = {{"Основное", "General"}, {"Графика", "Graphics"},        {"Язык", "Language"},       {"Управление", "Controls"},
                                                 {"Звук", "Sound"},     {"Пути и профиль", "Paths and profile"}, {"Исправления", "Fixes"},  {"Моды", "Mods"}};

static const Choice kRes[] = {{"", {"Авто", "Auto"}},
                              {"1280x720", "1280 × 720"},
                              {"1600x900", "1600 × 900"},
                              {"1920x1080", "1920 × 1080"},
                              {"2560x1440", "2560 × 1440"},
                              {"3840x2160", "3840 × 2160"}};
static const Choice kZaRes[] = {{"", {"Как в игре (1920 × 1080)", "Same as the game (1920 × 1080)"}},
                                {"1280x720", "1280 × 720"},
                                {"1600x900", "1600 × 900"},
                                {"2560x1440", "2560 × 1440"},
                                {"3200x1800", "3200 × 1800"},
                                {"3840x2160", "3840 × 2160"}};
static const Choice kFps[] = {{"30", "30"}, {"40", "40"}, {"45", "45"}, {"60", "60"}};
static const Choice kDlss[] = {{"dlaa", {"DLAA (рекомендуется)", "DLAA (recommended)"}},
                               {"quality", {"DLSS Качество", "DLSS Quality"}},
                               {"balanced", {"DLSS Баланс", "DLSS Balanced"}},
                               {"performance", {"DLSS Производительность", "DLSS Performance"}}};
static const Choice kScene[] = {{"off", {"Выкл.", "Off"}}, {"fsr3", "FSR 3.1"}};
// The same values of "dlss" under scene_upscaler = fsr3, one for each of kDlss.
static const Choice kFsrModes[] = {{"dlaa", {"Без уменьшения", "Native size"}},
                                   {"quality", {"FSR Качество", "FSR Quality"}},
                                   {"balanced", {"FSR Баланс", "FSR Balanced"}},
                                   {"performance", {"FSR Производительность", "FSR Performance"}}};
// TOTK_FRAMEGEN: 0 off, 2 = two presented frames per rendered one. Needs the sl.*.dll and nvngx_dlssg.dll files (not shipped).
static const Choice kFramegen[] = {{"0", {"Выкл.", "Off"}}, {"2", "2x (DLSS-G)"}};
static const Choice kPresent[] = {{"mailbox", {"Mailbox (по умолчанию)", "Mailbox (default)"}},
                                  {"fifo", "VSync (fifo)"},
                                  {"immediate", {"Без синхронизации (разрывы)", "No sync (tearing)"}}};
static const Choice kOverlay[] = {{"off", {"Выключен", "Off"}}, {"fps", {"Кадры/с", "FPS"}}, {"full", {"Подробно", "Detailed"}}};
static const Choice kMenuLang[] = {{"", {"Как в Windows", "Same as Windows"}}, {"ru", "Русский"}, {"en", "English"}};
static const Choice kPrompts[] = {{"nintendo", {"Nintendo (как в игре)", "Nintendo (as in the game)"}},
                                  {"xbox", "Xbox"},
                                  {"ps", "PlayStation"},
                                  {"pc", {"Клавиатура и мышь", "Keyboard and mouse"}},
                                  {"auto", {"Авто (по геймпаду)", "Auto (by gamepad)"}}};
static const Choice kPadLayout[] = {{"auto", {"Авто", "Auto"}},
                                    {"xbox", {"По надписям (A и крест снизу)", "By label (A and Cross at the bottom)"}},
                                    {"nintendo", {"По положению (как на Switch)", "By position (as on Switch)"}}};
static const Choice kChannels[] = {{"stereo", {"Стерео", "Stereo"}}, {"5.1", "5.1"}, {"auto", {"Как в Windows", "Same as Windows"}}};

#define CH(a) a, (int)(sizeof a / sizeof *a)

struct Item {
    const char *key, *section;
    Page page;
    Kind kind;
    Text label, hint;
    const Choice *choices;
    int n_choices;
    float lo, hi;
    const char *def;      // the runtime's default when the key is unset (cfg.c table)
    std::string loaded;   // value in lumen.ini when read ("" unset)
    std::string value;    // value in the UI ("" unset)
    char buf[1024];       // K_PATH edit buffer
};

static Item g_items[] = {
    {"output_res", "display", P_MAIN, K_CHOICE, {"Размер окна", "Window size"},
     {"Авто — по размеру экрана. На чёткость 3D не влияет.",
     "Auto matches your screen. It does not change 3D sharpness."}, CH(kRes), 0, 0, ""},
    {"fullscreen", "display", P_MAIN, K_BOOL, {"Полный экран", "Full screen"}, {"F11 в игре тоже переключает.",
                "F11 in the game also toggles it."}, nullptr, 0, 0, 0, "0"},
    {"fps_limit", "frame rate", P_MAIN, K_CHOICE, {"Лимит кадров", "Frame limit"},
     {"Выше 60 — экспериментально: в игре F1, вкладка «Игра», «Кадры выше 60».",
     "Above 60 is experimental: in the game press F1, “Game” tab, “Frames above 60”."},
     CH(kFps), 0, 0, "60"},
    {"vk_present", "display", P_MAIN, K_CHOICE, {"Вывод кадров", "Frame presentation"}, {"VSync убирает разрывы кадра.",
                "VSync removes screen tearing."},
     CH(kPresent), 0, 0, "mailbox"},
    {"dlaa", "display", P_GFX, K_BOOL, {"DLAA (сглаживание NVIDIA)", "DLAA (NVIDIA anti-aliasing)"},
     {"Видеокарты RTX и nvngx_dlss.dll рядом с игрой.",
     "Needs an RTX graphics card and nvngx_dlss.dll next to the game."}, nullptr, 0, 0, 0, "1"},   // runtime/cfg.c: DLAA defaults to 1
    {"scene_upscaler", "display", P_GFX, K_CHOICE, {"FSR 3.1 вместо DLSS", "FSR 3.1 instead of DLSS"},
     {"Экспериментально. Работает на любой видеокарте, файлы NVIDIA не нужны.",
     "Experimental. Works on any graphics card, no NVIDIA files needed."}, CH(kScene), 0, 0, "off"},
    {"dlss", "display", P_GFX, K_CHOICE, {"Режим DLSS / FSR", "DLSS / FSR mode"}, {"Качество, Баланс и Производительность рисуют 3D меньше (проверено мало). С DLSS нужен включённый DLAA.",
                "Quality, Balanced and Performance render 3D smaller (little tested). With DLSS, DLAA must be on."},
     CH(kDlss), 0, 0, "dlaa"},
    {"za_res", "display", P_GFX, K_CHOICE, {"Внутреннее разрешение", "Internal resolution"},
     {"В каком размере игра рисует кадр. Выше 1080p чётче, но тяжелее для видеокарты.",
     "The size the game renders at. Above 1080p is sharper but heavier on the graphics card."}, CH(kZaRes), 0, 0, ""},
    {"fxaa", "display", P_GFX, K_BOOL, {"Сглаживание игры (FXAA)", "Game anti-aliasing (FXAA)"}, {"С DLAA не нужно.", "Not needed with DLAA."}, nullptr, 0, 0, 0,
     "1"},
    {"framegen", "display", P_GFX, K_CHOICE, {"Генерация кадров DLSS (DLSS-G)", "DLSS Frame Generation (DLSS-G)"},
     {"Добавляет кадры для плавности. Нужны RTX 40 и новее и файлы sl.*.dll, nvngx_dlssg.dll рядом с игрой (не входят в поставку). Применяется после перезапуска.",
     "Adds frames for smoother motion. Needs an RTX 40 card or newer and sl.*.dll and nvngx_dlssg.dll next to the game (not included). Applies after a restart."},
     CH(kFramegen), 0, 0, "0"},
    {"far_houses", "mods", P_GFX, K_MOD, {"Чёткие дальние дома", "Sharp distant buildings"},
     {"Дома вдали чётче (до 400 м), но редкие просадки кадров могут стать глубже. Мод делается из ваших файлов игры.",
     "Distant buildings look sharper (up to 400 m), but the rare frame drops can get deeper. The mod is made from your own game files."},
     nullptr, 0, 0, 0, "0"},
    {"perf_overlay", "display", P_GFX, K_CHOICE, {"Счётчик кадров", "Frame counter"}, {"F10 в игре переключает.",
                "F10 in the game toggles it."},
     CH(kOverlay), 0, 0, "off"},
    {"menu_lang", "language", P_LANG, K_CHOICE, {"Язык лаунчера и меню F1", "Launcher and F1 menu language"}, {"Текст самой игры не меняет.",
                "Does not change the game's own text."},
     CH(kMenuLang), 0, 0, ""},
    {"mouse_sens", "input", P_INPUT, K_FLOAT, {"Чувствительность мыши", "Mouse sensitivity"}, {"0 выключает камеру мышью.",
                "0 turns the mouse camera off."}, nullptr, 0, 0, 10,
     "1"},
    {"prompts", "input", P_INPUT, K_CHOICE, {"Значки подсказок", "Button prompts"},
     {"Авто — значки геймпада (PlayStation или Xbox, иначе как в игре). Меняются на лету.",
     "Auto shows your gamepad's icons (PlayStation or Xbox, otherwise the game's own). Changes on the fly."}, CH(kPrompts), 0, 0, "nintendo"},
    {"pad_layout", "input", P_INPUT, K_CHOICE, {"Раскладка кнопок", "Button layout"},
     {"Какая кнопка геймпада — A. Ромб приёмов в бою меняется после перезапуска игры.",
     "Which gamepad button is A. The move diamond in battle changes after the game restarts."}, CH(kPadLayout), 0, 0,
     "auto"},
    {"volume", "audio", P_AUDIO, K_INT, {"Громкость", "Volume"}, {"Поверх громкости игры.", "On top of the game's own volume."}, nullptr, 0, 0, 100, "100"},
    {"audio_channels", "audio", P_AUDIO, K_CHOICE, {"Каналы", "Channels"}, {"Применяется при запуске.", "Applies at start."}, CH(kChannels), 0, 0,
     "stereo"},
    {"ultrawide", "display", P_GFX, K_BOOL, {"Сверхширокий экран (21:9, 32:9)", "Ultrawide screen (21:9, 32:9)"},
     {"Окно шире 16:9: мир на всю ширину, интерфейс в середине. Экспериментально.",
     "Window wider than 16:9: the world fills the width, the interface stays in the middle. Experimental."}, nullptr, 0, 0, 0, "0"},
    {"exefs", "files", P_PATHS, K_PATH, {"Папка exefs", "exefs folder"}, {"Пусто — рядом с игрой. Нужен main.npdm.",
                "Empty means next to the game. Needs main.npdm."}, nullptr,
     0, 0, 0, ""},
    {"romfs", "files", P_PATHS, K_PATH, {"Папка romfs", "romfs folder"}, {"Пусто — рядом с игрой. Нужен romfs.bin.",
                "Empty means next to the game. Needs romfs.bin."}, nullptr,
     0, 0, 0, ""},
    {"shared_fonts", "files", P_PATHS, K_PATH, {"Системные шрифты", "System fonts"},
     {"Пусто — shared-fonts рядом с игрой.", "Empty means shared-fonts next to the game."}, nullptr, 0, 0, 0, ""},
    {"profile_dir", "files", P_PATHS, K_PATH, {"Папка профиля и сохранений", "Profile and saves folder"},
     {"Другая папка — другие сохранения.", "A different folder means different saves."}, nullptr, 0, 0, 0, ""},
    {"gpu", "z-a", P_FIXES, K_FIXED, {"Видеовывод", "Graphics API"}, {"Для Z-A всегда Vulkan.", "Z-A always uses Vulkan."}, nullptr, 0, 0, 0, "vulkan"},
    {"depth_only", "z-a", P_FIXES, K_FIXED, {"Проходы глубины и теней", "Depth and shadow passes"},
     {"Без них пропадают тени и стены.", "Without them shadows and walls disappear."}, nullptr, 0, 0, 0, "1"},
};
static const int kItemCount = (int)(sizeof g_items / sizeof *g_items);

static std::string eff(const Item &it) { return it.value.empty() ? it.def : it.value; }

// scene_upscaler = fsr3, as the rows show it now.
static bool fsr3_on() {
    for (int i = 0; i < kItemCount; i++)
        if (!strcmp(g_items[i].key, "scene_upscaler")) return eff(g_items[i]) == "fsr3";
    return false;
}

// The launcher speaks the F1 menu's language (menu_lang); unset is the Windows display language, as for that menu
// (ui_text.c resolve_menu_lang). Russian for "ru", English for every other language.
static void apply_lang() {
    std::string v;
    for (int i = 0; i < kItemCount; i++)
        if (!strcmp(g_items[i].key, "menu_lang")) v = eff(g_items[i]);
    lang::english = v.empty() ? PRIMARYLANGID(GetUserDefaultUILanguage()) != LANG_RUSSIAN : _strnicmp(v.c_str(), "ru", 2) != 0;
}

// ---------------------------------------------------------------------------------------------------- game folder

struct Game {
    std::wstring dir, ini_path;
    IniFile ini;
    bool ini_ok = true;
    std::vector<std::string> problems;   // missing files, in the launcher's language, empty when ready
    bool has_dlss = false;     // DLSS can run: nvngx_dlss.dll beside the game and an NVIDIA adapter (has_nvidia)
    bool has_dlss_dll = false; // nvngx_dlss.dll beside the game
    bool has_nvidia = false;   // an NVIDIA adapter (DXGI VendorId 0x10DE); NGX does not load on AMD or Intel
    bool installed = false;   // lumen.exe, ExeFS, RomFS and its index are in place: the setup has nothing left to do
    bool outdated = false;     // the setup's game was built by another release (its files were unpacked over an old one)
};
static Game g_game;

// Any hardware adapter by NVIDIA (VendorId 0x10DE). The runtime picks its GPU itself (gpu_index), so one is enough;
// with none, DLSS and DLAA cannot run, whatever DLL lies beside the game.
static bool nvidia_adapter() {
    IDXGIFactory1 *f = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void **)&f)) || !f) return false;
    bool found = false;
    IDXGIAdapter1 *a = nullptr;
    for (UINT i = 0; !found && f->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; i++) {
        DXGI_ADAPTER_DESC1 d;
        if (SUCCEEDED(a->GetDesc1(&d)) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && d.VendorId == 0x10DE) found = true;
        a->Release();
    }
    f->Release();
    return found;
}

static std::wstring path_setting(const char *key, const wchar_t *def) {
    std::string v;
    return g_game.ini.get(key, &v) ? join(g_game.dir, widen(v)) : join(g_game.dir, def);
}

// The runtime's font file probe (ov_system.c ov_shared_font_dir checks shared-fonts/0-standard.bfttf).
static const wchar_t *const kFontProbe = L"\\0-standard.bfttf";

// Whether the launcher writes shared_fonts = shared-fonts-fallback, as run.bat set it: no setting, no usable
// shared-fonts next to lumen.exe, and a usable shared-fonts-fallback.
static bool fallback_fonts_needed() {
    std::string v;
    return !g_game.ini.get("shared_fonts", &v) && !file_exists(g_game.dir + L"\\shared-fonts" + kFontProbe) &&
           file_exists(g_game.dir + L"\\shared-fonts-fallback" + kFontProbe);
}

// The shared font folder the runtime will use (ov_system.c ov_shared_font_dir): the setting, else shared-fonts next to
// lumen.exe when it holds 0-standard.bfttf, else <romfs>/../../firmware/shared-fonts.
static std::wstring fonts_dir() {
    std::string v;
    if (g_game.ini.get("shared_fonts", &v)) return join(g_game.dir, widen(v));
    if (fallback_fonts_needed()) return g_game.dir + L"\\shared-fonts-fallback";   // what the next save writes
    if (file_exists(g_game.dir + L"\\shared-fonts" + kFontProbe)) return g_game.dir + L"\\shared-fonts";
    return path_setting("romfs", L"romfs") + L"\\..\\..\\firmware\\shared-fonts";
}

static std::string read_text(const std::wstring &path);

static void check_files() {
    Game &g = g_game;
    g.problems.clear();
    if (!g.ini_ok) g.problems.push_back(tr("lumen.ini не читается (занят или нет прав)",
                "cannot read lumen.ini (in use or no permission)"));
    if (!file_exists(game_exe_in(g.dir))) g.problems.push_back(tr("нет lumen.exe в папке лаунчера",
                "no lumen.exe in the launcher folder"));
    if (!file_exists(path_setting("exefs", L"exefs") + L"\\main.npdm")) g.problems.push_back(tr("нет exefs\\main.npdm",
                "no exefs\\main.npdm"));
    if (!file_exists(path_setting("romfs", L"romfs") + L"\\romfs.bin")) g.problems.push_back(tr("нет romfs\\romfs.bin",
                "no romfs\\romfs.bin"));
    if (!file_exists(path_setting("romfs_index", L"romfs-index.bin"))) g.problems.push_back(tr("нет romfs-index.bin",
                "no romfs-index.bin"));
    // The system fonts (0-standard.bfttf) are not asked for: Z-A starts and plays without them (only Chinese and Korean
    // text would need them), and the setup does not make them, so a missing font file must not block "Играть".
    g.installed = file_exists(game_exe_in(g.dir)) && file_exists(path_setting("exefs", L"exefs") + L"\\main.npdm") &&
                  file_exists(path_setting("romfs", L"romfs") + L"\\romfs.bin") &&
                  file_exists(path_setting("romfs_index", L"romfs-index.bin"));
    // The setup removes .lumen-ready when it starts and writes it last: a cancelled or failed re-setup is not "installed".
    if (g.dir.size() >= 13 && g.dir.compare(g.dir.size() - 13, 13, L"lumen-prepare") == 0 &&
        !file_exists(g.dir + L"\\.lumen-ready"))
        g.installed = false;
    // .lumen-ready holds the VERSION of the release that built the game (0.3.13 and older wrote "ready"). A new release
    // unpacked over the old folder keeps that game, so it is told: only "Reinstall" brings the new engine.
    g.outdated = false;
    if (g.installed && !g_release.empty() && g.dir.size() >= 13 &&
        g.dir.compare(g.dir.size() - 13, 13, L"lumen-prepare") == 0) {
        std::string built = read_text(g.dir + L"\\.lumen-ready");
        while (!built.empty() && (built.back() == '\n' || built.back() == '\r' || built.back() == ' ')) built.pop_back();
        g.outdated = built != g_release;
    }
    g.has_dlss_dll = file_exists(g.dir + L"\\nvngx_dlss.dll");
    g.has_nvidia = nvidia_adapter();
    g.has_dlss = g.has_dlss_dll && g.has_nvidia;
}

// ---------------------------------------------------------------------------------------------------- far houses mod
// tools/make_za_far_houses.py writes mods\ZA-Far-Houses from the player's RomFS; it owns the default distance. The
// checkbox is on when that folder is there and mods_disabled does not name it, so the F1 menu's switch shows here too.
static const char *const kFarMod = "ZA-Far-Houses";
static std::string read_text(const std::wstring &path);

static std::wstring far_tool() { return exe_dir() + L"\\tools\\make_za_far_houses.py"; }

static bool far_houses_on() {
    std::string off;
    g_game.ini.get("mods_disabled", &off);
    return !list_has(off, kFarMod) &&
           file_exists(path_setting("mods_dir", L"mods") + L"\\" + widen(kFarMod) + L"\\far-houses.json");
}

static void far_houses_disable(IniFile &ini, bool disable) {
    std::string off;
    ini.get("mods_disabled", &off);
    if (list_has(off, kFarMod) == disable) return;
    off = list_with(off, kFarMod, disable);
    if (off.empty()) ini.unset("mods_disabled");
    else ini.set("mods_disabled", off, "mods");
}

static const char *far_houses_missing() {   // why the checkbox cannot be switched on, or null
    if (!file_exists(far_tool()) || !file_exists(exe_dir() + L"\\python\\python.exe"))
        return tr("нет нужных файлов рядом с лаунчером", "not in this build");
    if (!file_exists(g_game.dir + L"\\ooz\\ooz.pyd")) return tr("нужен ooz (ставится при установке)", "needs ooz (installed by the setup)");
    return nullptr;
}

// The environment without TOTK_*: lumen.ini is the one place the settings come from.
static std::vector<wchar_t> clean_env() {
    std::vector<wchar_t> env;
    wchar_t *block = GetEnvironmentStringsW();
    for (wchar_t *p = block; *p; p += wcslen(p) + 1)
        if (_wcsnicmp(p, L"TOTK_", 5)) env.insert(env.end(), p, p + wcslen(p) + 1);
    FreeEnvironmentStringsW(block);
    return env;
}

// Runs one of tools/*.py on the game folder with the bundled Python, its output in logs\<log>. True when it ended with 0.
static bool run_tool(const std::wstring &script, const std::wstring &game_dir, const wchar_t *log_name,
                     std::vector<wchar_t> &env) {
    const std::wstring py = exe_dir() + L"\\python\\python.exe";
    if (!file_exists(py) || !file_exists(script)) return false;
    std::wstring cmd = L"\"" + py + L"\" -X utf8 \"" + script + L"\" --game-dir \"" + game_dir + L"\"";
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(0);
    CreateDirectoryW((game_dir + L"\\logs").c_str(), nullptr);
    SECURITY_ATTRIBUTES inherit = {sizeof inherit, nullptr, TRUE};
    HANDLE log = CreateFileW((game_dir + L"\\logs\\" + log_name).c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherit,
                             CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    STARTUPINFOW si = {};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = log;
    PROCESS_INFORMATION pi = {};
    DWORD code = 1;
    if (CreateProcessW(nullptr, buf.data(), nullptr, nullptr, TRUE, CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW,
                       env.data(), game_dir.c_str(), &si, &pi)) {
        if (WaitForSingleObject(pi.hProcess, 60000) != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 1);
        else GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    if (log != INVALID_HANDLE_VALUE) CloseHandle(log);
    return code == 0;
}

static bool legacy_xbox_prompts() {
    std::string layout;
    return g_game.ini.get("pad_layout", &layout) && !_stricmp(layout.c_str(), "xbox_prompts");
}

static BindModel g_binds;   // the bind_ lines of the Controls page (input_bindings.hpp)

static void load_model() {
    g_game.ini_ok = g_game.ini.load(g_game.ini_path);
    bind_load(&g_binds, g_game.ini);
    for (int i = 0; i < kItemCount; i++) {
        Item &it = g_items[i];
        std::string v;
        it.loaded = !strcmp(it.key, "fps_limit") ? get_fps_limit(g_game.ini) : g_game.ini.get(it.key, &v) ? v : "";
        it.value = it.kind == K_FIXED ? it.def : it.loaded;
        snprintf(it.buf, sizeof it.buf, "%s", it.value.c_str());
    }
    // 0.1.9's pad_layout = xbox_prompts is read by the runtime as prompts = xbox (cfg.c migrate): show it as the
    // file's value, so nothing reads as unsaved; save_model rewrites pad_layout when prompts changes.
    for (int i = 0; i < kItemCount; i++)
        if (!strcmp(g_items[i].key, "prompts") && g_items[i].loaded.empty() && legacy_xbox_prompts())
            g_items[i].loaded = g_items[i].value = "xbox";
    for (int i = 0; i < kItemCount; i++)
        if (!strcmp(g_items[i].key, "pad_layout") && g_items[i].loaded == "xbox_prompts")
            g_items[i].loaded = g_items[i].value = "nintendo";
    // Z-A runs at 30 or 60: another rate in the file (display, 120) gives 60, shown so and left as written; with
    // za_highfps = 1 (the F1 menu's switch) it is the rate the game runs at and stays as it is.
    std::string highfps;
    g_game.ini.get("za_highfps", &highfps);
    for (int i = 0; i < kItemCount; i++)
        if (!strcmp(g_items[i].key, "fps_limit") && highfps != "1" && !g_items[i].loaded.empty() && g_items[i].loaded != "30" &&
            g_items[i].loaded != "40" && g_items[i].loaded != "45")
            g_items[i].loaded = g_items[i].value = "60";
    // «Авто» is kept as a marker (output_res_auto = 1) next to the size the launcher wrote at the last start.
    std::string auto_mark;
    if (g_game.ini.get("output_res_auto", &auto_mark) && auto_mark == "1") {
        for (int i = 0; i < kItemCount; i++)
            if (!strcmp(g_items[i].key, "output_res")) g_items[i].loaded = g_items[i].value = "";
        for (int i = 0; i < kItemCount; i++)
            if (!strcmp(g_items[i].key, "output_res")) snprintf(g_items[i].buf, sizeof g_items[i].buf, "%s", "");
    }
    apply_lang();
    for (int i = 0; i < kItemCount; i++)
        if (g_items[i].kind == K_MOD) g_items[i].loaded = g_items[i].value = far_houses_on() ? "1" : "";
    check_files();
}

// Writes the UI values to lumen.ini: only keys that changed, plus the keys Z-A needs to start. The file is read again
// first, so lines the F1 menu wrote while the launcher was open are kept; a file that cannot be read is not written.
static bool save_model(std::string *err) {
    IniFile fresh;
    if (!fresh.load(g_game.ini_path)) {
        g_game.ini_ok = false;
        check_files();
        *err = tr("Не удалось прочитать ", "Could not read ") + narrow(g_game.ini_path) +
               tr(". Сохранение отменено, чтобы не стереть ваши настройки. Закройте программу, которая держит файл, "
               "или проверьте права.",
               ". Nothing was saved, so your settings are not erased. Close the program that holds the file, or check the permissions.");
        return false;
    }
    g_game.ini = fresh;
    g_game.ini_ok = true;
    IniFile &ini = g_game.ini;
    int houses = -1;   // the far houses checkbox: 1 switched on, 0 switched off, -1 untouched
    if (legacy_xbox_prompts()) {   // write out what cfg.c migrate reads the old line as, before the rows change it
        ini.set("pad_layout", "nintendo", "input");
        for (int i = 0; i < kItemCount; i++)
            if (!strcmp(g_items[i].key, "prompts") && g_items[i].value == g_items[i].loaded)
                ini.set("prompts", eff(g_items[i]), "input");
    }
    for (int i = 0; i < kItemCount; i++) {
        Item &it = g_items[i];
        if (it.kind == K_FIXED) {
            ini.set(it.key, it.def, it.section);   // a no-op when the file already has it
            continue;
        }
        if (it.value == it.loaded) continue;
        if (it.kind == K_MOD) {
            houses = it.value == "1";
            far_houses_disable(ini, !houses);
            continue;
        }
        if (!strcmp(it.key, "fps_limit")) set_fps_limit(ini, it.value, it.section);
        else if (it.value.empty()) ini.unset(it.key);
        else ini.set(it.key, it.value, it.section);
        if (!strcmp(it.key, "output_res")) {   // the window follows the game size, as run.bat did
            if (it.value.empty()) {
                ini.unset("window_size");
                ini.set("output_res_auto", "1", "display");   // «Авто»: the size is worked out at each start
            } else {
                ini.set("window_size", it.value, "display");
                ini.unset("output_res_auto");
            }
        }
    }
    // FSR 3.1 runs under the runtime's "dlaa" switch, whose box is NVIDIA's alone: choosing FSR or its mode turns it on.
    for (int i = 0; i < kItemCount && !g_game.has_dlss && fsr3_on(); i++) {
        const Item &it = g_items[i];
        if ((!strcmp(it.key, "scene_upscaler") || !strcmp(it.key, "dlss")) && it.value != it.loaded)
            ini.set("dlaa", "1", "display");
    }
    bind_store(g_binds, ini);   // only the rows changed here: bind_ lines the F1 menu wrote meanwhile stay
    // The shader translator the runtime runs (gfx_shader.c): the copy next to LumenRecast.exe. Without the copy the key is
    // removed, so the runtime falls back to its own search instead of a stale path.
    std::wstring xlate_exe = g_game.dir + L"\\totk_xlate.exe";
    if (file_exists(xlate_exe)) ini.set("xlate", narrow(xlate_exe), "z-a");
    else ini.unset("xlate");
    if (fallback_fonts_needed())
        ini.set("shared_fonts", "shared-fonts-fallback", "files");   // run.bat's choice, relative to the game folder
    if (ini.dirty() && !ini.save(g_game.ini_path)) {
        *err = tr("Не удалось записать ", "Could not write ") + narrow(g_game.ini_path) + tr(". Изменения остались в окне: снимите защиту с "
               "файла и нажмите «Сохранить» ещё раз.",
                ". Your changes are still in the window: remove the file's write protection and press “Save” again.");
        g_game.ini.load(g_game.ini_path);   // the file as it is; the values on screen stay unsaved
        check_files();
        return false;
    }
    if (houses == 1) {   // after the save: the tool reads lumen.ini
        std::vector<wchar_t> env = clean_env();
        env.push_back(0);
        const bool ran = run_tool(far_tool(), g_game.dir, L"far-houses.log", env);
        std::string why = ran ? "" : read_text(g_game.dir + L"\\logs\\far-houses.log");
        // the tool can write the mod and still be ended by the time limit (a busy PC): its own line decides
        if (!ran && why.find("far houses: written") == std::string::npos &&
            why.find("far houses: unchanged") == std::string::npos) {
            // The tool writes English; the player reads why in their language. The one refusal they can act on names the
            // mods (make_za_far_houses.py check_mods), the rest is in the log.
            static const char kSame[] = "change the same files: ";
            const size_t at = why.find(kSame);
            if (at != std::string::npos)
                why = tr("Сначала выключите эти моды, они меняют те же файлы: ", "Switch these mods off first, they change the same files: ") +
                      why.substr(at + sizeof kSame - 1, why.find_first_of("\r\n", at) - (at + sizeof kSame - 1));
            else if (why.empty()) why = tr("Не успел за 60 секунд.", "It did not finish within 60 seconds.");
            else why = tr("Подробности в logs\\far-houses.log.", "Details are in logs\\far-houses.log.");
            far_houses_disable(ini, true);
            ini.save(g_game.ini_path);
            load_model();
            *err = std::string(tr("Чёткие дальние дома не включены, остальные настройки сохранены.",
                                  "Sharp distant buildings is not switched on; the other settings are saved.")) + "\n" + why;
            return false;
        }
    }
    load_model();   // shows what the file holds now: the F1 menu may have changed it too
    return true;
}

// ---------------------------------------------------------------------------------------------------- starting the game

struct Run {
    HANDLE job = nullptr, process = nullptr;
    bool in_job = false;   // the game was placed in the job, so its children are counted too
    bool running = false, finished = false;
    DWORD code = 0;
    std::wstring log;
    std::wstring session;  // reports\sessions\<id> of this start (report.hpp); the game writes status.json here
    bool dumped = false;   // a hang.dmp was taken for the current stall
};
static Run g_run;
static HWND g_hwnd;

// Waits for lumen.exe and, when it is in the job, for every process it started: a restart from the F1 menu starts a
// new lumen.exe from the old one (gfx_present.c gfx_window_closed). Without the job only the first process is waited for.
static std::string read_text(const std::wstring &path) {
    std::string out;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return out;
    char buf[4096];
    DWORD got = 0;
    while (ReadFile(f, buf, sizeof buf, &got, nullptr) && got) out.append(buf, got);
    CloseHandle(f);
    return out;
}

// Once a second while the game runs: a stall the runtime reports for report::kHangDumpMs gets a minidump from outside
// (the game may not be able to write its own). One dump per stall; the next stall gets its own.
static void maybe_hang_dump() {
    if (g_run.session.empty()) return;
    report::Status st = report::parse_status(read_text(g_run.session + L"\\status.json"));
    bool consent = report::dump_consent(g_game.dir);
    bool hang = report::take_hang_dump(st, consent), stack = report::take_stack_dump(st, consent);
    if (!hang && !stack) {
        if (st.state != "hang" && st.state != "crash") g_run.dumped = false;
        return;
    }
    if (g_run.dumped) return;
    g_run.dumped = true;
    DWORD pid = st.pid > 0 ? (DWORD)st.pid : GetProcessId(g_run.process);
    HANDLE proc = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid);
    std::string why;
    bool ok = report::dump_process(proc, g_run.in_job ? g_run.job : nullptr,
                                   g_run.session + (hang ? L"\\hang.dmp" : L"\\crash.dmp"), &why);
    if (proc) CloseHandle(proc);
    report::log_line(g_game.dir, std::string(hang ? "hang" : "stack-overflow") + " dump " + (ok ? "written" : "not written (" + why + ")") + " for pid " +
                                     std::to_string(pid) + " after " + std::to_string(st.hang_ms) + " ms");
}

static void wait_all() {
    while (WaitForSingleObject(g_run.process, 1000) == WAIT_TIMEOUT) maybe_hang_dump();
    GetExitCodeProcess(g_run.process, &g_run.code);
    while (g_run.in_job) {
        JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info = {};
        if (!QueryInformationJobObject(g_run.job, JobObjectBasicAccountingInformation, &info, sizeof info, nullptr) ||
            info.ActiveProcesses == 0)
            break;
        maybe_hang_dump();   // a game that restarted itself writes the same status.json, with its own pid
        Sleep(500);
    }
}

static DWORD WINAPI wait_game(void *) {
    wait_all();
    PostMessageW(g_hwnd, WM_APP_GAME_EXIT, 0, 0);
    return 0;
}

static void note_running_slot();
static bool settle_imports(std::string *err);
static std::string stamp_now();
// The setup compiles the game for x86-64-v3; without these instructions lumen.exe ends with no message at all.
static bool cpu_runs_game() {
    __builtin_cpu_init();
    return __builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma") && __builtin_cpu_supports("bmi2");
}
static const char *no_cpu() {
    return tr("Процессор не поддерживает AVX2, FMA и BMI2 (нужен x86-64-v3). Игра на этом компьютере не запустится.",
    "This processor does not support AVX2, FMA and BMI2 (x86-64-v3 is required). The game will not run on this computer.");
}

// The setup (installer\prepare_za.py in the bundled Python) runs without a window; its output goes to logs\prepare.log
// and the reason it stopped to logs\prepare-error.txt. Exit codes: 0 ready, 1 missing, 2 not 2.0.2, 3 build failed,
// 4 extraction failed, 5 this PC or folder. The job object ends the Python and its compilers when Lumen Recast closes.
static std::wstring g_root;   // the folder LumenRecast.exe is in (python, installer, logs and build/lumen-prepare in it)
struct PrepareProc {
    HANDLE process = nullptr, job = nullptr;
};

// A job that ends the process, and what it starts, when the launcher closes or cancels it. Null when there is none: cancel
// then ends the process itself. For a process that is still suspended.
static HANDLE kill_job(HANDLE process) {
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (!job) return nullptr;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim{};
    lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &lim, sizeof lim);
    if (AssignProcessToJobObject(job, process)) return job;
    CloseHandle(job);
    return nullptr;
}

static void close_job(PrepareProc *p) {
    if (p->process) CloseHandle(p->process);
    if (p->job) CloseHandle(p->job);
    *p = PrepareProc();
}

static void end_job(PrepareProc *p) {
    if (!p->process) return;
    if (p->job) TerminateJobObject(p->job, 1);
    else TerminateProcess(p->process, 1);
    WaitForSingleObject(p->process, 5000);
    close_job(p);
}

static bool prepare_start(const std::wstring &tail, PrepareProc *p, std::string *err, int *code) {
    const std::wstring &dir = g_root;
    *code = 5;
    if (!cpu_runs_game()) {
        *err = no_cpu();
        return false;
    }
    std::wstring cmd = L"\"" + dir + L"\\python\\python.exe\" -X utf8 \"" + dir + L"\\installer\\prepare_za.py\" --root \"" +
                       dir + L"\"" + tail;
    CreateDirectoryW((dir + L"\\logs").c_str(), nullptr);
    SECURITY_ATTRIBUTES inherit = {sizeof inherit, nullptr, TRUE};
    HANDLE log = CreateFileW((dir + L"\\logs\\prepare.log").c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                             &inherit, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (log == INVALID_HANDLE_VALUE) {
        *err = tr("Нет прав на запись в папку Lumen Recast. Распакуйте её в обычную папку, не в Program Files.",
               "No permission to write to the Lumen Recast folder. Unpack it into an ordinary folder, not Program Files.");
        return false;
    }
    DeleteFileW((dir + L"\\logs\\prepare-error.txt").c_str());
    std::vector<wchar_t> env;   // the environment, with the Python's output unbuffered so the progress is current
    wchar_t *block = GetEnvironmentStringsW();
    for (wchar_t *e = block; *e; e += wcslen(e) + 1) env.insert(env.end(), e, e + wcslen(e) + 1);
    FreeEnvironmentStringsW(block);
    static const wchar_t kUnbuf[] = L"PYTHONUNBUFFERED=1";
    env.insert(env.end(), kUnbuf, kUnbuf + wcslen(kUnbuf) + 1);
    const wchar_t *ui = lang::english ? L"LUMEN_UI_LANG=en" : L"LUMEN_UI_LANG=ru";   // prepare_za.py's messages
    env.insert(env.end(), ui, ui + wcslen(ui) + 1);
    env.push_back(0);
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(0);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = log;
    PROCESS_INFORMATION pi{};
    BOOL started = CreateProcessW(nullptr, buf.data(), nullptr, nullptr, TRUE,
                                  CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW | CREATE_SUSPENDED, env.data(),
                                  dir.c_str(), &si, &pi);
    CloseHandle(log);
    if (!started) {
        *err = tr("Не удалось запустить установщик: нет python\\python.exe в папке Lumen Recast.",
               "Could not start the setup: python\\python.exe is missing from the Lumen Recast folder.");
        *code = 1;
        return false;
    }
    p->job = kill_job(pi.hProcess);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    p->process = pi.hProcess;
    return true;
}

// The player's explanation of a failed setup: the fixed text the setup wrote, else the exit code.
static std::string prepare_why(DWORD code) {
    std::string why;
    if (FILE *f = _wfopen((g_root + L"\\logs\\prepare-error.txt").c_str(), L"rb")) {
        char text[4096];
        why.assign(text, fread(text, 1, sizeof text, f));
        fclose(f);
    }
    if (why.empty()) why = tr("Установка не удалась (код ", "The setup failed (code ") + std::to_string(code) + ").";
    return why;
}

// Renewed before the game starts, a failure never stops the start: the Z-A move diamonds of a pad played by label,
// which follow the mods and the language (logs\places.log), and the far houses mod when it is on (its distance may
// have changed with an update). Both tools do nothing when nothing changed.
static void refresh_game_files(const std::wstring &game_dir, std::vector<wchar_t> &env) {
    run_tool(exe_dir() + L"\\tools\\make_za_places.py", game_dir, L"places.log", env);
    if (far_houses_on()) run_tool(far_tool(), game_dir, L"far-houses.log", env);
}
static Item *profile_item();

static bool launch_game(std::string *err) {
    if (blocked("game start", nullptr)) {   // tests start the game only through their own launcher
        *err = tr("Тестовый режим: игра не запускается.", "Test mode: the game is not started.");
        return false;
    }
    Game &g = g_game;
    if (!cpu_runs_game()) {
        *err = no_cpu();
        return false;
    }
    note_running_slot();
    if (!settle_imports(err)) return false;
    const mods::Result recovered = mods::recover_interrupted(path_setting("mods_dir", L"mods"));
    if (recovered.status != mods::Status::ok) {
        *err = tr("Не удалось восстановить прерванную установку мода: ",
                  "Could not recover the interrupted mod installation: ") + recovered.detail;
        return false;
    }
    // «Авто»: the size comes from the primary monitor at each start and is written to lumen.ini (auto_res.hpp).
    for (int i = 0; i < kItemCount && g.ini_ok; i++) {
        if (strcmp(g_items[i].key, "output_res") || !g_items[i].value.empty()) continue;
        std::string layout;
        bool nintendo = !(g.ini.get("prompts", &layout) && layout == "xbox");
        Size sz = auto_output_res(GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN), nintendo, 1440);
        std::string v = std::to_string(sz.w) + "x" + std::to_string(sz.h);
        // A window size other than the one written with the last game size was picked in the F1 menu: it stays.
        std::string win, last;
        bool picked = g.ini.get("window_size", &win) && !(g.ini.get("output_res", &last) && win == last);
        g.ini.set("output_res", v, "display");
        if (!picked) g.ini.set("window_size", v, "display");
        g.ini.set("output_res_auto", "1", "display");
        if (g.ini.dirty() && !g.ini.save(g.ini_path)) {
            *err = tr("Не удалось записать ", "Could not write ") + narrow(g.ini_path) + tr(" с авто-размером окна. Снимите защиту с файла.",
                " with the automatic window size. Remove the file's write protection.");
            return false;
        }
    }
    // With profile_dir unset the runtime takes "profile" next to lumen.exe only when that folder exists, else the path
    // set at build time (main.c portable_path), so a first start would put the saves outside the game folder; run.bat
    // avoided it by always setting TOTK_PROFILE_DIR. A profile_dir the player set is created by the runtime itself,
    // parents included (fs_host.c make_dirs).
    std::string set_profile;
    std::wstring profile = g.dir + L"\\profile";
    if (!g.ini.get("profile_dir", &set_profile) && !dir_exists(profile) &&
        !CreateDirectoryW(profile.c_str(), nullptr)) {
        *err = tr("Не удалось создать папку профиля ", "Could not create the profile folder ") + narrow(profile);
        return false;
    }
    // A full path to a folder inside the game folder (an older launcher wrote slots so) stops working when the game
    // folder is moved: written relative from now on.
    if (!set_profile.empty() && g.ini_ok) {
        const std::string rel =
            path_inside(std::filesystem::path(g.dir), std::filesystem::path(widen(set_profile))).u8string();
        if (rel != set_profile) {
            set_profile = rel;
            g.ini.set("profile_dir", rel, "files");
            if (g.ini.dirty() && !g.ini.save(g.ini_path)) g.ini.load(g.ini_path);   // the full path still works here
            if (Item *pi = profile_item()) {
                pi->value = pi->loaded = rel;
                snprintf(pi->buf, sizeof pi->buf, "%s", rel.c_str());
            }
        }
    }
    // The saves are copied before this build touches them for the first time (backup.hpp).
    std::wstring used = set_profile.empty() ? profile : join(g.dir, widen(set_profile));
    WIN32_FILE_ATTRIBUTE_DATA info = {};
    GetFileAttributesExW(game_exe_in(g.dir).c_str(), GetFileExInfoStandard, &info);
    std::string build = std::to_string(info.nFileSizeLow) + " " + std::to_string(info.ftLastWriteTime.dwHighDateTime) +
                        " " + std::to_string(info.ftLastWriteTime.dwLowDateTime);
    std::filesystem::path made;
    std::string why;
    ProfileHold hold(used);
    if (hold.busy()) {
        *err = tr("Этот профиль сохранений уже занят другой копией игры или лаунчера. Закройте её и нажмите «Играть» ещё "
               "раз.",
               "This save profile is in use by another copy of the game or launcher. Close it and press “Play” again.");
        return false;
    }
    const bool copied = backup_saves(used, build, stamp_now(), &made, &why);
    hold.drop();   // the game takes it for itself
    if (!copied) {
        *err = tr("Не удалось сделать копию сохранений в ", "Could not back up the saves to ") + narrow(used) +
               tr("\\backups. Закройте программы, которые могут держать файлы сохранений (антивирус, облачная "
               "синхронизация), и проверьте свободное место. Игра не запущена.",
               "\\backups. Close programs that may hold the save files (antivirus, cloud sync) and check the free space. The game was not started.");
        return false;
    }
    CreateDirectoryW((g.dir + L"\\logs").c_str(), nullptr);
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t stamp[64];
    swprintf(stamp, 64, L"%04u%02u%02u-%02u%02u%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    SECURITY_ATTRIBUTES sa = {sizeof sa, nullptr, TRUE};
    HANDLE log = INVALID_HANDLE_VALUE;
    for (int n = 0; n < 100 && log == INVALID_HANDLE_VALUE; n++) {   // two starts in one second get -1, -2, ...
        g_run.log = g.dir + L"\\logs\\play-" + stamp + (n ? L"-" + std::to_wstring(n) : L"") + L".log";
        log = CreateFileW(g_run.log.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_NEW, FILE_ATTRIBUTE_NORMAL,
                          nullptr);
        if (log == INVALID_HANDLE_VALUE && GetLastError() != ERROR_FILE_EXISTS) break;
    }
    if (log == INVALID_HANDLE_VALUE) {
        *err = tr("Не удалось создать лог ", "Could not create the log ") + narrow(g_run.log);
        return false;
    }
    std::vector<wchar_t> env = clean_env();
    // The bundled Python for the first-start shader preparation (runtime/boot.c prep_splash_start).
    std::wstring py = exe_dir() + L"\\python\\python.exe";
    if (file_exists(py)) {
        std::wstring py_var = L"LUMEN_PYTHON=" + py;
        env.insert(env.end(), py_var.begin(), py_var.end());
        env.push_back(0);
    }
    // Crash and hang reports (report.hpp): the session folder of this start, and whether a minidump may be taken.
    g_run.session = report::new_session_dir(g.dir, GetCurrentProcessId());
    if (!g_run.session.empty()) {
        std::wstring sess = L"LUMEN_SESSION_DIR=" + g_run.session;
        env.insert(env.end(), sess.begin(), sess.end());
        env.push_back(0);
        if (report::dump_consent(g.dir)) {
            static const wchar_t kDump[] = L"LUMEN_REPORT_DUMP=1";
            env.insert(env.end(), kDump, kDump + wcslen(kDump) + 1);
        }
    }
    env.push_back(0);
    if (env.size() == 1) env.push_back(0);
    refresh_game_files(g.dir, env);   // with the game's environment: the settings it will see

    std::wstring exe = game_exe_in(g.dir);
    std::wstring cmd = L"\"" + exe + L"\"";
    STARTUPINFOW si = {};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = log;
    PROCESS_INFORMATION pi = {};
    g_run.job = CreateJobObjectW(nullptr, nullptr);
    BOOL ok = CreateProcessW(exe.c_str(), &cmd[0], nullptr, nullptr, TRUE,
                             CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW | CREATE_SUSPENDED, env.data(),
                             g.dir.c_str(), &si, &pi);
    CloseHandle(log);
    if (!ok) {
        *err = tr("Не удалось запустить игру (ошибка ", "Could not start the game (error ") + std::to_string(GetLastError()) + ")";
        CloseHandle(g_run.job);
        g_run.job = nullptr;
        return false;
    }
    g_run.in_job = g_run.job && AssignProcessToJobObject(g_run.job, pi.hProcess);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    g_run.process = pi.hProcess;
    g_run.running = true;
    g_run.finished = false;
    if (g_hwnd) CloseHandle(CreateThread(nullptr, 0, wait_game, nullptr, 0, nullptr));
    return true;
}

// ---------------------------------------------------------------------------------------------------- images (WIC)

static IWICImagingFactory *wic() {
    static IWICImagingFactory *f;
    if (!f) CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f));
    return f;
}

static bool image_load(const std::wstring &path, std::vector<unsigned char> *px, UINT *w, UINT *h) {
    IWICImagingFactory *f = wic();
    if (!f) return false;
    IWICBitmapDecoder *dec = nullptr;
    IWICBitmapFrameDecode *frame = nullptr;
    IWICFormatConverter *conv = nullptr;
    bool ok = SUCCEEDED(f->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                                     WICDecodeMetadataCacheOnDemand, &dec)) &&
              SUCCEEDED(dec->GetFrame(0, &frame)) && SUCCEEDED(f->CreateFormatConverter(&conv)) &&
              SUCCEEDED(conv->Initialize(frame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0,
                                         WICBitmapPaletteTypeCustom)) &&
              SUCCEEDED(conv->GetSize(w, h));
    if (ok) {
        px->resize((size_t)*w * *h * 4);
        ok = SUCCEEDED(conv->CopyPixels(nullptr, *w * 4, (UINT)px->size(), px->data()));
    }
    if (conv) conv->Release();
    if (frame) frame->Release();
    if (dec) dec->Release();
    return ok;
}

static bool png_save(const std::wstring &path, const unsigned char *rgba, UINT w, UINT h, UINT pitch) {
    IWICImagingFactory *f = wic();
    if (!f) return false;
    IWICStream *stream = nullptr;
    IWICBitmapEncoder *enc = nullptr;
    IWICBitmapFrameEncode *frame = nullptr;
    IPropertyBag2 *props = nullptr;
    GUID fmt = GUID_WICPixelFormat32bppRGBA;
    bool ok = SUCCEEDED(f->CreateStream(&stream)) &&
              SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
              SUCCEEDED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
              SUCCEEDED(enc->Initialize(stream, WICBitmapEncoderNoCache)) &&
              SUCCEEDED(enc->CreateNewFrame(&frame, &props)) && SUCCEEDED(frame->Initialize(props)) &&
              SUCCEEDED(frame->SetSize(w, h)) && SUCCEEDED(frame->SetPixelFormat(&fmt));
    if (ok) {
        std::vector<unsigned char> rows((size_t)w * h * 4);
        bool bgra = fmt != GUID_WICPixelFormat32bppRGBA;   // the PNG encoder may only take BGRA
        for (UINT y = 0; y < h; y++)
            for (UINT x = 0; x < w; x++) {
                const unsigned char *s = rgba + (size_t)y * pitch + x * 4;
                unsigned char *d = &rows[((size_t)y * w + x) * 4];
                d[0] = bgra ? s[2] : s[0];
                d[1] = s[1];
                d[2] = bgra ? s[0] : s[2];
                d[3] = 255;
            }
        ok = SUCCEEDED(frame->WritePixels(h, w * 4, (UINT)rows.size(), rows.data())) &&
             SUCCEEDED(frame->Commit()) && SUCCEEDED(enc->Commit());
    }
    if (props) props->Release();
    if (frame) frame->Release();
    if (enc) enc->Release();
    if (stream) stream->Release();
    return ok;
}

// ---------------------------------------------------------------------------------------------------- D3D11

static ID3D11Device *g_dev;
static ID3D11DeviceContext *g_ctx;
static IDXGISwapChain *g_swap;
static ID3D11RenderTargetView *g_rtv;
static ID3D11ShaderResourceView *g_bg;   // the start picture, when the game folder has one
static float g_bg_w, g_bg_h;

static void make_rtv() {
    ID3D11Texture2D *back = nullptr;
    g_swap->GetBuffer(0, IID_PPV_ARGS(&back));
    g_dev->CreateRenderTargetView(back, nullptr, &g_rtv);
    back->Release();
}

static bool make_device(HWND hwnd) {
    D3D_FEATURE_LEVEL got, want[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    if (!hwnd)
        return SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, want, 2, D3D11_SDK_VERSION,
                                           &g_dev, &got, &g_ctx)) ||
               SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, want, 2, D3D11_SDK_VERSION,
                                           &g_dev, &got, &g_ctx));
    DXGI_SWAP_CHAIN_DESC sd = {};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, want, 2,
                                               D3D11_SDK_VERSION, &sd, &g_swap, &g_dev, &got, &g_ctx);
    if (FAILED(hr))
        hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, want, 2, D3D11_SDK_VERSION, &sd,
                                           &g_swap, &g_dev, &got, &g_ctx);
    if (FAILED(hr)) return false;
    make_rtv();
    return true;
}

static void load_background() {
    static const wchar_t *const names[] = {L"launcher-bg.png", L"launcher-bg.jpg", L"launcher-bg.jpeg"};
    for (const std::wstring &where : {g_game.dir, exe_dir()})
    for (const wchar_t *n : names) {
        std::vector<unsigned char> px;
        UINT w, h;
        if (!file_exists(where + L"\\" + n) || !image_load(where + L"\\" + n, &px, &w, &h)) continue;
        D3D11_TEXTURE2D_DESC d = {};
        d.Width = w;
        d.Height = h;
        d.MipLevels = d.ArraySize = 1;
        d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_IMMUTABLE;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init = {px.data(), w * 4, 0};
        ID3D11Texture2D *tex = nullptr;
        if (FAILED(g_dev->CreateTexture2D(&d, &init, &tex))) continue;
        g_dev->CreateShaderResourceView(tex, nullptr, &g_bg);
        tex->Release();
        g_bg_w = (float)w;
        g_bg_h = (float)h;
        return;
    }
}

// ---------------------------------------------------------------------------------------------------- look

static ImFont *f_body, *f_small, *f_title, *f_head, *f_button, *f_status;
static const ImU32 C_GOLD = IM_COL32(226, 180, 81, 255), C_INK = IM_COL32(233, 230, 221, 255),
                   C_DIM = IM_COL32(160, 166, 178, 255), C_OK = IM_COL32(158, 224, 181, 255),
                   C_WARN = IM_COL32(243, 184, 143, 255), C_BAD = IM_COL32(255, 140, 130, 255);

static void load_fonts(float scale) {
    ImGuiIO &io = ImGui::GetIO();
    ImFontGlyphRangesBuilder b;
    b.AddRanges(io.Fonts->GetGlyphRangesCyrillic());
    static const ImWchar extra[] = {0x2010, 0x2027, 0x2190, 0x2193, 0};
    b.AddRanges(extra);
    static ImVector<ImWchar> ranges;
    ranges.clear();
    b.BuildRanges(&ranges);
    wchar_t win[MAX_PATH];
    GetWindowsDirectoryW(win, MAX_PATH);
    std::string fonts = narrow(win) + "\\Fonts\\";
    auto pick = [&](const char *a, const char *b2) {
        std::string p = fonts + a;
        if (file_exists(widen(p))) return p;
        return fonts + b2;
    };
    std::string regular = pick("segoeui.ttf", "arial.ttf"), bold = pick("segoeuib.ttf", "arialbd.ttf"),
                semi = pick("seguisb.ttf", "arialbd.ttf");
    auto add = [&](const std::string &p, float px) -> ImFont * {
        if (!file_exists(widen(p))) return nullptr;
        return io.Fonts->AddFontFromFileTTF(p.c_str(), px * scale, nullptr, ranges.Data);
    };
    f_body = add(regular, 19);
    f_small = add(regular, 15.5f);
    f_head = add(semi, 25);
    f_title = add(bold, 64);
    f_button = add(semi, 21);
    f_status = add(regular, 17);
    if (!f_body) f_body = f_small = f_head = f_title = f_button = io.Fonts->AddFontDefault();
    if (!f_button) f_button = f_body;
    if (!f_status) f_status = f_body;
    io.FontDefault = f_body;
}

static void set_style(float scale) {
    ImGuiStyle &s = ImGui::GetStyle();
    s = ImGuiStyle();
    ImGui::StyleColorsDark(&s);
    s.WindowRounding = 0;
    s.FrameRounding = 8;
    s.GrabRounding = 6;
    s.ChildRounding = 8;
    s.PopupRounding = 8;
    s.FramePadding = ImVec2(12, 8);
    s.ItemSpacing = ImVec2(10, 10);
    s.WindowBorderSize = 0;
    s.ChildBorderSize = 0;
    s.ScrollbarSize = 8;
    s.ScrollbarRounding = 4;
    ImVec4 *c = s.Colors;
    c[ImGuiCol_Text] = ImColor(C_INK);
    c[ImGuiCol_TextDisabled] = ImColor(C_DIM);
    c[ImGuiCol_WindowBg] = ImVec4(0.11f, 0.12f, 0.15f, 1);
    c[ImGuiCol_ChildBg] = ImVec4(0.11f, 0.13f, 0.16f, 0.985f);
    c[ImGuiCol_PopupBg] = ImVec4(0.13f, 0.15f, 0.18f, 0.99f);
    c[ImGuiCol_FrameBg] = ImVec4(0.20f, 0.22f, 0.27f, 1);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.25f, 0.28f, 0.34f, 1);
    c[ImGuiCol_FrameBgActive] = ImVec4(0.29f, 0.32f, 0.39f, 1);
    c[ImGuiCol_Button] = ImVec4(0.20f, 0.23f, 0.27f, 1);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.27f, 0.30f, 0.36f, 1);
    c[ImGuiCol_ButtonActive] = ImVec4(0.32f, 0.36f, 0.43f, 1);
    c[ImGuiCol_Header] = ImVec4(0.17f, 0.20f, 0.26f, 1);
    c[ImGuiCol_HeaderHovered] = ImVec4(0.27f, 0.30f, 0.36f, 1);
    c[ImGuiCol_HeaderActive] = ImVec4(0.32f, 0.36f, 0.43f, 1);
    c[ImGuiCol_CheckMark] = ImColor(C_GOLD);
    c[ImGuiCol_SliderGrab] = ImColor(C_GOLD);
    c[ImGuiCol_SliderGrabActive] = ImVec4(0.95f, 0.78f, 0.40f, 1);
    c[ImGuiCol_NavCursor] = ImVec4(1, 1, 1, 0.95f);   // white: visible around the gold button and the dark ones
    c[ImGuiCol_Separator] = ImVec4(0.21f, 0.23f, 0.28f, 1);
    s.ScaleAllSizes(scale);
}

// The default picture when the game folder has no launcher-bg.png: a city at dusk drawn from rectangles, laid out on
// a 1600x900 canvas and fitted to cover the window.
static void draw_city(ImDrawList *dl, ImVec2 size) {
    float k = std::max(size.x / 1600.0f, size.y / 900.0f);
    ImVec2 o((size.x - 1600 * k) * 0.5f, (size.y - 900 * k) * 0.5f);
    auto P = [&](float x, float y) { return ImVec2(o.x + x * k, o.y + y * k); };
    ImU32 top = IM_COL32(11, 16, 38, 255), mid = IM_COL32(42, 35, 80, 255), low = IM_COL32(217, 138, 74, 255);
    dl->AddRectFilledMultiColor(P(0, 0), P(1600, 495), top, top, mid, mid);
    dl->AddRectFilledMultiColor(P(0, 495), P(1600, 900), mid, mid, low, low);
    for (int i = 56; i > 0; i--)   // the glow behind the tower: many faint discs read as a smooth falloff
        dl->AddCircleFilled(P(1090, 540), 10.0f * i * k, IM_COL32(255, 217, 138, 3), 96);
    dl->AddQuadFilled(P(1085, 190), P(1105, 190), P(1135, 560), P(1055, 560), IM_COL32(16, 21, 43, 255));
    dl->AddCircleFilled(P(1095, 192), 46 * k, IM_COL32(255, 242, 196, 46), 48);
    dl->AddCircleFilled(P(1095, 192), 14 * k, IM_COL32(255, 242, 196, 255), 32);
    static const float B[][4] = {{0, 560, 180, 340},   {170, 600, 140, 300}, {300, 520, 120, 380},
                                 {410, 640, 160, 260}, {560, 480, 110, 420}, {660, 590, 150, 310},
                                 {800, 430, 90, 470},  {880, 560, 170, 340}, {1040, 540, 110, 360},
                                 {1150, 620, 150, 280}, {1290, 540, 130, 360}, {1410, 600, 190, 300}};
    unsigned seed = 12345;
    for (auto &b : B) {
        dl->AddRectFilledMultiColor(P(b[0], b[1]), P(b[0] + b[2], b[1] + b[3]), IM_COL32(21, 27, 54, 255),
                                    IM_COL32(21, 27, 54, 255), IM_COL32(7, 9, 15, 255), IM_COL32(7, 9, 15, 255));
        for (float y = b[1] + 12; y + 9 < b[1] + b[3] - 20; y += 30)
            for (float x = b[0] + 7; x + 6 < b[0] + b[2] - 4; x += 22) {
                seed = seed * 1103515245u + 12345u;
                if ((seed >> 16) % 5 < 2) continue;   // some windows dark
                int a = 70 + (int)((seed >> 8) % 90);
                dl->AddRectFilled(P(x, y), P(x + 6, y + 9), IM_COL32(255, 210, 122, a));
            }
    }
    dl->AddRectFilled(P(0, 830), P(1600, 900), IM_COL32(5, 7, 12, 255));
}

// shift moves the picture up by that many pixels (the start screen does it when its column needs the room).
static void draw_background(ImDrawList *dl, ImVec2 size, float shade, float shift = 0) {
    if (g_bg) {
        float k = std::max(size.x / g_bg_w, size.y / g_bg_h);
        ImVec2 sz(g_bg_w * k, g_bg_h * k), o((size.x - sz.x) * 0.5f, (size.y - sz.y) * 0.5f - shift);
        dl->AddImage((ImTextureID)(intptr_t)g_bg, o, ImVec2(o.x + sz.x, o.y + sz.y));
    } else {
        draw_city(dl, size);
    }
    if (shade > 0) dl->AddRectFilled(ImVec2(0, 0), size, IM_COL32(8, 10, 16, (int)(shade * 255)));
}

static void pill(const char *text, ImU32 fg, ImU32 bg) {
    ImVec2 ts = f_small->CalcTextSizeA(f_small->FontSize, FLT_MAX, 0, text);
    ImVec2 pad(10 * ImGui::GetStyle().FramePadding.x / 12, 4);
    ImVec2 p = ImGui::GetCursorScreenPos(), q(p.x + ts.x + pad.x * 2, p.y + ts.y + pad.y * 2);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, q, bg, 6);
    dl->AddText(f_small, f_small->FontSize, ImVec2(p.x + pad.x, p.y + pad.y), fg, text);
    ImGui::Dummy(ImVec2(q.x - p.x, q.y - p.y));
}

// The two button kinds of the launcher, one corner radius (style FrameRounding, 8 px at 100 %):
// primary: soft gold with dark text, lighter on hover; secondary: dark and see-through with a thin outline that turns
// brighter on hover. Keyboard and gamepad focus draw the gold nav cursor around either (set_style).
static bool button(const char *label, bool primary, float width, float height = 0) {
    float s = ImGui::GetStyle().FrameRounding / 8.0f;
    if (primary) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.89f, 0.72f, 0.36f, 1));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.96f, 0.81f, 0.48f, 1));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.82f, 0.64f, 0.29f, 1));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.11f, 0.09f, 0.04f, 1));
    } else {
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, std::max(1.0f, s));
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.07f, 0.09f, 0.13f, 0.72f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.12f, 0.15f, 0.20f, 0.86f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.19f, 0.22f, 0.29f, 0.92f));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1, 1, 1, 0.28f));
    }
    bool hit = ImGui::Button(label, ImVec2(width, height));
    if (!primary && ImGui::IsItemHovered())
        ImGui::GetWindowDrawList()->AddRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), IM_COL32(255, 255, 255, 170),
                                            ImGui::GetStyle().FrameRounding, 0, std::max(1.0f, s));
    ImGui::PopStyleColor(4);
    if (!primary) ImGui::PopStyleVar();
    return hit;
}

// ---------------------------------------------------------------------------------------------------- screens

enum Screen { S_START, S_SETTINGS, S_SETUP };
static void report_controls(ImVec2 size, float s);   // the start screen's report button and dump switch (below)
static void crash_window(ImVec2 size, float s);      // why the game ended (below, with the reports)
static Screen g_screen = S_START;
static int g_page = P_MAIN;
static std::string g_message;   // one line under the buttons: errors and results
static bool g_message_bad;
static double g_message_until;

static void say(const std::string &m, bool bad) {
    g_message = m;
    g_message_bad = bad;
    g_message_until = ImGui::GetTime() + (bad ? 1e9 : 4.0);
}

static bool unsaved() {
    for (int i = 0; i < kItemCount; i++)
        if (g_items[i].kind != K_FIXED && g_items[i].value != g_items[i].loaded) return true;
    return bind_changed(g_binds);
}

static bool mods_busy();
static void play() {
    std::string err;
    if (mods_busy()) return say(tr("Дождитесь конца установки мода.", "Wait for the mod installation to finish."), true);
    if (!save_model(&err)) return say(err, true);
    if (!g_game.problems.empty()) return say(tr("Игру нельзя запустить: не хватает файлов (см. список).",
                "The game cannot start: files are missing (see the list)."), true);
    if (!launch_game(&err)) return say(err, true);
    say(tr("Игра запущена. Лог: ", "The game is running. Log: ") + narrow(g_run.log), false);
    if (g_hwnd) ShowWindow(g_hwnd, SW_HIDE);
}

static void message_line() {
    if (g_message.empty() || ImGui::GetTime() > g_message_until) return;
    ImGui::PushFont(f_small);
    ImGui::PushStyleColor(ImGuiCol_Text, ImColor(g_message_bad ? C_BAD : C_OK).Value);
    ImGui::TextWrapped("%s", g_message.c_str());
    ImGui::PopStyleColor();
    ImGui::PopFont();
}

// The status under the start buttons: files found, DLAA, the last game's exit, the missing files and the message line.
// x is the left edge of the block, wrap its width.
static void start_status(float x, float wrap) {
    if (!g_game.installed) pill(tr("игра не установлена", "game not installed"), C_WARN, IM_COL32(74, 46, 26, 230));
    else if (g_game.problems.empty() && g_game.outdated)
        pill(tr("игра собрана другой версией: установите заново", "built by another version: reinstall"), C_WARN,
             IM_COL32(74, 46, 26, 230));
    else if (g_game.problems.empty()) pill(tr("файлы игры найдены", "game files found"), C_OK, IM_COL32(32, 69, 47, 230));
    else pill(tr("не хватает файлов", "files missing"), C_WARN, IM_COL32(74, 46, 26, 230));
    ImGui::SameLine();
    std::string dlaa = fsr3_on() && eff(g_items[4]) == "1" ? tr("FSR 3.1 включён", "FSR 3.1 on")
                       : !g_game.has_dlss_dll ? tr("DLAA: нет nvngx_dlss.dll", "DLAA: no nvngx_dlss.dll")
                       : !g_game.has_nvidia ? tr("DLAA: нужна видеокарта NVIDIA", "DLAA: needs an NVIDIA card")
                       : eff(g_items[4]) == "1" ? tr("DLAA включён", "DLAA on") : tr("DLAA выключен", "DLAA off");
    pill(dlaa.c_str(), C_INK, IM_COL32(51, 57, 63, 230));
    if (g_run.finished) {
        ImGui::SameLine();
        std::string r = g_run.code == 0 ? tr("игра закрыта", "game closed") : tr("игра завершилась с кодом ", "game exited with code ") + std::to_string(g_run.code);
        pill(r.c_str(), g_run.code == 0 ? C_INK : C_WARN, IM_COL32(51, 57, 63, 230));
    }
    if (g_game.installed && !g_game.problems.empty()) {   // one wrapped line, so the block stays under the picture's logo
        std::string all;
        for (const std::string &p : g_game.problems) all += (all.empty() ? "" : "; ") + p;
        ImGui::PushFont(f_small);
        ImGui::PushTextWrapPos(x + wrap);
        ImGui::PushStyleColor(ImGuiCol_Text, ImColor(C_WARN).Value);
        ImGui::TextWrapped(tr("%s. Положите файлы в папку игры, см. README.md.",
                "%s. Put the files into the game folder, see README.md."), all.c_str());
        ImGui::PopStyleColor();
        ImGui::PopTextWrapPos();
        ImGui::PopFont();
    }
    if (g_run.finished && g_run.code != 0 && ImGui::SmallButton(tr("Открыть лог", "Open log")))
        open_path(g_run.log.c_str());
    ImGui::PushTextWrapPos(x + wrap);
    message_line();
    ImGui::PopTextWrapPos();
}

static void screen_start(ImVec2 size, float s) {
    const std::string version = version_line();
    ImDrawList *bg = ImGui::GetBackgroundDrawList();
    draw_background(bg, size, 0);
    // left shade under the text: dark at the edge, clear past the middle
    bg->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(size.x * 0.62f, size.y), IM_COL32(6, 8, 16, 225),
                                IM_COL32(6, 8, 16, 0), IM_COL32(6, 8, 16, 0), IM_COL32(6, 8, 16, 225));
    ImVec2 vs = f_small->CalcTextSizeA(f_small->FontSize, FLT_MAX, 0, version.c_str());
    bg->AddText(f_small, f_small->FontSize, ImVec2(size.x - vs.x - 18 * s, 14 * s), IM_COL32(207, 200, 182, 255),
                version.c_str());

    float left = std::max(32 * s, size.x * 0.06f), bw = 300 * s;
    float block = f_title->FontSize + f_body->FontSize * 1.6f + (ImGui::GetFrameHeight() + 10 * s) * 3 +
                  f_small->FontSize * 2.5f + 40 * s;
    if (!g_game.problems.empty()) block += (f_small->FontSize + 10 * s) * 2;
    if (!g_message.empty()) block += f_small->FontSize * 2.4f;
    ImGui::SetCursorPos(ImVec2(left, std::max(24 * s, size.y - block - size.y * 0.07f)));
    ImGui::BeginGroup();
    ImGui::PushFont(f_title);
    ImGui::TextUnformatted("Lumen Recast");
    ImGui::PopFont();
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.81f, 0.78f, 0.71f, 1));
    ImGui::TextUnformatted(tr("Неофициальный PC-порт Pokémon Legends Z-A", "Unofficial PC port of Pokémon Legends Z-A"));
    ImGui::PopStyleColor();
    ImGui::Dummy(ImVec2(0, 10 * s));
    ImGui::BeginDisabled(g_run.running);
    if (!g_game.installed) {
        if (button(tr("Установить игру", "Install the game"), true, bw)) g_screen = S_SETUP;
    } else if (button(g_run.running ? tr("Игра запущена", "Game is running") : tr("Играть", "Play"), true, bw)) play();
    ImGui::EndDisabled();
    if (button(tr("Настройки перед игрой", "Settings before playing"), false, bw)) g_screen = S_SETTINGS;
    if (button(tr("Выход", "Exit"), false, bw)) PostQuitMessage(0);
    ImGui::Dummy(ImVec2(0, 4 * s));
    start_status(left, 640 * s);
    if (g_game.installed && !g_run.running && ImGui::SmallButton(tr("Установить заново", "Reinstall"))) g_screen = S_SETUP;
    ImGui::EndGroup();
}

// The start screen over the player's picture (launcher-bg.png): the key art carries the "LUMEN RECAST" logo in its lower
// middle, so there is no text title. Under the logo, centred: the subtitle, one wide "Играть", a smaller outlined
// "Настройки" below it and a quiet status line; the window's own close button is the way out. The block is placed by
// fractions of the picture's height, so it follows the picture's cover fit, and lifted when the window is short.
static void screen_start_art(ImVec2 size, float s) {
    const std::string version = version_line();
    ImDrawList *bg = ImGui::GetBackgroundDrawList();
    float k = std::max(size.x / g_bg_w, size.y / g_bg_h), top = (size.y - g_bg_h * k) * 0.5f, ih = g_bg_h * k;
    // A column anchored under the logo: the subtitle just below the logo's underline (about 0.75 of the picture's
    // height), then the buttons and the status. When the window is too short for it (a small window, 125-150 %
    // display scale), the whole column shrinks by one factor c instead of running onto the logo or off the bottom;
    // only below the smallest factor does it move up.
    float sub_px = f_body->FontSize, stat_px = f_status->FontSize;
    float sub_gap = 26 * s, play_h0 = 48 * s, gap0 = 10 * s, set_h0 = ImGui::GetFrameHeight(), st_gap0 = 14 * s;
    float msg = g_message.empty() ? 0 : (f_small->FontSize + ImGui::GetStyle().ItemSpacing.y) * 2;
    // the small button under the status, which was drawn past the bottom edge of a 1280x720 window
    if (g_game.installed && !g_run.running) msg += ImGui::GetFontSize() + 6 * s + ImGui::GetStyle().ItemSpacing.y;
    float need = sub_px + sub_gap + play_h0 + gap0 + set_h0 + st_gap0 + stat_px + msg + 16 * s;
    float sub_y = top + ih * 0.752f, avail = size.y - sub_y;
    // gaps shrink freely; text and buttons stay at least 0.9 of their size, so they stay readable
    float c = avail >= need ? 1.0f : std::max(0.5f, avail / need), cf = std::max(c, 0.9f);
    float used = (sub_px + stat_px) * cf + (play_h0 + set_h0) * cf + (sub_gap + gap0 + st_gap0 + 16 * s) * c + msg;
    // Text and buttons do not shrink further: the picture moves up instead (its top is cropped), so the logo keeps
    // its size and nothing is drawn over it.
    float shift = std::max(0.0f, sub_y + used - size.y);
    top -= shift;
    sub_y -= shift;
    draw_background(bg, size, 0, shift);
    // a soft fall to dark: light over the square's reflections around the logo, darker under the buttons
    ImU32 c0 = IM_COL32(6, 8, 16, 0), c1 = IM_COL32(6, 8, 16, 105), c2 = IM_COL32(6, 8, 16, 200);
    float fade = std::min(size.y * 0.70f, sub_y - 40 * s);
    bg->AddRectFilledMultiColor(ImVec2(0, fade), ImVec2(size.x, size.y * 0.86f), c0, c0, c1, c1);
    bg->AddRectFilledMultiColor(ImVec2(0, size.y * 0.86f), size, c1, c1, c2, c2);
    if (shift > 0) {   // the moved picture ends above the window's bottom: fade its edge into solid dark
        float edge = top + ih;
        ImU32 solid = IM_COL32(6, 8, 16, 255);
        ImU32 clear = IM_COL32(6, 8, 16, 0);
        bg->AddRectFilledMultiColor(ImVec2(0, edge - 70 * s), ImVec2(size.x, edge), clear, clear, solid, solid);
        bg->AddRectFilled(ImVec2(0, edge), size, solid);
    }
    ImVec2 vs = f_small->CalcTextSizeA(f_small->FontSize, FLT_MAX, 0, version.c_str());
    bg->AddText(f_small, f_small->FontSize, ImVec2(size.x - vs.x - 18 * s, size.y - vs.y - 12 * s),
                IM_COL32(170, 168, 160, 255), version.c_str());

    const char *sub = tr("Неофициальный PC-порт Pokémon Legends Z-A", "Unofficial PC port of Pokémon Legends Z-A");
    ImVec2 ts = f_body->CalcTextSizeA(sub_px * cf, FLT_MAX, 0, sub);
    bg->AddText(f_body, sub_px * cf, ImVec2((size.x - ts.x) * 0.5f, sub_y), IM_COL32(236, 232, 222, 255), sub);

    float by = sub_y + sub_px * cf + sub_gap * c, play_h = play_h0 * cf, play_w = std::min(340 * s * cf, size.x - 48 * s);
    float gap = gap0 * c, set_h = set_h0 * cf, set_w = std::min(200 * s * cf, play_w);
    ImGui::SetWindowFontScale(cf);

    // the one main action: wide, soft gold, dark text
    ImGui::SetCursorPos(ImVec2((size.x - play_w) * 0.5f, by));
    ImGui::BeginDisabled(g_run.running);
    ImGui::PushFont(f_button);
    if (!g_game.installed) {
        if (button(tr("Установить игру", "Install the game"), true, play_w, play_h)) g_screen = S_SETUP;
    } else if (button(g_run.running ? tr("Игра запущена", "Game is running") : tr("Играть", "Play"), true, play_w, play_h)) play();
    ImGui::SetItemDefaultFocus();   // a gamepad's A starts the game without moving first
    ImGui::PopFont();
    ImGui::EndDisabled();

    // the secondary action: dark, with a thin see-through outline
    ImGui::SetCursorPos(ImVec2((size.x - set_w) * 0.5f, by + play_h + gap));
    if (button(tr("Настройки", "Settings"), false, set_w, set_h)) g_screen = S_SETTINGS;
    ImGui::SetWindowFontScale(1);

    // one calm status line; the file details only when something is missing
    std::string st = g_game.problems.empty() ? tr("Готово к запуску", "Ready to play") : tr("Не хватает:", "Missing:");
    for (size_t i = 0; i < g_game.problems.size(); i++) {   // each problem without its leading "нет "
        const std::string &p = g_game.problems[i];
        st += (i ? ", " : " ") + (p.compare(0, 7, tr("нет ", "no ")) == 0 ? p.substr(7) : p);
    }
    if (!g_game.installed) st = tr("Игра не установлена", "The game is not installed");
    else if (g_game.outdated && g_game.problems.empty())
        st = tr("Игра собрана другой версией: нажмите «Установить заново»",
                "The game was built by another version: press “Reinstall”");
    else if (fsr3_on() && eff(g_items[4]) == "1") st += " · FSR 3.1";
    else if (g_game.has_dlss && eff(g_items[4]) == "1") st += " · DLAA";   // DLAA is on by default: no note without it
    if (g_run.finished)
        st += g_run.code == 0 ? tr(" · игра закрыта", " · game closed") : tr(" · игра завершилась с кодом ", " · game exited with code ") + std::to_string(g_run.code);
    ImU32 dot = g_game.problems.empty() && !g_game.outdated && (!g_run.finished || g_run.code == 0) ? IM_COL32(126, 200, 150, 255) : C_WARN;
    float sy = by + play_h + gap + set_h + st_gap0 * c, r = 4 * s * cf;
    ImVec2 sts = f_status->CalcTextSizeA(stat_px * cf, FLT_MAX, 0, st.c_str());
    float sx = (size.x - (sts.x + r * 2 + 8 * s)) * 0.5f;
    bg->AddCircleFilled(ImVec2(sx + r, sy + sts.y * 0.5f), r, dot, 16);
    bg->AddText(f_status, stat_px * cf, ImVec2(sx + r * 2 + 8 * s, sy), IM_COL32(234, 230, 220, 255), st.c_str());
    float wrap = std::min(560 * s, size.x - 48 * s), wx = (size.x - wrap) * 0.5f;
    ImGui::SetCursorPos(ImVec2(wx, sy + sts.y + 6 * s));
    ImGui::BeginGroup();
    if (g_run.finished && g_run.code != 0 && ImGui::SmallButton(tr("Открыть лог", "Open log")))
        open_path(g_run.log.c_str());
    if (g_game.installed && !g_run.running) {   // centred like the rest of the column
        const char *again = tr("Установить заново", "Reinstall");
        ImGui::SetCursorPosX((size.x - ImGui::CalcTextSize(again).x - ImGui::GetStyle().FramePadding.x * 2) * 0.5f);
        if (ImGui::SmallButton(again)) g_screen = S_SETUP;
    }
    ImGui::PushTextWrapPos(wx + wrap);
    message_line();
    ImGui::PopTextWrapPos();
    ImGui::EndGroup();
}

static bool pick_folder(std::string *out) {
    if (blocked("file dialog", nullptr)) return false;
    IFileOpenDialog *d = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return false;
    DWORD opt = 0;
    d->GetOptions(&opt);
    d->SetOptions(opt | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    bool ok = false;
    if (SUCCEEDED(d->Show(g_hwnd))) {
        IShellItem *it = nullptr;
        wchar_t *path = nullptr;
        if (SUCCEEDED(d->GetResult(&it)) && SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
            *out = narrow(path);
            CoTaskMemFree(path);
            ok = true;
        }
        if (it) it->Release();
    }
    d->Release();
    return ok;
}

static bool pick_zip(std::string *out) {
    if (blocked("file dialog", nullptr)) return false;
    IFileOpenDialog *d = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return false;
    const COMDLG_FILTERSPEC kZip[] = {{tr(L"Сохранение (zip, lumensave)", L"Save (zip, lumensave)"), L"*.zip;*.lumensave"}, {tr(L"Все файлы",
                L"All files"), L"*.*"}};
    d->SetFileTypes(2, kZip);
    DWORD opt = 0;
    d->GetOptions(&opt);
    d->SetOptions(opt | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST);
    bool ok = false;
    if (SUCCEEDED(d->Show(g_hwnd))) {
        IShellItem *it = nullptr;
        wchar_t *path = nullptr;
        if (SUCCEEDED(d->GetResult(&it)) && SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
            *out = narrow(path);
            CoTaskMemFree(path);
            ok = true;
        }
        if (it) it->Release();
    }
    d->Release();
    return ok;
}

static void row_label(const Item &it) {
    ImGui::TextUnformatted(it.label);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() - ImGui::GetStyle().ItemSpacing.y * 0.7f);   // hint under its label
    ImGui::PushFont(f_small);
    ImGui::PushStyleColor(ImGuiCol_Text, ImColor(C_DIM).Value);
    ImGui::TextWrapped("%s", it.hint.get());
    ImGui::PopStyleColor();
    ImGui::PopFont();
}

static void row_widget(Item &it, float s) {
    ImGui::PushID(it.key);
    ImGui::SetNextItemWidth(-FLT_MIN);
    std::string cur = eff(it);
    switch (it.kind) {
    case K_BOOL: {
        bool on = cur == "1";
        bool dis = !strcmp(it.key, "dlaa") && !g_game.has_dlss;
        ImGui::BeginDisabled(dis);
        if (ImGui::Checkbox(on ? tr("Включено", "On") : tr("Выключено", "Off"), &on)) it.value = on ? "1" : "0";
        ImGui::EndDisabled();
        if (dis) {
            ImGui::PushFont(f_small);
            ImGui::TextColored(ImColor(C_WARN).Value, "%s", !g_game.has_dlss_dll ? tr("нет nvngx_dlss.dll рядом с игрой",
                "no nvngx_dlss.dll next to the game")
                                                                         : tr("нужна видеокарта NVIDIA RTX",
                "needs an NVIDIA RTX graphics card"));
            ImGui::PopFont();
        }
        break;
    }
    case K_CHOICE: {
        bool mode = !strcmp(it.key, "dlss"), fsr = mode && fsr3_on();
        const Choice *choices = fsr ? kFsrModes : it.choices;
        const char *preview = cur.c_str();
        for (int i = 0; i < it.n_choices; i++)
            if (cur == choices[i].value) preview = choices[i].label;
        bool dis = mode && !fsr && !g_game.has_dlss;   // DLSS needs nvngx_dlss.dll and an NVIDIA adapter
        ImGui::BeginDisabled(dis);
        if (ImGui::BeginCombo("##v", preview)) {
            for (int i = 0; i < it.n_choices; i++) {
                bool sel = cur == choices[i].value;
                if (ImGui::Selectable(choices[i].label, sel)) it.value = choices[i].value;
                if (sel) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        if (dis) {
            ImGui::PushFont(f_small);
            ImGui::TextColored(ImColor(C_WARN).Value, "%s", tr("для DLSS нужны NVIDIA RTX и nvngx_dlss.dll; можно FSR 3.1",
                "DLSS needs NVIDIA RTX and nvngx_dlss.dll; FSR 3.1 works"));
            ImGui::PopFont();
        }
        break;
    }
    case K_INT: {
        int v = atoi(cur.c_str());
        if (ImGui::SliderInt("##v", &v, (int)it.lo, (int)it.hi, "%d %%")) it.value = std::to_string(v);
        break;
    }
    case K_FLOAT: {
        float v = (float)atof(cur.c_str());
        if (ImGui::SliderFloat("##v", &v, it.lo, it.hi, "%.2f")) {
            char b[32];
            snprintf(b, sizeof b, "%.2f", v);
            it.value = b;
        }
        break;
    }
    case K_PATH: {
        float browse = ImGui::CalcTextSize(tr("Обзор…", "Browse…")).x + ImGui::GetStyle().FramePadding.x * 2;
        ImGui::SetNextItemWidth(-browse - ImGui::GetStyle().ItemSpacing.x);
        if (ImGui::InputTextWithHint("##v", tr("по умолчанию", "default"), it.buf, sizeof it.buf)) it.value = it.buf;
        ImGui::SameLine();
        std::string picked;
        if (ImGui::Button(tr("Обзор…", "Browse…")) && pick_folder(&picked)) {
            it.value = picked;
            snprintf(it.buf, sizeof it.buf, "%s", picked.c_str());
        }
        if (!strcmp(it.key, "profile_dir") && it.value != it.loaded) {
            ImGui::PushFont(f_small);
            ImGui::TextColored(ImColor(C_WARN).Value, "%s", tr("Сохранения из старой папки будут не видны.",
                "Saves from the old folder will not be visible."));
            ImGui::PopFont();
        }
        break;
    }
    case K_MOD: {
        bool on = it.value == "1";
        const char *missing = far_houses_missing();
        ImGui::BeginDisabled(missing && !on);
        if (ImGui::Checkbox(on ? tr("Включено", "On") : tr("Выключено", "Off"), &on)) it.value = on ? "1" : "";
        ImGui::EndDisabled();
        if (missing) {
            ImGui::PushFont(f_small);
            ImGui::TextColored(ImColor(C_WARN).Value, "%s", missing);
            ImGui::PopFont();
        }
        break;
    }
    case K_FIXED:
        pill((std::string(it.key) + " = " + it.def).c_str(), C_OK, IM_COL32(32, 69, 47, 230));
        break;
    }
    (void)s;
    ImGui::PopID();
}

static void page_note(const char *text) {
    ImGui::PushFont(f_small);
    ImGui::PushStyleColor(ImGuiCol_Text, ImColor(C_DIM).Value);
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
    ImGui::PopFont();
}

// Returns the settings of one page to their defaults on screen; the file changes at "Сохранить и назад".
static void reset_page(int page) {
    for (int i = 0; i < kItemCount; i++)
        if (g_items[i].page == page && g_items[i].kind != K_FIXED) {
            g_items[i].value.clear();
            g_items[i].buf[0] = 0;
        }
    if (page == P_INPUT) bind_reset(&g_binds);
}

static void leave_settings(bool save) {
    if (save) {
        std::string err;
        if (!save_model(&err)) return say(err, true);   // stay, with the changes still on screen
        say(tr("Настройки сохранены", "Settings saved"), false);
    } else {
        load_model();   // drop what was not saved
        g_message.clear();
    }
    g_screen = S_START;
}

// ---------------------------------------------------------------------------------------------------- remapping rows
// The Controls page's table: per action two key slots and the gamepad button, the runtime's own rules (input_map.c via
// input_bindings.hpp). A click on a cell waits for a press: keys and mouse buttons by GetAsyncKeyState (the game's own
// virtual-key table, runtime/input_vk.h), the pad through SDL3.dll (pad_capture.hpp). What is held when the wait starts
// counts only once released and pressed again; Esc or 5 s ends the wait. A right click clears a cell.
struct Capture {
    int action = -1, slot = 0;   // slot 0, 1 keys, 2 the gamepad
    double t0 = 0;
    bool primed = false;
    uint8_t keys[KEY_COUNT] = {}, pads[PAD_COUNT] = {};
};
static Capture g_cap;
// After a wait ends the rows stay off until every key and button is let go: the press that was taken (Space, Enter,
// a mouse click on the cell) must not reach ImGui as a click that starts the next wait, nor Esc close the page.
static bool g_cap_settle;
static PadView g_padv;
static std::string g_pad_why;
static bool g_pad_tried;

static int shown_pad_layout() {
    std::string set;
    for (int i = 0; i < kItemCount; i++)
        if (!strcmp(g_items[i].key, "pad_layout")) set = eff(g_items[i]);
    return input_pad_layout_pick(set.c_str(), g_padv.connected && g_padv.east_a);
}

static void keys_now(uint8_t k[KEY_COUNT]) {
    bool fg = GetForegroundWindow() == g_hwnd;
    for (int i = 1; i < KEY_COUNT; i++) {
        int vk = input_key_vk(i);
        k[i] = fg && vk && (GetAsyncKeyState(vk) & 0x8000) ? 1 : 0;
    }
}

static void capture_poll() {
    uint8_t k[KEY_COUNT];
    keys_now(k);
    bool esc = GetForegroundWindow() == g_hwnd && (GetAsyncKeyState(VK_ESCAPE) & 0x8000);
    if (g_cap.action < 0) {
        if (g_cap_settle) {
            bool held = esc;
            for (int i = 1; i < KEY_COUNT; i++) held |= k[i] != 0;
            for (int i = 1; i < PAD_COUNT; i++) held |= g_padv.down[i] != 0;
            g_cap_settle = held;
        }
        return;
    }
    if (!g_cap.primed) {   // the first look: what is held is the start
        memcpy(g_cap.keys, k, sizeof k);
        memcpy(g_cap.pads, g_padv.down, sizeof g_cap.pads);
        g_cap.primed = true;
        return;
    }
    int got_key = 0, got_pad = 0;
    for (int i = 1; i < KEY_COUNT && !got_key; i++)
        if (k[i] && !g_cap.keys[i]) got_key = i;
    for (int i = 1; i < PAD_COUNT && !got_pad; i++)
        if (g_padv.down[i] && !g_cap.pads[i]) got_pad = i;
    memcpy(g_cap.keys, k, sizeof k);
    memcpy(g_cap.pads, g_padv.down, sizeof g_cap.pads);
    bool done = esc || ImGui::GetTime() - g_cap.t0 > 5.0;
    if (!done && g_cap.slot < 2 && got_key) {   // a pad press does not end a key wait, nor a key a pad wait
        int lost = input_map_set_key(&g_binds.map, g_cap.action, g_cap.slot, got_key);
        say(bind_key_label(got_key) + " → " + bind_action_label(g_cap.action) +
                (lost >= 0 ? std::string(tr(" (снято с «", " (removed from “")) + bind_action_label(lost) + tr("»)", "”)") : std::string()),
            false);
        done = true;
    } else if (!done && g_cap.slot == 2 && got_pad) {
        int lost = input_map_set_pad(&g_binds.map, g_cap.action, shown_pad_layout(), got_pad);
        say(std::string(bind_pad_label(got_pad)) + " → " + bind_action_label(g_cap.action) +
                (lost >= 0 ? std::string(tr(" (обмен с «", " (swapped with “")) + bind_action_label(lost) + tr("»)", "”)") : std::string()),
            false);
        done = true;
    }
    if (done) g_cap.action = -1, g_cap_settle = true;
}

static void binds_block(float s) {
    if (!g_pad_tried) {   // SDL3.dll beside the game (release folder), else beside the launcher
        std::wstring dirs[2] = {g_game.dir, g_root};
        padcap_start(dirs, 2, &g_pad_why);
        g_pad_tried = true;
    }
    padcap_poll(&g_padv);
    capture_poll();
    int layout = shown_pad_layout();
    ImGui::Dummy(ImVec2(0, 8 * s));
    ImGui::PushFont(f_head);
    ImGui::TextUnformatted(tr("Назначение кнопок", "Button mapping"));
    ImGui::PopFont();
    page_note(g_padv.connected ? (tr("Геймпад: ", "Gamepad: ") + g_padv.name + (layout == PAD_LAYOUT_NINTENDO ? tr(" (раскладка Nintendo)",
                " (Nintendo layout)")
                                                                                           : tr(" (раскладка Xbox)",
                " (Xbox layout)"))).c_str()
              : g_padv.sdl ? tr("Геймпад не подключён: колонка «Геймпад» меняется и без него, по позиции кнопки.",
                "No gamepad connected: the “Gamepad” column can still be changed, by button position.")
                           : (tr("Геймпад недоступен (", "Gamepad unavailable (") + g_pad_why + tr("): клавиши и мышь назначаются как обычно.",
                "): keys and mouse can be assigned as usual.")).c_str());
    page_note(tr("Нажмите на ячейку и затем клавишу, кнопку мыши или геймпада. Esc — отмена, правый клик — очистить.",
              "Click a cell, then press a key, mouse button or gamepad button. Esc cancels, right click clears."));
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(6 * s, 4 * s));
    ImVec2 outer(ImGui::GetContentRegionAvail().x - 12 * s, 0);
    if (ImGui::BeginTable("binds", 4, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerH, outer)) {
        ImGui::TableSetupColumn(tr("Действие", "Action"), ImGuiTableColumnFlags_WidthStretch, 1.2f);
        ImGui::TableSetupColumn(tr("Клавиша 1", "Key 1"), ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn(tr("Клавиша 2", "Key 2"), ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn(tr("Геймпад", "Gamepad"), ImGuiTableColumnFlags_WidthStretch, 1.3f);
        ImGui::TableHeadersRow();
        for (int a = 0; a < ACTION_COUNT; a++) {
            ImGui::PushID(a);
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(bind_action_label(a));
            uint8_t keys[INPUT_BINDING_MAX], pads[INPUT_PAD_BINDING_MAX];
            int nk = input_map_keys_of(&g_binds.map, a, keys, INPUT_BINDING_MAX);
            int np = input_map_pads_of(&g_binds.map, a, layout, pads, INPUT_PAD_BINDING_MAX);
            for (int c = 0; c < 3; c++) {
                ImGui::TableSetColumnIndex(c + 1);
                ImGui::PushID(c);
                bool waiting = g_cap.action == a && g_cap.slot == c;
                std::string text = waiting ? tr("… нажмите", "… press") : c < 2 ? (c < nk ? bind_key_label(keys[c]) : "—")
                                                                 : !bind_pad_allowed(a) ? tr("только клавиатура",
                "keyboard only")
                                                                 : np ? bind_pad_label(pads[0]) : "—";
                bool off = (c == 2 && !bind_pad_allowed(a)) || (g_cap.action >= 0 && !waiting) || g_cap_settle;
                ImGui::BeginDisabled(off);
                if (ImGui::Button(text.c_str(), ImVec2(-FLT_MIN, 0)) && !waiting) {
                    g_cap = Capture();
                    g_cap.action = a, g_cap.slot = c, g_cap.t0 = ImGui::GetTime();
                }
                if (!off && ImGui::IsItemClicked(ImGuiMouseButton_Right)) {   // clear the cell
                    if (c < 2) input_map_set_key(&g_binds.map, a, c, KEY_NONE);
                    else input_map_set_pad(&g_binds.map, a, layout, PAD_NONE);
                }
                ImGui::EndDisabled();
                ImGui::PopID();
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::PopStyleVar();
    page_note(tr("Сохраняется в lumen.ini (строки bind_) и применяется при следующем запуске игры; в игре то же меняется в F1, «Управление». "
              "Значки подсказок в игре показывают стандартные кнопки, а не переназначенные.",
              "Saved in lumen.ini (bind_ lines) and applied the next time the game starts; in the game the same is changed in F1, “Controls”. Button prompts in the game show the standard buttons, not your remapped ones."));
}

// The settings screen: nearly opaque panels over a dark picture, sections on the left (the active one with a gold bar),
// rows on the right, "Сохранить и назад" and "Отмена" at the bottom. Play stays on the start screen.
// ---------------------------------------------------------------------------------------------------- save slots
// A slot is a profile folder (slots/slots.hpp). The page keeps the list; "Сделать активным" writes the slot's folder into
// profile_dir, which Save then stores like any other setting. The running game's slot is noted at launch.
static SlotStore *g_slots;
static bool g_adopt;                   // the existing profile is not slot 1 yet: a game has it, or it could not be copied
static bool g_adopt_off;               // the player took it off the list: only the button brings it back
static std::string g_adopt_msg;        // why it could not be added, as shown to the player
static std::string g_slot_pick;        // id of the slot selected in the list
static char g_slot_name[256];          // name typed for create, rename, copy and (typed) delete
static std::string g_slot_msg;
static bool g_slot_msg_bad;
static std::string g_running_slot;     // id of the slot the running game uses

static std::string stamp_now() {
    SYSTEMTIME t;
    GetLocalTime(&t);
    char b[32];
    snprintf(b, sizeof b, "%04d%02d%02d-%02d%02d%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    return b;
}

static Item *profile_item() {
    for (int i = 0; i < kItemCount; i++)
        if (!strcmp(g_items[i].key, "profile_dir")) return &g_items[i];
    return nullptr;
}

// True when this folder's game runs, from this launcher or not: a game started by hand, or by a launcher that was
// restarted, uses the profile too, and an import would move its save folder under it. A game from another folder is
// left out; one whose folder cannot be found out counts as ours.
static bool game_process_running() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return true;   // cannot tell: refuse
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    const std::wstring exe = game_exe_in(g_game.dir);
    const std::wstring own_name = exe.substr(exe.find_last_of(L"\\/") + 1);
    bool found = false;
    for (BOOL ok = Process32FirstW(snap, &pe); ok && !found; ok = Process32NextW(snap, &pe)) {
        if (pe.th32ProcessID == GetCurrentProcessId()) continue;
        if (_wcsicmp(pe.szExeFile, L"lumen.exe") != 0 && _wcsicmp(pe.szExeFile, own_name.c_str()) != 0) continue;
        wchar_t path[32768];
        DWORD len = 32768;
        HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
        const bool known = p && QueryFullProcessImageNameW(p, 0, path, &len);
        if (p) CloseHandle(p);
        std::error_code ec;
        const bool ours = known && std::filesystem::equivalent(std::filesystem::path(path).parent_path(),
                                                               std::filesystem::path(g_game.dir), ec);
        found = !known || ours || (bool)ec;
    }
    CloseHandle(snap);
    return found;
}

static std::filesystem::path own_profile() { return std::filesystem::path(g_game.dir) / L"profile"; }

static void slot_say(const std::string &m, bool bad) {
    g_slot_msg = m;
    g_slot_msg_bad = bad;
}

// The player's current save becomes slot 1. The first game makes it after the list was read, so this looks each time;
// tried again while a game has it. A copy that failed is tried after 5 s, then ever later up to 5 minutes: the window
// stands still while a large profile is copied.
static void adopt_profile() {
    static ULONGLONG next;
    static int failed;
    std::error_code ec;
    if (g_adopt_off || g_slots->broken() || !g_slots->slots().empty() || !std::filesystem::is_directory(own_profile(), ec)) {
        g_adopt = false;
        g_adopt_msg.clear();
        failed = 0;
        return;
    }
    if (g_adopt && GetTickCount64() < next) return;
    g_adopt = !g_slots->adopt_existing(own_profile(), tr("Основной", "Main"), stamp_now());
    next = g_adopt && !g_slots->busy() ? GetTickCount64() + (5000ull << (failed < 6 ? failed++ : 6)) : 0;
    const std::string was = g_adopt_msg;
    g_adopt_msg = next ? tr("Текущее сохранение ещё не добавлено в список слотов: ", "The current save is not in the slot list yet: ") +
                             g_slots->last_error() : std::string();
    if (g_adopt_msg != was && (next || g_slot_msg == was)) slot_say(g_adopt_msg, true);
}

static SlotStore &slots_store() {
    if (!g_slots) {
        g_slots = new SlotStore(std::filesystem::path(g_game.dir) / L"saves",
                                [](const std::string &) { return game_process_running() || g_run.running; });
        if (!g_slots->load()) {
            g_slot_msg = tr("Список слотов не прочитан и не изменён: ",
                "The slot list was not read and was not changed: ") + g_slots->last_error() +
                         tr(". Сохранения на месте. Исправьте или переименуйте saves\\slots.txt и перезапустите лаунчер.",
                ". Your saves are untouched. Fix or rename saves\\slots.txt and restart the launcher.");
            g_slot_msg_bad = true;
        }
        if (!g_slots->recovery_note().empty()) {   // an import a crash interrupted was finished or rolled back
            g_slot_msg = g_slots->recovery_note();
            g_slot_msg_bad = true;
        }
    }
    adopt_profile();
    return *g_slots;
}

static void slot_store_save() {
    SlotStore &st = slots_store();
    if (!st.save()) slot_say(tr("Не удалось записать список слотов: ", "Could not write the slot list: ") + st.last_error(), true);
}

// Note which slot the game starts with: the one whose folder is the profile the page would save.
static void note_running_slot() {
    g_running_slot.clear();
    Item *pi = profile_item();
    // The same folder launch_game gives the game: an unset profile_dir is "profile" next to it (the first slot).
    const std::filesystem::path dir(g_game.dir);
    const std::filesystem::path used =
        !pi || pi->value.empty() ? dir / L"profile" : dir / std::filesystem::path(widen(pi->value));
    for (const Slot &sl : slots_store().slots()) {
        std::error_code ec;
        if (sl.folder == used || std::filesystem::equivalent(sl.folder, used, ec)) g_running_slot = sl.id;
    }
}

// An interrupted save import is settled before the game reads the slot.
static bool settle_imports(std::string *err) {
    const std::string done = slots_store().recover();
    if (!done.empty()) slot_say(done, true);
    if (slots_store().broken()) {   // no slot is known, so settle the folder the game is about to read
        Item *pi = profile_item();
        const std::filesystem::path dir(g_game.dir);
        std::string note;
        const bool ok = slots_store().recover_folder(
            !pi || pi->value.empty() ? dir / L"profile" : dir / std::filesystem::path(widen(pi->value)), &note);
        if (!note.empty()) slot_say(note, true);
        if (ok) return true;
        *err = tr("Не удалось завершить прерванный импорт сохранения. ",
               "Could not finish the interrupted save import. ") + note;
        return false;
    }
    if (g_running_slot.empty() || !slots_store().import_unfinished(g_running_slot)) return true;
    *err = tr("Не удалось завершить прерванный импорт сохранения. ", "Could not finish the interrupted save import. ") + done;
    return false;
}

// Whether the profile_dir setting names folder ("" is "profile" in the game folder).
static bool profile_is(const std::string &value, const std::filesystem::path &folder) {
    const std::filesystem::path dir(g_game.dir);
    const std::filesystem::path used = value.empty() ? dir / L"profile" : dir / std::filesystem::path(widen(value));
    std::error_code ec;
    return folder == used || std::filesystem::equivalent(folder, used, ec);
}

// A deleted slot is no longer the profile: back to "profile", in lumen.ini too, so the game does not make the folder
// again after Cancel. False when the file could not be written; "Сохранить и назад" then writes it.
static bool forget_profile_dir(Item *pi, bool shown, bool saved) {
    if (shown) pi->value.clear(), pi->buf[0] = 0;
    if (!saved) return true;
    IniFile fresh;
    if (!fresh.load(g_game.ini_path)) return false;
    fresh.unset("profile_dir");
    if (!fresh.save(g_game.ini_path)) return false;
    g_game.ini = fresh;
    pi->loaded.clear();
    return true;
}

static void slots_block(float s) {
    SlotStore &st = slots_store();
    Item *pi = profile_item();
    ImGui::TextWrapped("%s", tr("Слоты: отдельные профили со своими сохранениями. Выберите слот и нажмите «Сделать активным».",
                "Slots are separate profiles with their own saves. Pick a slot and press “Make active”."));
    std::vector<const char *> labels;
    int sel = -1;
    for (size_t i = 0; i < st.slots().size(); i++) {
        labels.push_back(st.slots()[i].name.c_str());
        if (st.slots()[i].id == g_slot_pick) sel = (int)i;
    }
    if (sel < 0 && !labels.empty()) {
        sel = 0;
        g_slot_pick = st.slots()[0].id;
    }
    ImGui::SetNextItemWidth(360 * s);
    if (!labels.empty()) {
        if (ImGui::ListBox("##slots", &sel, labels.data(), (int)labels.size(), 4)) g_slot_pick = st.slots()[sel].id;
    } else {
        ImGui::TextDisabled("%s", tr("Слотов пока нет. Введите название и нажмите «Новый слот».",
                "No slots yet. Type a name and press “New slot”."));
    }
    const Slot *pick = st.find(g_slot_pick);
    if (pick) {
        bool active = pi && profile_is(pi->value, pick->folder);
        ImGui::TextDisabled("%s", active ? tr("Активный слот: этот", "This is the active slot") : tr("Этот слот не активен", "This slot is not active"));
    }
    std::error_code ec;
    if (!g_adopt && !st.broken() && std::filesystem::is_directory(own_profile(), ec) && !st.lists_folder(own_profile())) {
        ImGui::TextDisabled("%s", tr("Сохранения из папки profile нет в списке слотов.",
                "The save in the “profile” folder is not in the slot list."));
        if (button(tr("Добавить папку profile", "List the “profile” folder"), false, 260 * s)) {
            if (st.adopt_existing(own_profile(), tr("Основной", "Main"), stamp_now())) {
                g_slot_pick = st.slots().back().id;
                slot_say(tr("Папка profile добавлена в список: слот «Основной».", "The “profile” folder is in the list: slot “Main”."), false);
            } else slot_say(st.last_error(), true);
            pick = st.find(g_slot_pick);
        }
    }
    ImGui::SetNextItemWidth(360 * s);
    ImGui::InputText(tr("Название", "Name"), g_slot_name, sizeof g_slot_name);
    ImGui::TextDisabled("%s", tr("Чтобы удалить слот, впишите сюда его название и нажмите «Удалить».",
                "To delete a slot, type its name here and press “Delete”."));
    std::string name = g_slot_name;
    if (button(tr("Сделать активным", "Make active"), true, 180 * s) && pick && pi) {
        pi->value = path_inside(std::filesystem::path(g_game.dir), pick->folder).u8string();
        strncpy(pi->buf, pi->value.c_str(), sizeof pi->buf - 1);
        pi->buf[sizeof pi->buf - 1] = 0;
        slot_say(tr("Слот «", "Slot “") + pick->name + tr("» выбран. Нажмите «Сохранить и назад».",
                "” selected. Press “Save and back”."), false);
    }
    ImGui::SameLine();
    if (button(tr("Новый слот", "New slot"), false, 140 * s)) {
        if (!valid_slot_name(name)) slot_say(tr("Введите название слота (до 40 знаков, без табуляции).",
                "Type a slot name (up to 40 characters, no tabs)."), true);
        else if (!g_adopt_msg.empty()) slot_say(g_adopt_msg, true);
        else if (g_adopt) slot_say(tr("Сначала закройте игру: текущее сохранение ещё не добавлено в список слотов.",
                "Close the game first: the current save is not in the slot list yet."), true);
        else if (st.create(name)) { slot_store_save(); g_slot_pick = st.slots().back().id; slot_say(tr("Слот «",
                "Slot “") + name + tr("» создан.",
                "” created."), false); }
        else slot_say(st.last_error(), true);
    }
    ImGui::SameLine();
    if (button(tr("Переименовать", "Rename"), false, 150 * s) && pick) {
        if (!st.rename(pick->id, name)) slot_say(st.last_error(), true);
        else { slot_store_save(); slot_say(tr("Название изменено.", "Name changed."), false); }
    }
    if (button(tr("Копировать", "Duplicate"), false, 140 * s) && pick) {
        if (!valid_slot_name(name)) slot_say(tr("Введите название для копии.", "Type a name for the copy."), true);
        else if (!st.duplicate(pick->id, name)) slot_say(st.last_error(), true);
        else { slot_store_save(); slot_say(tr("Слот скопирован.", "Slot duplicated."), false); }
    }
    ImGui::SameLine();
    // Deleting the slot the game starts with takes a second click: the next start would begin a new game.
    static std::string remove_armed;
    if (button(tr("Удалить", "Delete"), false, 120 * s) && pick) {
        const bool adopted = pick->adopted, shown = !adopted && pi && profile_is(pi->value, pick->folder),
                   saved = !adopted && pi && profile_is(pi->loaded, pick->folder);
        if ((shown || saved) && name == pick->name && remove_armed != pick->id) {
            remove_armed = pick->id;
            slot_say(std::filesystem::is_directory(own_profile(), ec)
                ? tr("Это активный слот: после удаления игра будет запускаться с сохранением из папки profile, пока вы не выберете другой слот. "
                     "Чтобы всё равно удалить, нажмите «Удалить» ещё раз.",
                "This is the active slot: after deleting it the game starts with the save in the “profile” folder until you pick another slot. To delete it anyway, press “Delete” again.")
                : tr("Это активный слот: после удаления игра начнётся заново, пока вы не выберете другой слот. "
                     "Чтобы всё равно удалить, нажмите «Удалить» ещё раз.",
                "This is the active slot: after deleting it the game starts from scratch until you pick another slot. To delete it anyway, press “Delete” again."), true);
        }
        else if (!st.remove(pick->id, name, stamp_now())) slot_say(st.last_error(), true);
        else {
            g_adopt_off |= adopted;   // before the list is looked at again: an empty one takes the profile back
            slot_store_save();
            g_slot_pick.clear();
            if (adopted) slot_say(tr("Слот убран из списка. Его сохранение осталось в папке profile; вернуть слот можно кнопкой под списком.",
                "Slot taken off the list. Its save stays in the “profile” folder; the button under the list puts the slot back."), false);
            else if (forget_profile_dir(pi, shown, saved)) slot_say(tr("Слот удалён (папка в _deleted).",
                "Slot deleted (the folder is in _deleted)."), false);
            else slot_say(tr("Слот удалён (папка в _deleted), но lumen.ini записать не удалось. Нажмите «Сохранить и назад».",
                "Slot deleted (the folder is in _deleted), but lumen.ini could not be written. Press “Save and back”."), true);
        }
    }
    pick = st.find(g_slot_pick);   // the buttons above change the list
    // Save files: open the folder, export to a folder the player picks, import from one (replaces the slot's save,
    // after a backup; the first click only arms it). Both need the game closed (checked in SlotStore).
    static bool import_armed = false;
    static std::string import_armed_for;
    if (import_armed && (!pick || import_armed_for != pick->id)) import_armed = false;
    ImGui::Dummy(ImVec2(0, 4 * s));
    if (button(tr("Открыть папку", "Open folder"), false, 160 * s) && pick) {
        open_path(widen(pick->folder.u8string()).c_str());
    }
    ImGui::SameLine();
    if (button(tr("Экспорт в ZIP", "Export to ZIP"), false, 180 * s) && pick) {
        std::string dest;
        if (!pick_folder(&dest)) slot_say(tr("Папка для экспорта не выбрана.", "No export folder was picked."), true);
        else if (!st.export_zip(pick->id, std::filesystem::path(widen(dest)), stamp_now())) slot_say(st.last_error(), true);
        else slot_say(tr("Сохранение записано в ZIP в папке ", "The save was written to a ZIP in the folder ") + dest + ".", false);
    }
    ImGui::SameLine();
    // Import: the first click arms it, the second picks the source. A source is a ZIP, a folder or a JKSV / Checkpoint /
    // Ryujinx / yuzu backup; SlotStore finds the Z-A save in it and refuses anything else.
    const bool zip_click = button(import_armed ? tr("Заменить: выбрать ZIP", "Replace: pick a ZIP") : tr("Импорт из ZIP", "Import from ZIP"), false, 240 * s);
    ImGui::SameLine();
    const bool dir_click = button(import_armed ? tr("Заменить: выбрать папку", "Replace: pick a folder") : tr("Импорт из папки", "Import from folder"), false, 260 * s);
    if ((zip_click || dir_click) && pick) {
        if (!import_armed) {
            import_armed = true;
            import_armed_for = pick->id;
            slot_say(tr("Текущее сохранение слота будет заменено (копия сохранится в backup). Нажмите ещё раз и выберите источник: ZIP или папку (подойдёт и бэкап JKSV, Checkpoint, Ryujinx, yuzu).",
                "The slot's current save will be replaced (a copy is kept in backup). Press again and pick the source: a ZIP or a folder (JKSV, Checkpoint, Ryujinx and yuzu backups work too)."), true);
        } else {
            import_armed = false;
            std::string src;
            bool picked = zip_click ? pick_zip(&src) : pick_folder(&src);
            if (!picked) slot_say(tr("Источник не выбран.", "No source was picked."), true);
            else if (!st.import_save(pick->id, std::filesystem::path(widen(src)), stamp_now())) slot_say(st.last_error(), true);
            else {
                std::string m = tr("Сохранение (", "Save (") + st.import_source_kind() + tr(") загружено в слот «",
                ") loaded into slot “") + pick->name + tr("». Прежнее сохранение в backup.",
                "”. The previous save is in backup.");
                if (!st.import_warning().empty()) m += tr(" Внимание: ", " Warning: ") + st.import_warning();
                slot_say(m, !st.import_warning().empty());
            }
        }
    }
    // Earlier saves of the picked slot: taken before imports, and the game's own save-backup. Restoring one is an import,
    // so the current save gets a copy too.
    static std::vector<SaveCopy> copies;
    static std::string copies_for;
    static int copy_sel;
    static double copies_at;
    static bool restore_armed;
    if (pick && (copies_for != pick->id || ImGui::GetTime() - copies_at > 3.0)) {
        if (copies_for != pick->id) copy_sel = 0, restore_armed = false;
        const std::filesystem::path chosen =
            copies_for == pick->id && copy_sel < (int)copies.size() ? copies[copy_sel].dir : std::filesystem::path();
        copies = st.save_copies(pick->id);
        // The list moves when a new copy appears: keep the same copy selected, or start over.
        bool kept = chosen.empty();
        for (int i = 0; i < (int)copies.size(); i++)
            if (copies[i].dir == chosen) copy_sel = i, kept = true;
        if (!kept) copy_sel = 0, restore_armed = false;
        copies_for = pick->id;
        copies_at = ImGui::GetTime();
    }
    if (pick && !copies.empty()) {
        if (copy_sel >= (int)copies.size()) copy_sel = 0;
        auto label = [](const SaveCopy &c) {
            const std::string &t = c.stamp;
            std::string when = t.size() >= 15 ? t.substr(6, 2) + "." + t.substr(4, 2) + "." + t.substr(0, 4) + " " + t.substr(9, 2) + ":" +
                                                    t.substr(11, 2) + ":" + t.substr(13, 2)
                                              : t;
            return when + "  " + c.origin;
        };
        ImGui::SetNextItemWidth(360 * s);
        if (ImGui::BeginCombo(tr("Копии", "Backups"), label(copies[copy_sel]).c_str())) {
            for (int i = 0; i < (int)copies.size(); i++) {
                ImGui::PushID(i);
                if (ImGui::Selectable(label(copies[i]).c_str(), i == copy_sel)) copy_sel = i, restore_armed = false;
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        if (button(restore_armed ? tr("Точно восстановить", "Confirm restore") : tr("Восстановить", "Restore"), false, 240 * s)) {
            if (!restore_armed) {
                restore_armed = true;
                slot_say(tr("Сохранение слота будет заменено выбранной копией. Нажмите ещё раз.",
                "The slot's save will be replaced with the selected copy. Press again."), true);
            } else {
                restore_armed = false;
                if (!st.import_save(pick->id, copies[copy_sel].dir, stamp_now())) slot_say(st.last_error(), true);
                else slot_say(tr("Копия восстановлена. Прежнее сохранение тоже сохранено в копиях.",
                "Copy restored. The previous save was also kept among the copies."), false);
                copies_for.clear();
            }
        }
    }
    if (!g_slot_msg.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImColor(g_slot_msg_bad ? C_BAD : C_OK).Value);
        ImGui::TextWrapped("%s", g_slot_msg.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::Dummy(ImVec2(0, 8 * s));
}

// ---------------------------------------------------------------------------------------------------- setup

// The three files the setup needs, picked with buttons and checked on the spot. The check is cheap (extension, size,
// the container's magic, the key names in prod.keys; key values are never shown or kept); whether the update is really
// 2.0.2 is the setup's own first step, which fails with a plain message.
struct Pick {
    std::wstring path;
    std::string note;
    bool ok = false;
};
static Pick g_pick[3];   // 0 the base game, 1 the 2.0.2 update, 2 prod.keys
// ---------------------------------------------------------------------------------------------------- mods
// The Mods section: installs a mod from a .zip (mods/mod_install.hpp) into the folder the game reads. Order and on/off
// stay in the game's F1 menu (docs/mods.md).
static struct ModsUi {
    std::wstring zip;            // the archive picked
    mods::Plan plan;             // what is in it; shown when confirm is set
    bool confirm = false, running = false;
    std::thread thread;
    mods::Progress progress;
    mods::Result result;         // written by the thread, read after finished
    std::atomic<bool> finished{false};
    uint64_t total = 0;
    std::string msg;
    bool msg_bad = false;
    std::vector<std::string> rows;   // the installed mods, refreshed every other second
    double next_scan = 0;
    ~ModsUi() {   // the launcher closes while unpacking: stop, which leaves mods as it was
        progress.cancel = true;
        if (thread.joinable()) thread.join();
    }
} g_mods;
static bool mods_busy() { return g_mods.running && !g_mods.finished; }

static std::filesystem::path mods_folder() { return path_setting("mods_dir", L"mods"); }

static void mods_say(const std::string &m, bool bad) { g_mods.msg = m, g_mods.msg_bad = bad; }

static std::string mods_why(mods::Status st, const std::string &detail) {
    using S = mods::Status;
    const char *t = "";
    switch (st) {
    case S::ok: return "";
    case S::not_zip: t = tr("Это не .zip. Архивы .7z и .rar распакуйте сами в отдельную папку внутри папки модов.",
                            "This is not a .zip. Unpack .7z and .rar archives yourself into a folder of their own inside the mods folder."); break;
    case S::unreadable: t = tr("Не удалось прочитать архив.", "The archive cannot be read."); break;
    case S::corrupt: t = tr("Архив повреждён. Скачайте его заново.", "The archive is damaged. Download it again."); break;
    case S::unsafe: t = tr("Архив не установлен: в нём есть опасный или повторяющийся путь.",
                           "Not installed: the archive holds an unsafe or repeated path."); break;
    case S::too_big: t = tr("Архив не установлен: слишком много файлов или больше 16 ГБ после распаковки.",
                            "Not installed: too many files, or more than 16 GB unpacked."); break;
    case S::encrypted: t = tr("Архив с паролем или с неподдерживаемым сжатием. Распакуйте его сами.",
                              "The archive has a password or an unsupported compression. Unpack it yourself."); break;
    case S::other_game: t = tr("Этот мод для другой игры: в нём нет файлов для Pokémon Legends: Z-A.",
                               "This mod is for another game: it holds no files for Pokémon Legends: Z-A."); break;
    case S::no_mod: t = tr("Мод не найден: в архиве нет папки romfs или exefs.",
                           "No mod found: the archive has no romfs or exefs folder."); break;
    case S::no_space: t = tr("Не хватает места на диске.", "Not enough free disk space."); break;
    case S::write_failed: t = tr("Не удалось записать файлы. Закройте игру и программы, открывшие папку модов.",
                                 "The files could not be written. Close the game and programs using the mods folder."); break;
    case S::cancelled: t = tr("Отменено, ничего не изменено.", "Cancelled, nothing was changed."); break;
    }
    return detail.empty() ? std::string(t) : std::string(t) + "\n" + detail;
}

static bool pick_mod_zip(std::wstring *out) {
    if (blocked("file dialog", nullptr)) return false;
    IFileOpenDialog *d = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return false;
    const COMDLG_FILTERSPEC kind[] = {{tr(L"Архив мода (zip)", L"Mod archive (zip)"), L"*.zip"},
                                      {tr(L"Все файлы", L"All files"), L"*.*"}};
    d->SetFileTypes(2, kind);
    DWORD opt = 0;
    d->GetOptions(&opt);
    d->SetOptions(opt | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST);
    bool ok = false;
    if (SUCCEEDED(d->Show(g_hwnd))) {
        IShellItem *it = nullptr;
        wchar_t *path = nullptr;
        if (SUCCEEDED(d->GetResult(&it)) && SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
            *out = path;
            CoTaskMemFree(path);
            ok = true;
        }
        if (it) it->Release();
    }
    d->Release();
    return ok;
}

static void mods_picked(const std::wstring &zip) {
    g_mods.zip = zip;
    g_mods.msg.clear();
    g_mods.plan = mods::probe(zip, mods_folder());
    g_mods.confirm = g_mods.plan.status == mods::Status::ok;
    if (!g_mods.confirm) mods_say(mods_why(g_mods.plan.status, g_mods.plan.detail), true);
}

static void mods_start() {
    if (g_run.running || game_process_running())
        return mods_say(tr("Сначала закройте игру.", "Close the game first."), true);
    g_mods.total = 0;
    for (const mods::Item &it : g_mods.plan.items)
        if (it.install) g_mods.total += it.bytes;
    g_mods.progress.done = 0;
    g_mods.progress.cancel = false;
    g_mods.finished = false;
    g_mods.confirm = false;
    g_mods.running = true;
    g_mods.msg.clear();
    const std::filesystem::path zip = g_mods.zip, dir = mods_folder();
    const mods::Plan plan = g_mods.plan;
    g_mods.thread = std::thread([zip, dir, plan] {
        g_mods.result = mods::apply(zip, dir, plan, &g_mods.progress);
        g_mods.finished = true;
    });
}

static void mods_poll() {
    if (!g_mods.running || !g_mods.finished) return;
    g_mods.thread.join();
    g_mods.running = false;
    g_mods.next_scan = 0;
    const mods::Result &r = g_mods.result;
    std::string names;
    for (const std::string &n : r.installed) names += (names.empty() ? "" : ", ") + n;
    if (r.status == mods::Status::ok)
        mods_say(std::string(tr("Установлено: ", "Installed: ")) + names, false);
    else
        mods_say(mods_why(r.status, r.detail) +
                     (names.empty() ? "" : std::string(tr("\nУже установлено: ", "\nAlready installed: ")) + names),
                 r.status != mods::Status::cancelled);
}

static void mods_scan_rows() {
    g_mods.rows.clear();
    std::string off;
    g_game.ini.get("mods_disabled", &off);
    off = "|" + off + "|";
    std::error_code ec;
    for (std::filesystem::directory_iterator it(mods_folder(), ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code is_dir;
        if (!it->is_directory(is_dir)) continue;
        const std::string name = narrow(it->path().filename().wstring());
        g_mods.rows.push_back(off.find("|" + name + "|") != std::string::npos
                                  ? name + tr("  (выключен)", "  (off)")
                                  : name);
    }
    std::sort(g_mods.rows.begin(), g_mods.rows.end());
}

static void mods_confirm(float s) {
    mods::Plan &p = g_mods.plan;
    ImGui::TextWrapped("%s %s", tr("Архив:", "Archive:"),
                       narrow(std::filesystem::path(g_mods.zip).filename().wstring()).c_str());
    bool any = false, code = false;
    for (size_t i = 0; i < p.items.size(); i++) {
        mods::Item &it = p.items[i];
        ImGui::PushID((int)i);
        char size[64];
        snprintf(size, sizeof size, it.bytes >= (1u << 20) ? tr("%.0f МБ", "%.0f MB") : tr("%.0f КБ", "%.0f KB"),
                 it.bytes >= (1u << 20) ? it.bytes / 1048576.0 : std::ceil(it.bytes / 1024.0));
        const std::string label =
            std::string(it.exists ? tr("Заменить установленный мод «", "Replace the installed mod \"")
                                  : tr("Поставить «", "Install \"")) +
            it.name + tr("»  (файлов: ", "\"  (files: ") + std::to_string(it.files) +
            ", " + size + ")###item";
        ImGui::BeginDisabled(!it.files);
        ImGui::Checkbox(label.c_str(), &it.install);
        ImGui::EndDisabled();
        if (it.exists && !it.install) {
            ImGui::PushFont(f_small);
            ImGui::TextDisabled("%s", tr("Мод с таким именем уже есть. Без отметки он останется как был.",
                                         "A mod of this name is installed. Unchecked, it stays as it is."));
            ImGui::PopFont();
        }
        any = any || it.install;
        code = code || (it.install && it.code);
        ImGui::PopID();
    }
    ImGui::PushStyleColor(ImGuiCol_Text, ImColor(C_WARN).Value);
    if (code)
        ImGui::TextWrapped("%s", tr("Мод меняет код игры (exefs). В этой версии такой мод целиком остаётся выключенным.",
                                    "This mod changes the game's code (exefs). In this version such a mod stays off as a whole."));
    if (!p.blocked.empty()) {
        std::string list;
        for (size_t i = 0; i < p.blocked.size() && i < 5; i++) list += "\n  " + p.blocked[i];
        if (p.blocked.size() > 5) list += "\n  +" + std::to_string(p.blocked.size() - 5);
        ImGui::TextWrapped("%s%s", tr("В архиве есть программы. Моду они не нужны и установлены не будут:",
                                      "The archive holds programs. A mod does not need them; they will not be installed:"),
                           list.c_str());
    }
    ImGui::PopStyleColor();
    ImGui::BeginDisabled(!any);
    if (button(tr("Установить", "Install"), true, 180 * s)) mods_start();
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (button(tr("Не устанавливать", "Do not install"), false, 200 * s)) g_mods.confirm = false;
}

static void mods_block(float s) {
    mods_poll();
    if (ImGui::GetTime() >= g_mods.next_scan) mods_scan_rows(), g_mods.next_scan = ImGui::GetTime() + 2.0;
    ImGui::Spacing();
    if (g_mods.running) {
        const uint64_t done = g_mods.progress.done;
        ImGui::TextUnformatted(tr("Устанавливаю мод…", "Installing the mod…"));
        ImGui::ProgressBar(g_mods.total ? (float)((double)done / (double)g_mods.total) : 0, ImVec2(360 * s, 0));
        if (button(tr("Отмена установки", "Cancel install"), false, 220 * s)) g_mods.progress.cancel = true;
    } else if (g_mods.confirm) {
        mods_confirm(s);
    } else {
        if (button(tr("Поставить мод из .zip…", "Install a mod from .zip…"), true, 280 * s)) {
            std::wstring zip;
            if (pick_mod_zip(&zip)) mods_picked(zip);
        }
        ImGui::SameLine();
        if (button(tr("Открыть папку модов", "Open mods folder"), false, 240 * s)) {
            std::error_code ec;
            if (!g_script) std::filesystem::create_directories(mods_folder(), ec);
            open_path(mods_folder().c_str());
        }
    }
    if (!g_mods.msg.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImColor(g_mods.msg_bad ? C_BAD : C_OK).Value);
        ImGui::TextWrapped("%s", g_mods.msg.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    ImGui::TextUnformatted(tr("Установленные моды", "Installed mods"));
    if (g_mods.rows.empty()) ImGui::TextDisabled("%s", tr("Пока нет.", "None yet."));
    for (const std::string &row : g_mods.rows) ImGui::BulletText("%s", row.c_str());
    ImGui::Spacing();
    ImGui::PushFont(f_small);
    ImGui::PushStyleColor(ImGuiCol_Text, ImColor(C_DIM).Value);
    ImGui::TextWrapped("%s", tr("Порядок модов и включение: в игре F1, вкладка «Моды». Изменения действуют после перезапуска игры.",
                                "Order and on/off: in the game, F1, Mods tab. Changes apply after the game restarts."));
    ImGui::PopStyleColor();
    ImGui::PopFont();
}

static std::wstring g_dlc;   // --dlc <file>: the Mega Dimension DLC, passed on to prepare_za.py (no row on the screen yet)
enum SetupState { SU_IDLE, SU_RUNNING, SU_DONE, SU_FAILED };
static SetupState g_su = SU_IDLE;
static PrepareProc g_su_proc;
static double g_su_started;
static std::string g_su_error;
static std::string g_su_dlc;   // what the setup said about the DLC (logs\prepare-dlc.txt), "" without --dlc
static int g_su_level, g_su_n, g_su_total, g_su_pct = -1;   // pct: an unpacking step's percent, -1 when none
static bool g_su_ooz, g_autosetup;

static double now_s() { return GetTickCount64() / 1000.0; }

static bool read_at(const std::wstring &path, long long at, char *buf, size_t n) {
    FILE *f = _wfopen(path.c_str(), L"rb");
    if (!f) return false;
    bool ok = _fseeki64(f, at, SEEK_SET) == 0 && fread(buf, 1, n, f) == n;
    fclose(f);
    return ok;
}

static void check_pick(int which) {
    Pick &k = g_pick[which];
    k.ok = false;
    k.note.clear();
    if (k.path.empty()) return;
    std::error_code ec;
    unsigned long long size = std::filesystem::file_size(k.path, ec);
    if (ec) {
        k.note = tr("Файл не найден или не читается.", "The file was not found or cannot be read.");
        return;
    }
    if (which == 2) {
        if (size > (4u << 20)) {
            k.note = tr("Это не prod.keys: файл слишком большой.", "This is not prod.keys: the file is too large.");
            return;
        }
        std::string text(size, '\0');
        if (!read_at(k.path, 0, &text[0], size)) {
            k.note = tr("Файл не читается.", "The file cannot be read.");
            return;
        }
        if (text.find("header_key") == std::string::npos || text.find("master_key") == std::string::npos) {
            k.note = tr("Это не prod.keys: в файле нет нужных строк.",
                "This is not prod.keys: the required lines are missing.");
            return;
        }
        k.ok = true;
        k.note = tr("Подходит.", "OK.");
        return;
    }
    std::wstring ext = std::filesystem::path(k.path).extension().wstring();
    for (wchar_t &c : ext) c = (wchar_t)towlower(c);
    bool xci = ext == L".xci";
    if (ext != L".nsp" && ext != L".nsz" && !(xci && which == 0)) {
        k.note = which == 0 ? tr("Нужен файл игры: .nsp, .nsz или .xci.", "A game file is needed: .nsp, .nsz or .xci.") : tr("Нужен файл обновления: .nsp или .nsz.",
                "An update file is needed: .nsp or .nsz.");
        return;
    }
    if (size < (which == 0 ? 1000000000ull : 50000000ull)) {
        k.note = tr("Файл слишком маленький: похоже, это не то. Игра и обновление занимают гигабайты.",
                "The file is too small: probably not the right one. The game and the update take gigabytes.");
        return;
    }
    char magic[4] = {};
    if (!read_at(k.path, xci ? 0x100 : 0, magic, 4) || memcmp(magic, xci ? "HEAD" : "PFS0", 4)) {
        k.note = tr("Это не архив игры: файл повреждён или другого формата.",
                "This is not a game archive: the file is damaged or in another format.");
        return;
    }
    char gb[32];
    snprintf(gb, sizeof gb, "%.1f", size / 1073741824.0);
    k.ok = true;
    k.note = std::string(tr("Подходит (", "OK (")) + gb + tr(" ГБ).", " GB).");
}

static void check_all() {
    for (int i = 0; i < 3; i++) check_pick(i);
    if (!g_pick[0].path.empty() && g_pick[0].path == g_pick[1].path)
        for (int i = 0; i < 2; i++) {
            g_pick[i].ok = false;
            g_pick[i].note = tr("Для игры и обновления выбран один и тот же файл.",
                "The same file is picked for the game and the update.");
        }
}

static bool setup_ready() { return g_pick[0].ok && g_pick[1].ok && g_pick[2].ok; }

static bool pick_file(int which, std::wstring *out) {
    if (blocked("file dialog", nullptr)) return false;
    IFileOpenDialog *d = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return false;
    const COMDLG_FILTERSPEC kBase[] = {{tr(L"Игра (nsp, nsz, xci)", L"Game (nsp, nsz, xci)"), L"*.nsp;*.nsz;*.xci"}, {tr(L"Все файлы",
                L"All files"), L"*.*"}},
                                   kUpdate[] = {{tr(L"Обновление (nsp, nsz)", L"Update (nsp, nsz)"), L"*.nsp;*.nsz"}, {tr(L"Все файлы",
                L"All files"), L"*.*"}},
                                   kKeys[] = {{tr(L"Ключи (prod.keys)", L"Keys (prod.keys)"), L"*.keys"}, {tr(L"Все файлы", L"All files"), L"*.*"}};
    d->SetFileTypes(2, which == 0 ? kBase : which == 1 ? kUpdate : kKeys);
    d->SetTitle(which == 0 ? tr(L"Базовая игра", L"Base game") : which == 1 ? tr(L"Обновление 2.0.2", L"Update 2.0.2") : L"prod.keys");
    DWORD opt = 0;
    d->GetOptions(&opt);
    d->SetOptions(opt | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST);
    bool ok = false;
    if (SUCCEEDED(d->Show(g_hwnd))) {
        IShellItem *it = nullptr;
        wchar_t *path = nullptr;
        if (SUCCEEDED(d->GetResult(&it)) && SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
            *out = path;
            CoTaskMemFree(path);
            ok = true;
        }
        if (it) it->Release();
    }
    d->Release();
    return ok;
}

static std::wstring ooz_path() { return g_root + L"\\build\\lumen-prepare\\ooz\\ooz.pyd"; }

static void setup_start() {
    if (blocked("setup start", nullptr)) return;   // it would run the installer
    std::wstring tail = L" --base \"" + g_pick[0].path + L"\" --update \"" + g_pick[1].path + L"\" --keys \"" +
                        g_pick[2].path + L"\"";
    if (g_su_ooz && !file_exists(ooz_path())) tail += L" --ooz-consent";
    if (!g_dlc.empty()) tail += L" --dlc \"" + g_dlc + L"\"";   // a DLC failure does not fail the setup
    std::string err;
    int code = 0;
    g_su_proc = PrepareProc();
    if (!prepare_start(tail, &g_su_proc, &err, &code)) {
        g_su = SU_FAILED;
        g_su_error = err;
        return;
    }
    g_su = SU_RUNNING;
    g_su_started = now_s();
    g_su_level = g_su_n = g_su_total = 0;
}

static void setup_cancel() {
    if (g_su != SU_RUNNING) return;
    end_job(&g_su_proc);
    g_su = SU_IDLE;
}

// The tail of the setup's output (logs\prepare.log): the step it is in, and ninja's "[n/m]" while the game builds.
static void setup_progress() {
    HANDLE h = CreateFileW((g_root + L"\\logs\\prepare.log").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    const DWORD kTail = 16384;
    LARGE_INTEGER size{}, at{};
    GetFileSizeEx(h, &size);
    at.QuadPart = size.QuadPart > kTail ? size.QuadPart - kTail : 0;
    SetFilePointerEx(h, at, nullptr, FILE_BEGIN);
    std::string t(kTail, '\0');
    DWORD got = 0;
    ReadFile(h, &t[0], kTail, &got, nullptr);
    t.resize(got);
    CloseHandle(h);
    int level = 0;
    if (t.find("2.0.2 confirmed") != std::string::npos) level = 1;
    if (t.find("lifting the ExeFS") != std::string::npos) level = 2;
    if (t.find("fetching ooz") != std::string::npos) level = 3;
    for (size_t p = t.rfind("\n["); p != std::string::npos; p = p ? t.rfind("\n[", p - 1) : std::string::npos) {
        int a, b;
        if (sscanf(t.c_str() + p + 1, "[%d/%d]", &a, &b) == 2) {
            g_su_n = a;
            g_su_total = b;
            level = 4;
            break;
        }
    }
    g_su_level = std::max(g_su_level, level);   // the window may no longer show an earlier step's line
    g_su_pct = -1;   // the unpacking steps print "  update: 40%" lines
    while (!t.empty() && (t.back() == '\n' || t.back() == '\r')) t.pop_back();
    size_t ls = t.rfind('\n');
    size_t q = t.rfind('%');   // only the last line counts: a finished unpacking step's "100%" must not stay on screen
    if (q != std::string::npos && q + 1 == t.size() && (ls == std::string::npos || ls < q) && q > 0 && isdigit((unsigned char)t[q - 1])) {
        size_t d = q;
        while (d > 0 && isdigit((unsigned char)t[d - 1])) d--;
        if (d >= 2 && t[d - 1] == ' ' && t[d - 2] == ':') g_su_pct = std::min(100, atoi(t.c_str() + d));
    }
}

static void reload_game() {
    g_game.dir = g_root + L"\\build\\lumen-prepare";
    g_game.ini_path = ini_in(g_game.dir);
    load_model();
    check_files();
    delete g_slots;   // it points at the old folder
    g_slots = nullptr;
    if (g_dev && !g_bg) load_background();
}

static void setup_poll() {
    if (g_su != SU_RUNNING) return;
    static double next;
    if (now_s() >= next) {
        next = now_s() + 0.5;
        setup_progress();
    }
    if (WaitForSingleObject(g_su_proc.process, 0) != WAIT_OBJECT_0) return;
    DWORD code = 1;
    GetExitCodeProcess(g_su_proc.process, &code);
    close_job(&g_su_proc);
    if (code == 0 && file_exists(g_root + L"\\build\\lumen-prepare\\.lumen-ready")) {
        g_su = SU_DONE;
        g_su_dlc = g_dlc.empty() ? std::string() : read_text(g_root + L"\\logs\\prepare-dlc.txt");
        reload_game();
    } else {
        g_su = SU_FAILED;
        g_su_error = prepare_why(code);
    }
}

static void setup_row(int i, const char *title, const char *hint, float w, float s) {
    Pick &k = g_pick[i];
    ImGui::TextUnformatted(title);
    float bw = 120 * s;
    char buf[1024];
    snprintf(buf, sizeof buf, "%s", narrow(k.path).c_str());
    ImGui::PushID(i);
    ImGui::SetNextItemWidth(w - bw - 10 * s);
    ImGui::InputTextWithHint("##path", hint, buf, sizeof buf, ImGuiInputTextFlags_ReadOnly);
    ImGui::SameLine();
    if (button(tr("Выбрать", "Choose"), false, bw)) {
        std::wstring p;
        if (pick_file(i, &p)) {
            k.path = p;
            check_all();
        }
    }
    ImGui::PopID();
    ImGui::PushFont(f_small);
    if (k.path.empty()) ImGui::TextDisabled("%s", tr("Не выбрано", "Not selected"));
    else {
        ImGui::PushStyleColor(ImGuiCol_Text, ImColor(k.ok ? C_OK : C_BAD).Value);
        ImGui::TextWrapped("%s", k.note.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, 8 * s));
}

static void screen_setup(ImVec2 size, float s) {
    draw_background(ImGui::GetBackgroundDrawList(), size, 0.86f);
    // the panel is as wide as before plus its own side padding, so the text does not touch its edge
    float cw = std::min(812 * s, size.x - 48 * s), y0 = std::max(20 * s, size.y * 0.05f);
    ImGui::SetCursorPos(ImVec2((size.x - cw) * 0.5f, y0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16 * s, 0));
    ImGui::BeginChild("setup", ImVec2(cw, size.y - y0 - 12 * s), ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleVar();
    ImGui::PushFont(f_head);
    ImGui::TextUnformatted(tr("Установка игры", "Game setup"));
    ImGui::PopFont();
    ImGui::PushStyleColor(ImGuiCol_Text, ImColor(C_DIM).Value);
    ImGui::TextWrapped("%s", tr("Lumen Recast собирает игру из ваших файлов: нужны базовая игра, обновление 2.0.2 и ваш "
                       "prod.keys. Ваши файлы не изменяются. Понадобится около 20 ГБ свободного места на диске и около "
                       "10 минут.",
                "Lumen Recast builds the game from your own files: you need the base game, update 2.0.2 and your prod.keys. Your files are not changed. It takes about 20 GB of free disk space and about 10 minutes."));
    ImGui::PopStyleColor();
    ImGui::Dummy(ImVec2(0, 10 * s));
    float w = ImGui::GetContentRegionAvail().x - 14 * s;
    if (g_su == SU_RUNNING) {
        static const Text kStages[] = {{"Проверка файлов", "Checking the files"},
                                              {"Версия 2.0.2 подтверждена. Распаковка данных игры (самая долгая часть)",
                "Version 2.0.2 confirmed. Unpacking the game data (the longest part)"},
                                              {"Подготовка кода игры (около 5 минут)",
                "Preparing the game code (about 5 minutes)"}, {"Загрузка ooz",
                "Downloading ooz"}, {"Сборка игры",
                "Building the game"}};
        ImGui::TextWrapped("%s", kStages[g_su_level].get());
        ImVec2 p = ImGui::GetCursorScreenPos();
        float h = 14 * s;
        ImDrawList *dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), IM_COL32(255, 255, 255, 30), 6 * s);
        if (g_su_level == 4 && g_su_total > 0)
            dl->AddRectFilled(p, ImVec2(p.x + w * g_su_n / g_su_total, p.y + h), C_GOLD, 6 * s);
        else if (g_su_level <= 1 && g_su_pct >= 0)
            dl->AddRectFilled(p, ImVec2(p.x + w * g_su_pct / 100.0f, p.y + h), C_GOLD, 6 * s);
        else {   // no figure for this step: a block moving to and fro shows it is alive
            float seg = w * 0.25f, x = (w - seg) * (0.5f + 0.5f * sinf((float)now_s() * 2.0f));
            dl->AddRectFilled(ImVec2(p.x + x, p.y), ImVec2(p.x + x + seg, p.y + h), C_GOLD, 6 * s);
        }
        ImGui::Dummy(ImVec2(w, h));
        int sec = (int)(now_s() - g_su_started);
        ImGui::TextDisabled(tr("Прошло %d:%02d", "Elapsed %d:%02d"), sec / 60, sec % 60);
        ImGui::Dummy(ImVec2(0, 8 * s));
        ImGui::TextWrapped("%s", tr("Не закрывайте окно. Если закрыть его, установка остановится; потом её можно запустить заново.",
                "Do not close the window. If you close it, the setup stops; you can start it again later."));
        ImGui::Dummy(ImVec2(0, 10 * s));
        if (button(tr("Отмена", "Cancel"), false, 160 * s)) setup_cancel();
    } else if (g_su == SU_DONE) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImColor(C_OK).Value);
        ImGui::TextWrapped("%s", tr("Готово: игра собрана. Её можно запускать.", "Done: the game is built and ready to play."));
        ImGui::PopStyleColor();
        if (!g_su_dlc.empty()) ImGui::TextWrapped("%s", g_su_dlc.c_str());
        ImGui::Dummy(ImVec2(0, 10 * s));
        if (button(tr("Играть", "Play"), true, 220 * s)) {
            g_su = SU_IDLE;
            g_screen = S_START;
        }
    } else {
        if (g_su == SU_FAILED) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImColor(C_BAD).Value);
            ImGui::TextWrapped("%s", g_su_error.c_str());
            ImGui::PopStyleColor();
            if (ImGui::SmallButton(tr("Открыть лог", "Open log")))
                open_path((g_root + L"\\logs\\prepare.log").c_str());
            ImGui::Dummy(ImVec2(0, 10 * s));
        }
        setup_row(0, tr("1. Базовая игра (.nsp, .nsz или .xci)", "1. Base game (.nsp, .nsz or .xci)"), tr("Файл игры", "Game file"), w, s);
        setup_row(1, tr("2. Обновление 2.0.2 (.nsp или .nsz)", "2. Update 2.0.2 (.nsp or .nsz)"), tr("Файл обновления", "Update file"), w, s);
        setup_row(2, tr("3. Ключи prod.keys (ваши, с вашей консоли)", "3. prod.keys (your own, from your console)"), "prod.keys", w, s);
        if (!file_exists(ooz_path())) {
            ImGui::Checkbox(tr("Скачать распаковщик ooz для прогрева шейдеров (рекомендуется)",
                "Download the ooz unpacker to warm up shaders (recommended)"), &g_su_ooz);
            ImGui::PushFont(f_small);
            ImGui::PushStyleColor(ImGuiCol_Text, ImColor(C_DIM).Value);
            ImGui::TextWrapped("%s", tr("ooz (лицензия GPLv3) скачают с официального PyPI (pyooz 0.0.8) и проверят контрольную "
                               "сумму. Без него шейдеры соберутся уже во время игры.",
                "ooz (GPLv3 licence) is downloaded from the official PyPI (pyooz 0.0.8) and its checksum is verified. Without it shaders are built while you play."));
            ImGui::PopStyleColor();
            ImGui::PopFont();
            ImGui::Dummy(ImVec2(0, 8 * s));
        }
        ImGui::BeginDisabled(!setup_ready());
        if (button(g_su == SU_FAILED ? tr("Повторить", "Retry") : tr("Установить", "Install"), true, 220 * s)) setup_start();
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (button(tr("Назад", "Back"), false, 140 * s)) g_screen = S_START;
    }
    ImGui::EndChild();
}

static void screen_settings(ImVec2 size, float s) {
    draw_background(ImGui::GetBackgroundDrawList(), size, 0.86f);
    float margin = std::max(16 * s, size.x * 0.035f);
    float panel_w = std::min(size.x - margin * 2, 1180 * s);
    float x0 = (size.x - panel_w) * 0.5f, y0 = margin;
    float bar_h = ImGui::GetFrameHeight() + 28 * s;
    float panel_h = size.y - margin * 2 - bar_h;

    ImGui::SetCursorPos(ImVec2(x0, y0));
    ImGui::PushFont(f_head);
    ImGui::TextUnformatted(tr("Настройки", "Settings"));
    ImGui::PopFont();
    ImGui::SameLine();
    ImGui::SetCursorPosX(x0 + panel_w - ImGui::CalcTextSize("Lumen Recast").x);
    ImGui::TextDisabled("Lumen Recast");
    float top = ImGui::GetCursorPosY() + 6 * s;
    panel_h -= top - y0;

    float side_w = std::min(175 * s, panel_w * 0.28f);
    ImGui::SetCursorPos(ImVec2(x0, top));
    ImGui::BeginChild("side", ImVec2(side_w, panel_h), ImGuiChildFlags_None);
    ImGui::Dummy(ImVec2(0, 6 * s));
    for (int p = 0; p < P_COUNT; p++) {
        ImGui::SetCursorPosX(6 * s);
        const char *name = kPageNames[p];
        if (ImGui::Selectable(name, g_page == p, 0, ImVec2(side_w - 12 * s, 0))) g_page = p;
        if (g_page == p) {   // the gold bar of the active section
            ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
            ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(a.x, a.y + 3 * s), ImVec2(a.x + 3 * s, b.y - 3 * s),
                                                      IM_COL32(227, 184, 92, 255), 2 * s);
        }
    }
    ImGui::EndChild();

    ImGui::SetCursorPos(ImVec2(x0 + side_w + 12 * s, top));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16 * s, 12 * s));
    ImGui::BeginChild("page", ImVec2(panel_w - side_w - 12 * s, panel_h), ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleVar();
    ImGui::PushFont(f_head);
    ImGui::TextUnformatted(kPageNames[g_page]);
    ImGui::PopFont();
    if (g_page != P_FIXES && g_page != P_MODS) {   // a small text button at the right of the title
        const char *label = tr("Сбросить раздел", "Reset section");
        float w = ImGui::CalcTextSize(label).x + ImGui::GetStyle().FramePadding.x * 2;
        ImGui::SameLine(ImGui::GetContentRegionMax().x - w - 10 * s);
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1, 1, 1, 0.08f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(1, 1, 1, 0.14f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImColor(C_DIM).Value);
        if (ImGui::Button(label)) reset_page(g_page);
        ImGui::PopStyleColor(4);
    }
    ImGui::Separator();
    if (g_page == P_PATHS) slots_block(s);
    if (g_page == P_MODS) mods_block(s);
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(8 * s, 10 * s));
    ImGui::PushStyleColor(ImGuiCol_TableBorderLight, ImVec4(0.21f, 0.23f, 0.28f, 1));
    // the table stops short of the scroll bar, so fields do not touch it
    ImVec2 outer(ImGui::GetContentRegionAvail().x - 12 * s, 0);
    if (ImGui::BeginTable("rows", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerH, outer)) {
        ImGui::TableSetupColumn("l", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("w", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        for (int i = 0; i < kItemCount; i++) {
            if (g_items[i].page != g_page) continue;
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            row_label(g_items[i]);
            ImGui::TableSetColumnIndex(1);
            row_widget(g_items[i], s);
        }
        ImGui::EndTable();
    }
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    ImGui::Dummy(ImVec2(0, 6 * s));
    switch (g_page) {
    case P_GFX: page_note(tr("FSR, цвет, HDR и тени меняются в игре: F1.",
                "FSR, colour, HDR and shadows are changed in the game: F1.")); break;
    case P_LANG: page_note(tr("Русский текст игры ставится модом.", "Russian game text is installed with a mod.")); break;
    case P_INPUT: binds_block(s); break;
    case P_PATHS: page_note(tr("Относительный путь считается от папки игры.",
                "A relative path starts from the game folder.")); break;
    case P_FIXES: page_note(tr("Лаунчер записывает их при каждом сохранении.",
                "The launcher writes these on every save.")); break;
    default: break;
    }
    ImGui::EndChild();

    ImGui::SetCursorPos(ImVec2(x0, size.y - margin - bar_h + 14 * s));
    if (button(tr("Сохранить и назад", "Save and back"), true, 230 * s)) leave_settings(true);
    ImGui::SameLine();
    if (button(tr("Отмена", "Cancel"), false, 150 * s) ||
        (ImGui::IsKeyPressed(ImGuiKey_Escape) && !ImGui::IsAnyItemActive() && g_cap.action < 0 && !g_cap_settle))
        leave_settings(false);
    ImGui::SameLine();
    if (unsaved()) ImGui::TextColored(ImColor(C_WARN).Value, "%s", tr("есть несохранённые изменения", "unsaved changes"));
    else message_line();
}

// ---------------------------------------------------------------------------------------------------- update

// "Проверить обновления" (docs/updater.md): nothing is asked on the network before the player presses it. The check and
// the download run updater\lumen_updater.py beside the open launcher, like the setup: no window, output to a file in
// updates\, looked at once a frame. The replacing itself starts with the launcher's pid and the launcher quits; the
// updater opens it again and what happened is read from updates\last-run.json.
enum UpdateState { UP_IDLE, UP_CHECK, UP_FOUND, UP_DOWNLOAD, UP_READY, UP_ASK_BACK, UP_NOTE };
static UpdateState g_up = UP_IDLE;
static PrepareProc g_up_proc;
static upd::State g_up_disk;     // update-state.json, read at the start and after each command
static std::string g_up_latest, g_up_notes;   // the version the check found
static long long g_up_size;
static bool g_up_rebuild, g_up_repair;
static float g_up_part;          // how much of the release is downloaded, 0..1
static upd::News g_up_note;      // UP_NOTE: the text and what is offered under it
static std::wstring g_up_log;    // the log behind a failure ("" none)
static const wchar_t kReleasePage[] = L"https://github.com/Wohorchik/lumen-recast/releases";

static std::wstring updates_dir() { return g_root + L"\\updates"; }

static void up_note(const std::string &text, bool bad, bool page = false) {
    g_up = UP_NOTE;
    g_up_note = upd::News();
    g_up_note.text = text;
    g_up_note.bad = bad;
    g_up_note.page = page;
    g_up_log.clear();
}

static void update_read_state() {
    std::wstring file = updates_dir() + L"\\update-state.json";
    g_up_disk = upd::read_state(file_exists(file), read_text(file));
    if (g_up_disk.done && !file_exists(updates_dir() + L"\\" + widen(g_up_disk.backup) + L"\\journal.json"))
        g_up_disk.done = false;   // the copy was deleted by hand
}

// Whether an updater or a setup holds this folder (updater/folder_lock.py: the first byte of updates\install.lock).
static bool folder_busy() {
    HANDLE f = CreateFileW((updates_dir() + L"\\install.lock").c_str(), GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    OVERLAPPED at{};
    bool free = LockFileEx(f, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &at);
    if (free) UnlockFileEx(f, 0, 1, 0, &at);
    CloseHandle(f);
    return !free;
}

// An update is replacing files right now: a launcher opened by hand meanwhile would only be in its way.
static bool update_in_progress() {
    if (!folder_busy()) return false;
    update_read_state();
    return g_up_disk.interrupted || dir_exists(updates_dir() + L"\\staging");
}

// Starts the updater. With p it runs inside a job, so that closing the launcher or "Отмена" ends it; without p it is
// left to itself, because it has to outlive this launcher.
static bool update_start(const wchar_t *args, const wchar_t *log_name, PrepareProc *p) {
    const std::wstring py = g_root + L"\\python\\python.exe", script = g_root + L"\\updater\\lumen_updater.py";
    if (!file_exists(py) || !file_exists(script)) {
        up_note(tr("В папке лаунчера не хватает файлов. Скачайте Lumen Recast заново.",
                "Files are missing from the launcher folder. Download Lumen Recast again."), true, true);
        return false;
    }
    CreateDirectoryW(updates_dir().c_str(), nullptr);
    SECURITY_ATTRIBUTES inherit = {sizeof inherit, nullptr, TRUE};
    std::wstring log_path = updates_dir() + L"\\" + log_name;
    HANDLE log = CreateFileW(log_path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                             CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (log == INVALID_HANDLE_VALUE) {
        up_note(tr("Нет прав на запись в папку Lumen Recast. Перенесите её в обычную папку, не в Program Files.",
                "No permission to write to the Lumen Recast folder. Move it to an ordinary folder, not Program Files."), true);
        return false;
    }
    // the folder with its last backslash: "D:" alone would mean the current folder of that drive
    std::wstring cmd = quote_arg(py) + L" -X utf8 " + quote_arg(script) + L" --root " + quote_arg(g_root + L"\\") + L" " + args;
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(0);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = log;
    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessW(py.c_str(), buf.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr,
                             (g_root + L"\\").c_str(), &si, &pi);
    CloseHandle(log);
    if (!ok) {
        up_note(tr("Не удалось запустить программу обновления. Возможно, её блокирует антивирус.",
                "Could not start the updater. An antivirus may be blocking it."), true);
        return false;
    }
    if (p) p->process = pi.hProcess, p->job = kill_job(pi.hProcess);
    else CloseHandle(pi.hProcess);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    return true;
}

static void update_check() {
    if (blocked("update check", nullptr)) return;
    if (!upd::has_key(read_text(g_root + L"\\updater\\update-pubkey.txt"))) return up_note(upd::no_key(), false, true);
    if (update_start(L"check", L"check.log", &g_up_proc)) g_up = UP_CHECK;
}

static void update_download() {
    if (blocked("update download", nullptr)) return;
    g_up_part = 0;
    if (update_start(L"download", L"download.log", &g_up_proc)) g_up = UP_DOWNLOAD;
}

// apply or rollback: hands over to the updater and closes this launcher.
static void update_hand_over(const wchar_t *what) {
    if (blocked("update", what)) return;
    if (folder_busy()) return up_note(upd::why("another update or the game setup is running").text, true);
    std::wstring args = L"--wait-pid " + std::to_wstring(GetCurrentProcessId()) + L" --relaunch " + what;
    if (update_start(args.c_str(), L"apply.log", nullptr)) PostQuitMessage(0);
}

static void update_cancel() {
    end_job(&g_up_proc);
    DeleteFileW((updates_dir() + L"\\download\\release.part").c_str());
    g_up = UP_IDLE;
    update_read_state();
}

// The news after a restart, once: the file is renamed when it is shown. Without news, what an update left unfinished.
static void update_news(bool keep_file) {
    update_read_state();
    const std::wstring last = updates_dir() + L"\\last-run.json";
    if (file_exists(last)) {
        g_up_note = upd::read_news(read_text(last), g_up_disk);
        g_up = UP_NOTE;
        const std::wstring log = updates_dir() + L"\\apply.log";
        if (g_up_note.bad && file_exists(log)) g_up_log = log;
        if (!keep_file)
            MoveFileExW(last.c_str(), (updates_dir() + L"\\last-run-shown.json").c_str(), MOVEFILE_REPLACE_EXISTING);
    }
}

static void update_done(const std::wstring &log_path) {
    DWORD code = 1;
    GetExitCodeProcess(g_up_proc.process, &code);
    close_job(&g_up_proc);
    update_read_state();
    upd::Fields f;
    bool answer = upd::parse_output(read_text(log_path), &f);
    const std::string error = upd::str(f, "error");
    if (!answer || !error.empty() || (code != 0 && code != 10)) {
        upd::Why w = upd::why(error);
        up_note(w.text, true, w.page);
        g_up_log = log_path;
        return;
    }
    if (g_up == UP_DOWNLOAD) {
        if (upd::str(f, "status") == "downloaded") g_up = UP_READY;
        else up_note(tr("У вас уже последняя версия.", "You already have the latest version."), false);
        return;
    }
    if (!upd::flag(f, "update_available")) return up_note(tr("У вас последняя версия.", "You have the latest version."), false);
    g_up_latest = upd::shown_version(upd::str(f, "latest"));
    g_up_repair = g_up_latest == upd::shown_version(upd::str(f, "current"));
    g_up_rebuild = upd::flag(f, "requires_rebuild");
    g_up_size = upd::number(f, "size");
    g_up_notes = upd::str(f, "notes");
    if (g_up_notes.size() > 600) {   // cut at a space, so no letter is cut in half
        g_up_notes.resize(g_up_notes.find_last_of(" \n", 600) == std::string::npos ? 0 : g_up_notes.find_last_of(" \n", 600));
        g_up_notes += "…";
    }
    g_up = UP_FOUND;
}

static void update_poll() {
    // The player may have gone to the settings or started the game during the download: the launcher closes only from the
    // start screen, where nothing unsaved is on screen.
    if (g_up == UP_READY && g_screen == S_START && !g_run.running && g_su != SU_RUNNING) {
        g_up = UP_IDLE;
        update_hand_over(L"apply");
    }
    if ((g_up != UP_CHECK && g_up != UP_DOWNLOAD) || !g_up_proc.process) return;
    if (g_up == UP_DOWNLOAD && g_up_size > 0) {
        HANDLE h = CreateFileW((updates_dir() + L"\\download\\release.part").c_str(), 0,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        LARGE_INTEGER n{};
        if (h != INVALID_HANDLE_VALUE) {
            if (GetFileSizeEx(h, &n)) g_up_part = std::min(1.0f, (float)((double)n.QuadPart / (double)g_up_size));
            CloseHandle(h);
        }
    }
    if (WaitForSingleObject(g_up_proc.process, 0) == WAIT_OBJECT_0)
        update_done(updates_dir() + (g_up == UP_CHECK ? L"\\check.log" : L"\\download.log"));
}

// The panel in the start screen's top left corner, the counterpart of the report plate on the right.
static void update_controls(float s) {
    const bool wide = g_up != UP_IDLE || g_up_disk.damaged || g_up_disk.interrupted;
    ImGui::SetCursorPos(ImVec2(16 * s, 14 * s));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.03f, 0.05f, 0.11f, wide ? 0.90f : 0.67f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 8 * s);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12 * s, 10 * s));
    ImGui::BeginChild("update", ImVec2(wide ? 370 * s : 0, 0),
                      ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_AutoResizeY |
                          (wide ? 0 : ImGuiChildFlags_AutoResizeX));
    ImGui::PushFont(f_small);
    const float half = (346 * s - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
    auto line = [](const std::string &t, ImU32 c) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImColor(c).Value);
        ImGui::TextWrapped("%s", t.c_str());
        ImGui::PopStyleColor();
    };
    const char *const kept = tr("Сохранения, моды и настройки останутся.", "Saves, mods and settings are kept.");
    switch (g_up) {
    case UP_IDLE:
        if (g_up_disk.interrupted)
            line(tr("Прошлое обновление прервалось. Верните прошлую версию, затем обновитесь ещё раз.",
                "The last update was interrupted. Go back to the previous version, then update again."), C_WARN);
        else if (g_up_disk.damaged)
            line(tr("Прошлое обновление прервалось, часть файлов лаунчера может быть повреждена. Проверьте обновления: "
                 "файлы поставятся заново.",
                "The last update was interrupted and some launcher files may be damaged. Check for updates: the files will be installed again."), C_WARN);
        if (!g_up_disk.interrupted && ImGui::SmallButton(tr("Проверить обновления", "Check for updates"))) update_check();
        if ((g_up_disk.done || g_up_disk.interrupted) && ImGui::SmallButton(tr("Вернуть прошлую версию",
                "Go back to previous version"))) g_up = UP_ASK_BACK;
        break;
    case UP_CHECK:
        line(tr("Проверяю обновления…", "Checking for updates…"), C_INK);
        if (ImGui::SmallButton(tr("Отмена", "Cancel"))) update_cancel();
        break;
    case UP_FOUND: {
        char mb[32];
        snprintf(mb, sizeof mb, tr(" (%lld МБ)", " (%lld MB)"), (g_up_size + (1 << 20) - 1) >> 20);
        line((g_up_repair ? tr("Файлы версии ", "The files of version ") + g_up_latest + tr(" можно поставить заново", " can be installed again") : tr("Есть новая версия ",
                "A new version is available: ") + g_up_latest) +
                 (g_up_size > 0 ? mb : "") + ".", C_OK);
        if (!g_up_notes.empty()) line(g_up_notes, C_INK);
        line(std::string(tr("Лаунчер скачает её, закроется на пару минут и откроется снова. ",
                "The launcher will download it, close for a couple of minutes and open again. ")) + kept, C_INK);
        if (g_up_rebuild) line(tr("После этого игру нужно будет установить заново.",
                "After that the game has to be installed again."), C_WARN);
        if (button(tr("Обновить", "Update"), true, half)) update_download();
        ImGui::SameLine();
        if (button(tr("Позже", "Later"), false, half)) g_up = UP_IDLE;
        break;
    }
    case UP_DOWNLOAD:
    case UP_READY: {
        line(tr("Скачиваю обновление: ", "Downloading the update: ") + std::to_string((int)(g_up_part * 100)) + " %", C_INK);
        ImVec2 p = ImGui::GetCursorScreenPos();
        float w = 346 * s, h = 8 * s;
        ImGui::GetWindowDrawList()->AddRectFilled(p, ImVec2(p.x + w, p.y + h), IM_COL32(255, 255, 255, 30), h / 2);
        if (g_up_part > 0.02f)
            ImGui::GetWindowDrawList()->AddRectFilled(p, ImVec2(p.x + w * g_up_part, p.y + h), C_GOLD, h / 2);
        ImGui::Dummy(ImVec2(w, h));
        line(tr("Потом лаунчер закроется и откроется снова сам.",
             "The launcher will then close and open again by itself."), C_DIM);
        if (ImGui::SmallButton(tr("Отмена", "Cancel"))) update_cancel();
        break;
    }
    case UP_ASK_BACK:
        line(std::string(g_up_disk.from.empty() ? tr("Вернуть прошлую версию?", "Go back to the previous version?")
                                                : tr("Вернуть версию ", "Go back to version ") + upd::shown_version(g_up_disk.from) + "?") +
                 tr(" Лаунчер закроется и откроется снова. ", " The launcher will close and open again. ") + kept, C_INK);
        if (button(tr("Вернуть", "Go back"), true, half)) {
            g_up = UP_IDLE;
            update_hand_over(L"rollback");
        }
        ImGui::SameLine();
        if (button(tr("Отмена", "Cancel"), false, half)) g_up = UP_IDLE;
        break;
    case UP_NOTE:
        line(g_up_note.text, g_up_note.bad ? C_BAD : C_INK);
        if (g_up_note.rebuild && ImGui::SmallButton(tr("Установить заново", "Reinstall"))) g_up = UP_IDLE, g_screen = S_SETUP;
        if (g_up_note.page && ImGui::SmallButton(tr("Открыть страницу проекта", "Open the project page"))) open_path(kReleasePage);
        if (!g_up_log.empty() && ImGui::SmallButton(tr("Открыть журнал", "Open log"))) open_path(g_up_log.c_str());
        if (ImGui::SmallButton(tr("Понятно", "OK"))) g_up = UP_IDLE;
        break;
    }
    ImGui::PopFont();
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
}

// --demo update-<state>: the panel in that state, for screenshots.
static void update_demo(const std::wstring &state) {
    g_up_disk = upd::State();
    g_up_latest = "0.4.0", g_up_size = 154942826, g_up_rebuild = true, g_up_repair = false;
    if (state == L"idle") g_up_disk.done = true;
    if (state == L"check") g_up = UP_CHECK;
    if (state == L"found") g_up = UP_FOUND;
    if (state == L"download") g_up = UP_DOWNLOAD, g_up_part = 0.37f;
    if (state == L"nokey") up_note(upd::no_key(), false, true);
    if (state == L"offline") up_note(upd::why("download failed").text, true), g_up_log = L"check.log";
    if (state == L"back") g_up = UP_ASK_BACK, g_up_disk.from = "0.3.13";
    if (state == L"damaged") g_up_disk.damaged = true;
    if (state == L"done")
        g_up = UP_NOTE, g_up_note = upd::read_news("{\"cmd\": \"apply\", \"status\": \"updated\", \"to\": \"0.4.0\", \"requires_rebuild\": true}", g_up_disk);
}

static void frame(ImVec2 size, float s) {
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(size);
    ImGui::Begin("##root", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBackground |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
    apply_lang();   // the Language page's choice shows at once
    static bool shown = lang::english;
    if (shown != lang::english) {   // the texts that are kept rather than built each frame
        shown = lang::english;
        check_files();
        check_all();
        g_message.clear();
        g_mods.msg.clear();
    }
    static double next_check;
    if (g_screen == S_START && !g_run.running && ImGui::GetTime() >= next_check) {   // files may appear or go away
        check_files();
        next_check = ImGui::GetTime() + 2.0;
    }
    if (g_autosetup && g_su == SU_IDLE) {   // --autosetup: the files came on the command line; press "Установить"
        g_autosetup = false;
        g_screen = S_SETUP;
        check_all();
        if (setup_ready()) setup_start();
    }
    setup_poll();
    update_poll();
    mods_poll();
    if (g_screen == S_START) g_bg ? screen_start_art(size, s) : screen_start(size, s);
    if (g_screen == S_START) {
        if (!g_run.running) report_controls(size, s), update_controls(s);
    } else if (g_screen == S_SETUP) screen_setup(size, s);
    else screen_settings(size, s);
    crash_window(size, s);
    ImGui::End();
}

// ---------------------------------------------------------------------------------------------------- reports

// Builds the report of one session with installer\report_collect.py (the bundled Python, no network). Returns the ZIP
// path, or "" with the reason in *why. Dumps are included only when the player chose the extended level.
static std::wstring build_report(const std::wstring &session, const wchar_t *level, std::wstring *why) {
    if (blocked("report", nullptr)) {   // it would run Python
        *why = tr(L"Тестовый режим: отчёт не собирается.", L"Test mode: no report is made.");
        return L"";
    }
    const std::wstring &dir = g_game.dir;
    std::wstring py = exe_dir() + L"\\python\\python.exe";
    std::wstring script = exe_dir() + L"\\installer\\report_collect.py";
    if (!file_exists(py) || !file_exists(script)) {
        *why = tr(L"Не найден python\\python.exe или installer\\report_collect.py.",
               L"python\\python.exe or installer\\report_collect.py was not found.");
        return L"";
    }
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t stamp[32];
    swprintf(stamp, 32, L"%04u%02u%02u-%02u%02u%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    std::wstring out = dir + L"\\reports\\report-" + stamp + L".zip";
    std::wstring cmd = L"\"" + py + L"\" -X utf8 -I \"" + script + L"\" --session \"" + session + L"\" --root \"" +
                       dir + L"\" --level " + level + L" --out \"" + out + L"\" --prune \"" + dir + L"\\reports\"";
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(0);
    SECURITY_ATTRIBUTES inherit = {sizeof inherit, nullptr, TRUE};
    HANDLE log = CreateFileW((session + L"\\collect.log").c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherit,
                             CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = log;
    PROCESS_INFORMATION pi{};
    BOOL started = CreateProcessW(nullptr, buf.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                                  dir.c_str(), &si, &pi);
    if (log != INVALID_HANDLE_VALUE) CloseHandle(log);
    if (!started) {
        *why = tr(L"Не удалось запустить сборщик отчёта.", L"Could not start the report collector.");
        return L"";
    }
    CloseHandle(pi.hThread);
    WaitForSingleObject(pi.hProcess, 120000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    if (code != 0) {
        *why = tr(L"Сборщик остановился с кодом ", L"The collector stopped with code ") + std::to_wstring(code) + tr(L". Подробности: ", L". Details: ") + session + L"\\collect.log";
        return L"";
    }
    return out;
}

static void mark_offered(const std::wstring &session) {
    HANDLE f = CreateFileW((session + L"\\offered").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
}

// The window that says why the game ended (crash_explain.hpp) and packs the report. It is drawn by the launcher
// itself, so nothing that runs the game without the launcher (the test runs) ever waits on it.
struct CrashWindow {
    bool open = false;
    explain::Kind kind = explain::NONE;
    std::string code;            // "ACCESS_VIOLATION · nvoglv64.dll", for the developer
    std::wstring session, log;   // log: the game's log of that run, "" for an earlier start
    std::wstring zip;
    std::string error;
    int build_in = 0;            // frames until the report is built, so that "Собираю отчёт" is seen first
};
static CrashWindow g_crash;

static void crash_open(explain::Kind kind, const std::string &code, const std::wstring &session,
                       const std::wstring &log) {
    g_crash = CrashWindow();
    g_crash.open = true;
    g_crash.kind = kind;
    g_crash.code = code;
    g_crash.session = session;
    g_crash.log = log;
}

// The last FATAL line of a log, from its last 64 KiB.
static std::string log_fatal_line(const std::wstring &path) {
    std::string out;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return out;
    LARGE_INTEGER size = {}, from = {};
    if (GetFileSizeEx(f, &size) && size.QuadPart > 65536) from.QuadPart = size.QuadPart - 65536;
    SetFilePointerEx(f, from, nullptr, FILE_BEGIN);
    char buf[4096];
    DWORD got = 0;
    while (out.size() < 1024 * 1024 && ReadFile(f, buf, sizeof buf, &got, nullptr) && got) out.append(buf, got);
    CloseHandle(f);
    return explain::fatal_line(out);
}

// After the game ended: opens the window unless it ended normally.
static void offer_after_game() {
    report::Status st;
    if (!g_run.session.empty()) st = report::parse_status(read_text(g_run.session + L"\\status.json"));
    explain::Ending e;
    e.has_status = st.ok;
    e.state = st.state;
    e.category = st.category;
    e.module = st.module;
    e.fatal_line = log_fatal_line(g_run.log);
    e.exit_code = g_run.code;
    explain::Kind kind = explain::classify(e);
    report::log_line(g_game.dir, "game ended, session " + narrow(g_run.session) + ", state " +
                                     (st.ok ? st.state : std::string("none")) + ", exit " + std::to_string(g_run.code) +
                                     ", window " + std::to_string((int)kind));
    if (kind == explain::NONE) return;
    if (!g_run.session.empty()) {
        if (file_exists(g_run.session + L"\\offered")) return;
        mark_offered(g_run.session);
    }
    std::string code = st.category.empty() ? st.state : st.category;
    if (!st.module.empty()) code += " · " + st.module;
    if (!st.ok) {
        char hex[32];
        snprintf(hex, sizeof hex, "0x%08lX", (unsigned long)g_run.code);
        code = hex;
    }
    crash_open(kind, code, g_run.session, g_run.log);
}

static void crash_window(ImVec2 size, float s) {
    if (!g_crash.open) return;
    if (g_crash.build_in && !--g_crash.build_in) {
        std::wstring why;
        g_crash.zip = build_report(g_crash.session, report::dump_consent(g_game.dir) ? L"extended" : L"standard", &why);
        g_crash.error = g_crash.zip.empty() ? narrow(why) : std::string();
    }
    const char *id = "##crash";
    if (!ImGui::IsPopupOpen(id)) ImGui::OpenPopup(id);
    const float w = std::min(620 * s, size.x - 32 * s);
    ImGui::SetNextWindowPos(ImVec2(size.x * 0.5f, size.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(w, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(26 * s, 22 * s));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, std::max(1.0f, s));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1, 1, 1, 0.14f));
    if (ImGui::BeginPopupModal(id, nullptr,
                               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings)) {
        auto line = [](ImFont *f, const std::string &t, ImU32 c) {
            ImGui::PushFont(f);
            ImGui::PushStyleColor(ImGuiCol_Text, ImColor(c).Value);
            ImGui::TextWrapped("%s", t.c_str());
            ImGui::PopStyleColor();
            ImGui::PopFont();
        };
        const explain::Text t = explain::text(g_crash.kind);
        line(f_head, t.head, C_BAD);
        line(f_body, t.advice, C_INK);
        if (!g_crash.code.empty()) line(f_small, tr("Код для разработчика: ", "Code for the developer: ") + g_crash.code, C_DIM);
        ImGui::Spacing();
        if (!g_crash.zip.empty()) {
            line(f_small, tr("Отчёт сохранён: ", "Report saved: ") + narrow(g_crash.zip), C_OK);
            line(f_small, tr("Он никуда не отправлен. Приложите этот файл, когда будете писать о проблеме.",
                "It has not been sent anywhere. Attach this file when you write about the problem."), C_DIM);
        } else if (g_crash.build_in) {
            line(f_small, tr("Собираю отчёт…", "Making the report…"), C_INK);
        } else {
            if (!g_crash.error.empty()) line(f_small, g_crash.error, C_WARN);
            line(f_small,
                 report::dump_consent(g_game.dir)
                     ? tr("В архив попадут журналы, сведения о компьютере и дамп памяти игры (в нём могут быть фрагменты "
                       "её данных). Сохранений, ключей и файлов игры там нет. Само ничего не отправляется.",
                "The archive will hold logs, information about the computer and a memory dump of the game (it may contain fragments of its data). No saves, keys or game files. Nothing is sent automatically.")
                     : tr("В архив попадут журналы и сведения о компьютере. Сохранений, ключей и файлов игры там нет. "
                       "Само ничего не отправляется.",
                "The archive will hold logs and information about the computer. No saves, keys or game files. Nothing is sent automatically."),
                 C_DIM);
        }
        ImGui::Spacing();
        ImGui::PushFont(f_status);
        const float gap = ImGui::GetStyle().ItemSpacing.x, third = (ImGui::GetContentRegionAvail().x - 2 * gap) / 3;
        bool close = false;
        if (g_crash.session.empty()) ImGui::BeginDisabled();
        if (!g_crash.zip.empty()) {
            if (button(tr("Открыть папку", "Open folder"), true, third)) open_path((g_game.dir + L"\\reports").c_str());
        } else if (button(tr("Собрать отчёт", "Make report"), true, third) && !g_crash.build_in) {
            g_crash.build_in = 3;
        }
        if (g_crash.session.empty()) ImGui::EndDisabled();
        ImGui::SameLine();
        if (g_crash.log.empty()) ImGui::BeginDisabled();
        if (button(tr("Открыть журнал", "Open log"), false, third)) open_path(g_crash.log.c_str());
        if (g_crash.log.empty()) ImGui::EndDisabled();
        ImGui::SameLine();
        if (button(tr("Закрыть", "Close"), false, third) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) close = true;
        ImGui::PopFont();
        if (close) {
            g_crash.open = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
}

// --demo crash-<kind>: that window, for screenshots.
static void crash_demo(const std::wstring &what) {
    explain::Kind k = explain::INTERNAL;
    std::string code = "ACCESS_VIOLATION";
    if (what == L"driver") k = explain::GPU_DRIVER, code = "ACCESS_VIOLATION · nvoglv64.dll";
    if (what == L"memory") k = explain::MEMORY, code = "OUT_OF_MEMORY";
    if (what == L"hang") k = explain::HANG, code = "hang";
    if (what == L"cut") k = explain::CUT_OFF, code = "running";
    crash_open(k, code, L"demo", L"demo");
    if (what == L"sent") g_crash.zip = L"C:\\Games\\LumenRecast\\reports\\report-20261227-120000.zip";
}

// At start: a session whose status still says running while no such process is alive was cut off (power, a killed
// process). Asked once per session, for the sessions that are not yet marked offered.
static void offer_stale_sessions(const std::wstring &dir) {
    std::wstring base = dir + L"\\reports\\sessions\\*";
    WIN32_FIND_DATAW fd;
    HANDLE find = FindFirstFileW(base.c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE) return;
    std::wstring newest;
    FILETIME best = {};
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == L'.') continue;
        std::wstring sd = dir + L"\\reports\\sessions\\" + fd.cFileName;
        if (file_exists(sd + L"\\offered")) continue;
        report::Status st = report::parse_status(read_text(sd + L"\\status.json"));
        if (!st.ok || st.state != "running") continue;
        if (st.pid > 0) {
            if (HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)st.pid)) {
                CloseHandle(p);   // that game still runs (a launcher that is not this one)
                continue;
            }
        }
        if (newest.empty() || CompareFileTime(&fd.ftLastWriteTime, &best) > 0) {
            newest = sd;
            best = fd.ftLastWriteTime;
        }
    } while (FindNextFileW(find, &fd));
    FindClose(find);
    if (newest.empty()) return;
    crash_open(explain::CUT_OFF, "", newest, L"");
    mark_offered(newest);
}

// The newest session folder of this install ("" when the game has not run here yet).
static std::wstring newest_session() {
    std::wstring base = g_game.dir + L"\\reports\\sessions\\*";
    WIN32_FIND_DATAW fd;
    HANDLE find = FindFirstFileW(base.c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE) return L"";
    std::wstring newest;
    FILETIME best = {};
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == L'.') continue;
        if (newest.empty() || CompareFileTime(&fd.ftLastWriteTime, &best) > 0) {
            newest = fd.cFileName;
            best = fd.ftLastWriteTime;
        }
    } while (FindNextFileW(find, &fd));
    FindClose(find);
    return newest.empty() ? L"" : g_game.dir + L"\\reports\\sessions\\" + newest;
}

// "Сообщить о проблеме": a standard report (no dump) of the newest session, for a problem that did not end the game.
static void report_problem() {
    std::wstring session = newest_session();
    if (session.empty()) {
        message_box(g_hwnd, tr(L"Записей о запусках игры ещё нет. Сначала запустите игру.",
                L"There are no records of game runs yet. Start the game first."), L"Lumen Recast",
                    MB_OK | MB_ICONINFORMATION);
        return;
    }
    std::wstring why;
    std::wstring zip = build_report(session, L"standard", &why);
    if (zip.empty()) {
        message_box(g_hwnd, why.c_str(), tr(L"Lumen Recast: отчёт не собран", L"Lumen Recast: report not made"), MB_OK | MB_ICONWARNING);
        return;
    }
    std::wstring text = tr(L"Отчёт сохранён:\n", L"Report saved:\n") + zip + tr(L"\n\nОткрыть папку с отчётами?",
                L"\n\nOpen the reports folder?");
    if (message_box(g_hwnd, text.c_str(), L"Lumen Recast", MB_YESNO | MB_ICONINFORMATION) == IDYES)
        open_path((g_game.dir + L"\\reports").c_str());
}

// The player's switch for dumps (reports\dump-consent.txt: "1" on, anything else off). Read once per start of the
// launcher and written when the switch changes; the game reads it at its next start.
static void write_consent(bool on) {
    CreateDirectoryW((g_game.dir + L"\\reports").c_str(), nullptr);
    HANDLE f = CreateFileW((g_game.dir + L"\\reports\\dump-consent.txt").c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    char c = on ? '1' : '0';
    DWORD w = 0;
    WriteFile(f, &c, 1, &w, nullptr);
    CloseHandle(f);
}

static void report_controls(ImVec2 size, float s) {
    static bool consent, loaded;
    if (!loaded) {
        consent = report::dump_consent(g_game.dir);
        loaded = true;
    }
    // Right-aligned to the measured width, so the label never runs off the window, on a dark plate for the bright sky.
    const char *dump_label = tr("Дампы при сбое и зависании (большие файлы)", "Dumps on crash and hang (large files)");
    const ImGuiStyle &st = ImGui::GetStyle();
    float w = ImGui::GetFrameHeight() + st.ItemInnerSpacing.x + ImGui::CalcTextSize(dump_label).x;
    float pad = 10 * s;
    ImVec2 at(size.x - w - pad * 2 - 16 * s, 34 * s);
    float h = ImGui::GetFrameHeight() + ImGui::GetTextLineHeight() + st.ItemSpacing.y + 4;
    ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(at.x, at.y), ImVec2(at.x + w + pad * 2, at.y + h + pad * 2),
                                              IM_COL32(8, 12, 28, 170), 8 * s);
    ImGui::SetCursorPos(ImVec2(at.x + pad, at.y + pad));
    ImGui::BeginGroup();
    if (ImGui::SmallButton(tr("Сообщить о проблеме", "Report a problem"))) report_problem();
    if (ImGui::Checkbox(dump_label, &consent)) write_consent(consent);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tr("Дамп содержит фрагменты памяти игры и строки окружения. Включайте, если разработчик попросил.",
                "A dump holds fragments of the game's memory and environment strings. Turn it on if the developer asks."));
    ImGui::EndGroup();
}

// ---------------------------------------------------------------------------------------------------- window

static LRESULT CALLBACK wnd_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (ImGui_ImplWin32_WndProcHandler(h, m, w, l)) return 1;
    switch (m) {
    case WM_SIZE:
        if (g_dev && w != SIZE_MINIMIZED) {
            if (g_rtv) g_rtv->Release(), g_rtv = nullptr;
            g_swap->ResizeBuffers(0, LOWORD(l), HIWORD(l), DXGI_FORMAT_UNKNOWN, 0);
            make_rtv();
        }
        return 0;
    case WM_APP_GAME_EXIT:
        g_run.running = false;
        g_run.finished = true;
        CloseHandle(g_run.process);
        CloseHandle(g_run.job);
        g_run.process = g_run.job = nullptr;
        g_message.clear();
        load_model();   // the F1 menu and F11 may have changed lumen.ini during play
        ShowWindow(h, SW_SHOW);
        SetForegroundWindow(h);
        offer_after_game();
        return 0;
    case WM_SYSCOMMAND:
        if ((w & 0xfff0) == SC_KEYMENU) return 0;
        break;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

// The launcher drawn into a texture, without a window: for --screenshot and --script.
struct Offscreen {
    int w = 0, h = 0;
    float scale = 1;
    ID3D11Texture2D *rt = nullptr, *staging = nullptr;

    bool start(int width, int height, Screen page, int section, float dpi) {
        w = width, h = height, scale = dpi;
        if (!make_device(nullptr)) return false;
        load_background();
        ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        load_fonts(scale);
        set_style(scale);
        ImGui_ImplDX11_Init(g_dev, g_ctx);
        g_screen = page;
        g_page = section;
        D3D11_TEXTURE2D_DESC d = {};
        d.Width = w;
        d.Height = h;
        d.MipLevels = d.ArraySize = 1;
        d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        d.SampleDesc.Count = 1;
        d.BindFlags = D3D11_BIND_RENDER_TARGET;
        g_dev->CreateTexture2D(&d, nullptr, &rt);
        g_dev->CreateRenderTargetView(rt, nullptr, &g_rtv);
        d.BindFlags = 0;
        d.Usage = D3D11_USAGE_STAGING;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        g_dev->CreateTexture2D(&d, nullptr, &staging);
        step(3);   // the first frames lay out windows and children
        return true;
    }
    void step(int frames) {
        ImGuiIO &io = ImGui::GetIO();
        for (int i = 0; i < frames; i++) {
            io.DisplaySize = ImVec2((float)w, (float)h);
            io.DeltaTime = 1.0f / 60;
            ImGui_ImplDX11_NewFrame();
            ImGui::NewFrame();
            frame(io.DisplaySize, scale);
            ImGui::Render();
            const float clear[4] = {0.05f, 0.06f, 0.09f, 1};
            g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
            g_ctx->ClearRenderTargetView(g_rtv, clear);
            ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        }
    }
    int save(const std::wstring &out) {
        g_ctx->CopyResource(staging, rt);
        D3D11_MAPPED_SUBRESOURCE map;
        if (FAILED(g_ctx->Map(staging, 0, D3D11_MAP_READ, 0, &map))) return 3;
        int rc = png_save(out, (const unsigned char *)map.pData, w, h, map.RowPitch) ? 0 : 4;
        g_ctx->Unmap(staging, 0);
        return rc;
    }
    void stop() {
        ImGui_ImplDX11_Shutdown();
        ImGui::DestroyContext();
    }
};

static int screenshot(const std::wstring &out, int w, int h, Screen page, int section, float scale) {
    Offscreen o;
    if (!o.start(w, h, page, section, scale)) return 2;
    int rc = o.save(out);
    o.stop();
    return rc;
}

// --script: mouse and keyboard events go straight into Dear ImGui, so buttons react as to a player's click.
static int run_script(const std::wstring &file, const std::wstring &result, int w, int h, Screen page, int section,
                      float scale) {
    g_script = true;
    std::string script = read_text(file);
    Offscreen o;
    if (!o.start(w, h, page, section, scale)) return 2;
    ImGuiIO &io = ImGui::GetIO();
    int rc = script.empty() ? 5 : 0, number = 0;
    for (size_t at = 0; !rc && at < script.size();) {
        size_t end = script.find('\n', at);
        if (end == std::string::npos) end = script.size();
        std::string line = script.substr(at, end - at);
        at = end + 1;
        number++;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        float x = 0, y = 0, n = 0;
        int frames = 0;
        g_script_log += "> " + line + "\n";
        if (sscanf(line.c_str(), "click %f %f", &x, &y) == 2) {
            io.AddMousePosEvent(x, y);
            o.step(2);
            io.AddMouseButtonEvent(0, true);
            o.step(2);
            io.AddMouseButtonEvent(0, false);
            o.step(3);
        } else if (sscanf(line.c_str(), "wheel %f %f %f", &x, &y, &n) == 3) {
            io.AddMousePosEvent(x, y);
            o.step(2);
            io.AddMouseWheelEvent(0, n);
            o.step(3);
        } else if (line.compare(0, 5, "text ") == 0) {
            io.AddInputCharactersUTF8(line.c_str() + 5);
            o.step(3);
        } else if (sscanf(line.c_str(), "wait %d", &frames) == 1) {
            o.step(frames);
        } else if (line.compare(0, 5, "shot ") == 0) {
            rc = o.save(widen(line.substr(5)));
        } else {
            g_script_log += "unknown line " + std::to_string(number) + "\n";
            rc = 5;
        }
    }
    o.stop();
    if (!result.empty()) {
        FILE *f = _wfopen(result.c_str(), L"wb");
        if (f) fwrite(g_script_log.data(), 1, g_script_log.size(), f), fclose(f);
    }
    return rc;
}

// --headless save|play: the buttons without a window, for tests. play waits for the game (and any process it starts) to
// exit. A line per step goes to the --result file: "save ok", "problems N", "play ok <log>", "exit <code>", or the error.
static int run_headless(const std::wstring &what, const std::wstring &result) {
    std::string out, err;
    int rc = 0;
    if (!save_model(&err)) out += "save error " + err + "\n", rc = 1;
    else out += "save ok\n";
    out += "problems " + std::to_string(g_game.problems.size()) + "\n";
    for (const std::string &p : g_game.problems) out += "problem " + p + "\n";
    if (!rc && what == L"play") {
        if (!g_game.problems.empty()) out += "play refused\n", rc = 2;
        else if (!launch_game(&err)) out += "play error " + err + "\n", rc = 3;
        else {
            out += "play ok " + narrow(g_run.log) + "\n";
            wait_all();
            out += std::string("exit ") + std::to_string(g_run.code) + (g_run.in_job ? " job" : " nojob") + "\n";
            offer_after_game();   // decides and logs; headless draws nothing
            if (g_crash.open) out += std::string("ended ") + explain::text(g_crash.kind).head + "\n";
        }
    }
    if (!rc && what == L"setup") {
        check_all();
        if (!setup_ready()) {
            out += "setup refused\n";
            for (const Pick &k : g_pick) out += "pick " + k.note + "\n";
            rc = 2;
        } else {
            setup_start();
            while (g_su == SU_RUNNING) {
                Sleep(500);
                setup_poll();
            }
            out += g_su == SU_DONE ? "setup ok\n" : "setup failed " + g_su_error + "\n";
            if (g_su != SU_DONE) rc = 3;
        }
    }
    if (!result.empty()) {
        FILE *f = _wfopen(result.c_str(), L"wb");
        if (f) fwrite(out.data(), 1, out.size(), f), fclose(f);
    }
    return rc;
}

// --prepare: the setup without the window, for RecompLauncher's prepare step: runs the same setup as the setup screen
// with the arguments after --prepare and returns its exit code (see prepare_start), showing why it stopped.
static int run_prepare(int argc, wchar_t **argv) {
    std::wstring tail;
    for (int i = 2; i < argc; i++) tail += L" " + quote_arg(argv[i]);
    // The Oodle decompressor for the shader warm-up is fetched from PyPI on the player's PC, with their yes (GPLv3;
    // the release does not carry it). Asked once: when ooz\ooz.pyd is already there, nothing is asked.
    if (!file_exists(g_root + L"\\build\\lumen-prepare\\ooz\\ooz.pyd")) {
        int yes = message_box(nullptr,
            tr(L"Для прогрева шейдеров нужен распаковщик ooz (лицензия GPLv3). Его скачают с официального PyPI "
            L"(pyooz 0.0.8), проверят контрольную сумму и положат в папку игры вместе с текстом лицензии. Скачать?",
            L"Warming up shaders needs the ooz unpacker (GPLv3 licence). It is downloaded from the official PyPI (pyooz 0.0.8), its checksum is verified and it is put into the game folder with the licence text. Download it?"),
            L"Lumen Recast", MB_YESNO | MB_ICONQUESTION);
        if (yes == IDYES) tail += L" --ooz-consent";
    }
    PrepareProc p;
    std::string err;
    int code = 0;
    if (!prepare_start(tail, &p, &err, &code)) {
        message_box(nullptr, widen(err).c_str(), L"Lumen Recast", MB_OK | MB_ICONERROR);
        return code;
    }
    WaitForSingleObject(p.process, INFINITE);
    DWORD exit_code = 1;
    GetExitCodeProcess(p.process, &exit_code);
    CloseHandle(p.process);
    CloseHandle(p.job);
    if (exit_code) {
        std::string why = prepare_why(exit_code) + tr("\n\nПодробности: ", "\n\nDetails: ") + narrow(g_root) + "\\logs\\prepare.log";
        message_box(nullptr, widen(why).c_str(), L"Lumen Recast", MB_OK | MB_ICONERROR);
    }
    return (int)exit_code;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring dir = exe_dir(), shot, headless, result, script;
    bool dir_given = false;
    std::vector<std::string> sets;
    int smoke = 0, pos_x = INT_MIN, pos_y = 0;
    std::wstring demo;   // --demo running|failed|done: the setup screen in that state, for screenshots
    float shot_scale = 1;   // --scale: the Windows display scale a screenshot is drawn for (1.25 = 125 %)   // --smoke N: the real window path, never shown, N frames, then exit
    Screen page = S_START;
    int section = 0, sw = 1280, sh = 720;
    for (int i = 1; i < argc; i++) {
        std::wstring a = argv[i];
        bool more = i + 1 < argc;
        if (a == L"--dir" && more) { dir = argv[++i]; dir_given = true; }
        else if (a == L"--screenshot" && more) shot = argv[++i];
        else if (a == L"--page" && more) {
            std::wstring name = argv[++i];
            page = name == L"settings" ? S_SETTINGS : name == L"setup" ? S_SETUP : S_START;
        }
        else if (a == L"--base" && more) g_pick[0].path = argv[++i];
        else if (a == L"--update" && more) g_pick[1].path = argv[++i];
        else if (a == L"--keys" && more) g_pick[2].path = argv[++i];
        else if (a == L"--dlc" && more) g_dlc = argv[++i];
        else if (a == L"--modzip" && more) g_mods.zip = argv[++i];
        else if (a == L"--ooz") g_su_ooz = true;
        else if (a == L"--autosetup") g_autosetup = true;
        else if (a == L"--demo" && more) demo = argv[++i];
        else if (a == L"--section" && more) section = std::max(0, std::min(P_COUNT - 1, _wtoi(argv[++i])));
        else if (a == L"--size" && more) swscanf(argv[++i], L"%dx%d", &sw, &sh);
        else if (a == L"--set" && more) sets.push_back(narrow(argv[++i]));
        else if (a == L"--headless" && more) headless = argv[++i];
        else if (a == L"--script" && more) script = argv[++i];
        else if (a == L"--result" && more) result = argv[++i];
        else if (a == L"--scale" && more) shot_scale = std::max(0.5f, std::min(3.0f, (float)_wtof(argv[++i])));
        else if (a == L"--pos" && more) swscanf(argv[++i], L"%d,%d", &pos_x, &pos_y);
        else if (a == L"--smoke" && more) smoke = std::max(1, _wtoi(argv[++i]));
    }
    g_root = exe_dir();
    apply_lang();   // no lumen.ini read yet: the Windows language
    check_all();   // files named on the command line (--base, --update, --keys)
    if (FILE *vf = _wfopen((g_root + L"\\VERSION").c_str(), L"rb")) {   // the release's version, e.g. 0.3.13
        char v[32] = {};
        size_t n = fread(v, 1, sizeof v - 1, vf);
        fclose(vf);
        std::string ver(v, n);
        while (!ver.empty() && (ver.back() == '\n' || ver.back() == '\r' || ver.back() == ' ')) ver.pop_back();
        if (!ver.empty() && ver.size() < 32) g_release = ver;
    }
    if (argc > 1 && std::wstring(argv[1]) == L"--prepare") {
        int code = run_prepare(argc, argv);
        LocalFree(argv);
        return code;
    }
    LocalFree(argv);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    // The game folder: the one the setup built (build\lumen-prepare, beside this launcher), once the setup has marked it
    // ready (.lumen-ready is written last and removed when a setup starts, so a stopped setup never counts).
    std::wstring game_dir = dir;
    if (!dir_given && file_exists(dir + L"\\build\\lumen-prepare\\.lumen-ready")) game_dir = dir + L"\\build\\lumen-prepare";
    g_game.dir = game_dir;
    g_game.ini_path = ini_in(game_dir);
    load_model();
    for (const std::string &kv : sets) {   // as if changed in the settings screen
        size_t eq = kv.find('=');
        for (int i = 0; eq != std::string::npos && i < kItemCount; i++)
            if (kv.compare(0, eq, g_items[i].key) == 0 && g_items[i].kind != K_FIXED) g_items[i].value = kv.substr(eq + 1);
    }
    apply_lang();
    check_files();
    if (!headless.empty()) return run_headless(headless, result);
    if (!g_mods.zip.empty()) mods_picked(std::wstring(g_mods.zip));
    if (demo == L"running") g_su = SU_RUNNING, g_su_started = now_s() - 125, g_su_level = 4, g_su_n = 120, g_su_total = 342;
    if (demo == L"unpack") g_su = SU_RUNNING, g_su_started = now_s() - 40, g_su_level = 0, g_su_pct = 55;
    if (demo == L"failed") g_su = SU_FAILED, g_su_error = tr("В prod.keys не хватает нужных ключей. Снимите свежий prod.keys со своей консоли (прошивка не старее той, что нужна обновлению 2.0.2).",
                "prod.keys lacks the needed keys. Dump a fresh prod.keys from your console (firmware no older than update 2.0.2 requires).");
    if (demo == L"done") g_su = SU_DONE;
    if (demo.compare(0, 6, L"crash-") == 0) crash_demo(demo.substr(6));
    if (demo.compare(0, 7, L"update-") == 0) update_demo(demo.substr(7));
    else if (!shot.empty() || !script.empty()) update_news(true);   // a test leaves the file for the player
    if (!shot.empty()) return screenshot(shot, sw, sh, page, section, shot_scale);
    if (!script.empty())   // only on a folder named on the command line, so that a test never edits the player's own
        return dir_given ? run_script(script, result, sw, sh, page, section, shot_scale) : 6;
    if (update_in_progress()) {   // before the lock below: the updater's own launcher must find it free
        message_box(nullptr, tr(L"Сейчас ставится обновление. Лаунчер откроется сам, когда оно закончится.",
                L"An update is being installed. The launcher will open by itself when it is finished."), L"Lumen Recast",
                    MB_OK | MB_ICONINFORMATION);
        return 0;
    }
    void *instance = report::single_instance_lock();
    if (!instance) {
        message_box(nullptr, tr(L"Lumen Recast уже запущен.", L"Lumen Recast is already running."), L"Lumen Recast", MB_OK | MB_ICONINFORMATION);
        return 0;
    }
    report::log_line(g_game.dir, "launcher started");
    if (demo.empty()) update_news(smoke != 0);
    offer_stale_sessions(g_game.dir);

    typedef BOOL(WINAPI * SetCtx)(HANDLE);
    if (SetCtx f = (SetCtx)(void *)GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext"))
        f((HANDLE)-4);   // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
    WNDCLASSEXW wc = {sizeof wc, CS_CLASSDC, wnd_proc, 0, 0, inst, LoadIconW(inst, MAKEINTRESOURCEW(1)),
                      LoadCursorW(nullptr, IDC_ARROW), nullptr, nullptr, L"LumenRecastLauncher", nullptr};
    RegisterClassExW(&wc);
    HDC screen = GetDC(nullptr);
    float scale = GetDeviceCaps(screen, LOGPIXELSX) / 96.0f;
    ReleaseDC(nullptr, screen);
    RECT work;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int ww = std::min((int)(1280 * scale), (int)(work.right - work.left)),
        wh = std::min((int)(760 * scale), (int)(work.bottom - work.top));
    g_hwnd = CreateWindowW(wc.lpszClassName, L"Lumen Recast", WS_OVERLAPPEDWINDOW,
                           pos_x != INT_MIN ? pos_x : work.left + (work.right - work.left - ww) / 2,
                           pos_x != INT_MIN ? pos_y : work.top + (work.bottom - work.top - wh) / 2,
                           ww, wh, nullptr, nullptr, inst, nullptr);
    if (!make_device(g_hwnd)) {
        message_box(g_hwnd, tr(L"Не удалось запустить Direct3D 11.", L"Could not start Direct3D 11."), L"Lumen Recast", MB_ICONERROR);
        return 1;
    }
    load_background();
    if (!smoke) ShowWindow(g_hwnd, show);
    UpdateWindow(g_hwnd);
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    load_fonts(scale);
    set_style(scale);
    ImGui_ImplWin32_Init(g_hwnd);
    ImGui_ImplDX11_Init(g_dev, g_ctx);

    bool done = false;
    while (!done) {
        MSG msg;
        if (!smoke && !IsWindowVisible(g_hwnd)) WaitMessage();   // the game runs: sleep until it exits
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) done = true;
        }
        if (done) break;
        if (!smoke && (!IsWindowVisible(g_hwnd) || IsIconic(g_hwnd))) {
            Sleep(30);
            continue;
        }
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        frame(io.DisplaySize, scale);
        ImGui::Render();
        const float clear[4] = {0.05f, 0.06f, 0.09f, 1};
        g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
        g_ctx->ClearRenderTargetView(g_rtv, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        g_swap->Present(smoke ? 0 : 1, 0);
        if (smoke && --smoke == 0) done = true;
    }
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    DestroyWindow(g_hwnd);
    return 0;
}
