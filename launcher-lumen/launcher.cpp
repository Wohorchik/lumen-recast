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
//   --page start|settings, --section <0-6>, --size <W>x<H>, --scale <1.25>   what the screenshot shows
//   --set key=value       change a setting as the settings screen would (repeatable; for tests)
//   --headless save|play  press Save or Play without a window; --result <file> gets one line per step
//   --smoke <N>           run the windowed path (Win32 + swap chain) for N frames without showing the window
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <shellapi.h>
#include <shobjidl.h>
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
#include "ini.h"
#include "slots/slots.hpp"
#include "slots/auto_res.hpp"

#include <filesystem>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

static const char *const kVersion = "версия 0.1 · игра 2.0.2";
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

enum Kind { K_BOOL, K_CHOICE, K_INT, K_FLOAT, K_PATH, K_FIXED };
struct Choice {
    const char *value, *label;
};

enum Page { P_MAIN, P_GFX, P_LANG, P_INPUT, P_AUDIO, P_PATHS, P_FIXES, P_COUNT };
static const char *const kPageNames[P_COUNT] = {"Основное", "Графика",        "Язык",       "Управление",
                                                 "Звук",     "Пути и профиль", "Исправления"};

static const Choice kRes[] = {{"", "Авто"},
                              {"1280x720", "1280 × 720"},
                              {"1600x900", "1600 × 900"},
                              {"1920x1080", "1920 × 1080"},
                              {"2560x1440", "2560 × 1440"},
                              {"3840x2160", "3840 × 2160"}};
static const Choice kFps[] = {{"30", "30"}, {"60", "60"}};
static const Choice kScene[] = {{"off", "Выкл"}, {"fsr3", "FSR 3"}};
static const Choice kDlss[] = {{"dlaa", "DLAA (рекомендуется)"},
                               {"quality", "DLSS Качество"},
                               {"balanced", "DLSS Баланс"},
                               {"performance", "DLSS Производительность"}};
static const Choice kPresent[] = {{"mailbox", "Mailbox (по умолчанию)"},
                                  {"fifo", "VSync (fifo)"},
                                  {"immediate", "Без синхронизации (разрывы)"}};
static const Choice kOverlay[] = {{"off", "Выключен"}, {"fps", "Кадры/с"}, {"full", "Подробно"}};
static const Choice kMenuLang[] = {{"", "Как в Windows"}, {"ru", "Русский"}, {"en", "English"}};
static const Choice kPrompts[] = {{"nintendo", "Nintendo (как в игре)"},
                                  {"xbox", "Xbox"},
                                  {"ps", "PlayStation"},
                                  {"pc", "Клавиатура и мышь"}};
static const Choice kChannels[] = {{"stereo", "Стерео"}, {"5.1", "5.1"}, {"auto", "Как в Windows"}};

#define CH(a) a, (int)(sizeof a / sizeof *a)

struct Item {
    const char *key, *section;
    Page page;
    Kind kind;
    const char *label, *hint;
    const Choice *choices;
    int n_choices;
    float lo, hi;
    const char *def;      // the runtime's default when the key is unset (cfg.c table)
    std::string loaded;   // value in lumen.ini when read ("" unset)
    std::string value;    // value in the UI ("" unset)
    char buf[1024];       // K_PATH edit buffer
};

static Item g_items[] = {
    {"output_res", "display", P_MAIN, K_CHOICE, "Размер окна",
     "Авто — по размеру экрана. На чёткость 3D не влияет.", CH(kRes), 0, 0, ""},
    {"fullscreen", "display", P_MAIN, K_BOOL, "Полный экран", "F11 в игре тоже переключает.", nullptr, 0, 0, 0, "0"},
    {"fps_limit", "frame rate", P_MAIN, K_CHOICE, "Лимит кадров", "Выше 60 эта игра не работает.",
     CH(kFps), 0, 0, "60"},
    {"vk_present", "display", P_MAIN, K_CHOICE, "Вывод кадров", "VSync убирает разрывы кадра.",
     CH(kPresent), 0, 0, "mailbox"},
    {"dlaa", "display", P_GFX, K_BOOL, "DLAA (сглаживание NVIDIA)",
     "Видеокарты RTX и nvngx_dlss.dll рядом с игрой.", nullptr, 0, 0, 0, "0"},
    {"dlss", "display", P_GFX, K_CHOICE, "Режим DLSS", "Разрешение 3D от режима пока не меняется. Нужен включённый DLAA.",
     CH(kDlss), 0, 0, "dlaa"},
    {"scene_upscaler", "display", P_GFX, K_CHOICE, "Масштабирование FSR", "Выкл — без FSR. FSR 3 — апскейлер сцены.",
     CH(kScene), 0, 0, "off"},
    {"fxaa", "display", P_GFX, K_BOOL, "Сглаживание игры (FXAA)", "С DLAA не нужно.", nullptr, 0, 0, 0,
     "1"},
    {"perf_overlay", "display", P_GFX, K_CHOICE, "Счётчик кадров", "F10 в игре переключает.",
     CH(kOverlay), 0, 0, "off"},
    {"menu_lang", "language", P_LANG, K_CHOICE, "Язык меню настроек (F1)", "Текст самой игры не меняет.",
     CH(kMenuLang), 0, 0, ""},
    {"mouse_sens", "input", P_INPUT, K_FLOAT, "Чувствительность мыши", "0 выключает камеру мышью.", nullptr, 0, 0, 10,
     "1"},
    {"prompts", "input", P_INPUT, K_CHOICE, "Значки подсказок",
     "Для клавиатуры — «Клавиатура и мышь». При запуске.", CH(kPrompts), 0, 0, "nintendo"},
    {"volume", "audio", P_AUDIO, K_INT, "Громкость", "Поверх громкости игры.", nullptr, 0, 0, 100, "100"},
    {"audio_channels", "audio", P_AUDIO, K_CHOICE, "Каналы", "Применяется при запуске.", CH(kChannels), 0, 0,
     "stereo"},
    {"exefs", "files", P_PATHS, K_PATH, "Папка exefs", "Пусто — рядом с игрой. Нужен main.npdm.", nullptr,
     0, 0, 0, ""},
    {"romfs", "files", P_PATHS, K_PATH, "Папка romfs", "Пусто — рядом с игрой. Нужен romfs.bin.", nullptr,
     0, 0, 0, ""},
    {"shared_fonts", "files", P_PATHS, K_PATH, "Системные шрифты",
     "Пусто — shared-fonts рядом с игрой.", nullptr, 0, 0, 0, ""},
    {"profile_dir", "files", P_PATHS, K_PATH, "Папка профиля и сохранений",
     "Другая папка — другие сохранения.", nullptr, 0, 0, 0, ""},
    {"gpu", "z-a", P_FIXES, K_FIXED, "Видеовывод", "Для Z-A всегда Vulkan.", nullptr, 0, 0, 0, "vulkan"},
    {"depth_only", "z-a", P_FIXES, K_FIXED, "Проходы глубины и теней",
     "Без них пропадают тени и стены.", nullptr, 0, 0, 0, "1"},
};
static const int kItemCount = (int)(sizeof g_items / sizeof *g_items);

static std::string eff(const Item &it) { return it.value.empty() ? it.def : it.value; }

// ---------------------------------------------------------------------------------------------------- game folder

struct Game {
    std::wstring dir, ini_path;
    IniFile ini;
    bool ini_ok = true;
    std::vector<std::string> problems;   // missing files, in Russian, empty when ready
    bool has_dlss = false;
};
static Game g_game;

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

static void check_files() {
    Game &g = g_game;
    g.problems.clear();
    if (!g.ini_ok) g.problems.push_back("lumen.ini не читается (занят или нет прав)");
    if (!file_exists(game_exe_in(g.dir))) g.problems.push_back("нет lumen.exe в папке лаунчера");
    if (!file_exists(path_setting("exefs", L"exefs") + L"\\main.npdm")) g.problems.push_back("нет exefs\\main.npdm");
    if (!file_exists(path_setting("romfs", L"romfs") + L"\\romfs.bin")) g.problems.push_back("нет romfs\\romfs.bin");
    if (!file_exists(path_setting("romfs_index", L"romfs-index.bin"))) g.problems.push_back("нет romfs-index.bin");
    if (!file_exists(fonts_dir() + kFontProbe)) g.problems.push_back("нет системных шрифтов (0-standard.bfttf)");
    g.has_dlss = file_exists(g.dir + L"\\nvngx_dlss.dll");
}

static bool legacy_xbox_prompts() {
    std::string layout;
    return g_game.ini.get("pad_layout", &layout) && !_stricmp(layout.c_str(), "xbox_prompts");
}

static void load_model() {
    g_game.ini_ok = g_game.ini.load(g_game.ini_path);
    for (int i = 0; i < kItemCount; i++) {
        Item &it = g_items[i];
        std::string v;
        it.loaded = g_game.ini.get(it.key, &v) ? v : "";
        it.value = it.kind == K_FIXED ? it.def : it.loaded;
        snprintf(it.buf, sizeof it.buf, "%s", it.value.c_str());
    }
    // 0.1.9's pad_layout = xbox_prompts is read by the runtime as prompts = xbox (cfg.c migrate): show it as the
    // file's value, so nothing reads as unsaved; save_model rewrites pad_layout when prompts changes.
    for (int i = 0; i < kItemCount; i++)
        if (!strcmp(g_items[i].key, "prompts") && g_items[i].loaded.empty() && legacy_xbox_prompts())
            g_items[i].loaded = g_items[i].value = "xbox";
    // Z-A runs at 30 or 60: another rate in the file (display, 120) gives 60, shown so and left as written.
    for (int i = 0; i < kItemCount; i++)
        if (!strcmp(g_items[i].key, "fps_limit") && !g_items[i].loaded.empty() && g_items[i].loaded != "30")
            g_items[i].loaded = g_items[i].value = "60";
    // «Авто» is kept as a marker (output_res_auto = 1) next to the size the launcher wrote at the last start.
    std::string auto_mark;
    if (g_game.ini.get("output_res_auto", &auto_mark) && auto_mark == "1") {
        for (int i = 0; i < kItemCount; i++)
            if (!strcmp(g_items[i].key, "output_res")) g_items[i].loaded = g_items[i].value = "";
        for (int i = 0; i < kItemCount; i++)
            if (!strcmp(g_items[i].key, "output_res")) snprintf(g_items[i].buf, sizeof g_items[i].buf, "%s", "");
    }
    check_files();
}

// Writes the UI values to lumen.ini: only keys that changed, plus the keys Z-A needs to start. The file is read again
// first, so lines the F1 menu wrote while the launcher was open are kept; a file that cannot be read is not written.
static bool save_model(std::string *err) {
    IniFile fresh;
    if (!fresh.load(g_game.ini_path)) {
        g_game.ini_ok = false;
        check_files();
        *err = "Не удалось прочитать " + narrow(g_game.ini_path) +
               ". Сохранение отменено, чтобы не стереть ваши настройки. Закройте программу, которая держит файл, "
               "или проверьте права.";
        return false;
    }
    g_game.ini = fresh;
    g_game.ini_ok = true;
    IniFile &ini = g_game.ini;
    for (int i = 0; i < kItemCount; i++) {
        Item &it = g_items[i];
        if (it.kind == K_FIXED) {
            ini.set(it.key, it.def, it.section);   // a no-op when the file already has it
            continue;
        }
        if (it.value == it.loaded) continue;
        if (!strcmp(it.key, "prompts") && legacy_xbox_prompts())
            ini.set("pad_layout", "nintendo", "input");   // what cfg.c migrate reads it as; else reset keeps Xbox
        if (it.value.empty()) ini.unset(it.key);
        else ini.set(it.key, it.value, it.section);
        if (!strcmp(it.key, "fps_limit") && (it.value == "30" || it.value == "60"))   // exact caps need FPS60 to match
            ini.set("fps60", it.value == "60" ? "1" : "0", "frame rate");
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
    // The shader translator the runtime runs (gfx_shader.c): the copy next to LumenRecast.exe. Without the copy the key is
    // removed, so the runtime falls back to its own search instead of a stale path.
    std::wstring xlate_exe = g_game.dir + L"\\totk_xlate.exe";
    if (file_exists(xlate_exe)) ini.set("xlate", narrow(xlate_exe), "z-a");
    else ini.unset("xlate");
    if (fallback_fonts_needed())
        ini.set("shared_fonts", "shared-fonts-fallback", "files");   // run.bat's choice, relative to the game folder
    if (!ini.dirty()) {
        load_model();   // nothing to write, but the F1 menu may have changed the file: show what it holds
        return true;
    }
    if (!ini.save(g_game.ini_path)) {
        *err = "Не удалось записать " + narrow(g_game.ini_path) + ". Изменения остались в окне: снимите защиту с "
               "файла и нажмите «Сохранить» ещё раз.";
        g_game.ini.load(g_game.ini_path);   // the file as it is; the values on screen stay unsaved
        check_files();
        return false;
    }
    load_model();
    return true;
}

// ---------------------------------------------------------------------------------------------------- starting the game

struct Run {
    HANDLE job = nullptr, process = nullptr;
    bool in_job = false;   // the game was placed in the job, so its children are counted too
    bool running = false, finished = false;
    DWORD code = 0;
    std::wstring log;
};
static Run g_run;
static HWND g_hwnd;

// Waits for lumen.exe and, when it is in the job, for every process it started: a restart from the F1 menu starts a
// new lumen.exe from the old one (gfx_present.c gfx_window_closed). Without the job only the first process is waited for.
static void wait_all() {
    WaitForSingleObject(g_run.process, INFINITE);
    GetExitCodeProcess(g_run.process, &g_run.code);
    while (g_run.in_job) {
        JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info = {};
        if (!QueryInformationJobObject(g_run.job, JobObjectBasicAccountingInformation, &info, sizeof info, nullptr) ||
            info.ActiveProcesses == 0)
            break;
        Sleep(500);
    }
}

static DWORD WINAPI wait_game(void *) {
    wait_all();
    PostMessageW(g_hwnd, WM_APP_GAME_EXIT, 0, 0);
    return 0;
}

static void note_running_slot();
static std::string stamp_now();
// The setup compiles the game for x86-64-v3; without these instructions lumen.exe ends with no message at all.
static bool cpu_runs_game() {
    __builtin_cpu_init();
    return __builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma") && __builtin_cpu_supports("bmi2");
}
static const char *kNoCpu =
    "Процессор не поддерживает AVX2, FMA и BMI2 (нужен x86-64-v3). Игра на этом компьютере не запустится.";

static bool launch_game(std::string *err) {
    Game &g = g_game;
    if (!cpu_runs_game()) {
        *err = kNoCpu;
        return false;
    }
    note_running_slot();
    // «Авто»: the size comes from the primary monitor at each start and is written to lumen.ini (auto_res.hpp).
    for (int i = 0; i < kItemCount && g.ini_ok; i++) {
        if (strcmp(g_items[i].key, "output_res") || !g_items[i].value.empty()) continue;
        std::string layout;
        bool nintendo = !(g.ini.get("prompts", &layout) && layout == "xbox");
        Size sz = auto_output_res(GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN), nintendo, 1440);
        std::string v = std::to_string(sz.w) + "x" + std::to_string(sz.h);
        g.ini.set("output_res", v, "display");
        g.ini.set("window_size", v, "display");
        g.ini.set("output_res_auto", "1", "display");
        if (g.ini.dirty() && !g.ini.save(g.ini_path)) {
            *err = "Не удалось записать " + narrow(g.ini_path) + " с авто-размером окна. Снимите защиту с файла.";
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
        *err = "Не удалось создать папку профиля " + narrow(profile);
        return false;
    }
    // The saves are copied before this build touches them for the first time (backup.hpp).
    std::wstring used = set_profile.empty() ? profile : join(g.dir, widen(set_profile));
    WIN32_FILE_ATTRIBUTE_DATA info = {};
    GetFileAttributesExW(game_exe_in(g.dir).c_str(), GetFileExInfoStandard, &info);
    std::string build = std::to_string(info.nFileSizeLow) + " " + std::to_string(info.ftLastWriteTime.dwHighDateTime) +
                        " " + std::to_string(info.ftLastWriteTime.dwLowDateTime);
    std::filesystem::path made;
    std::string why;
    if (!backup_saves(used, build, stamp_now(), &made, &why)) {
        *err = "Не удалось сделать копию сохранений в " + narrow(used) +
               "\\backups. Закройте программы, которые могут держать файлы сохранений (антивирус, облачная "
               "синхронизация), и проверьте свободное место. Игра не запущена.";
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
        *err = "Не удалось создать лог " + narrow(g_run.log);
        return false;
    }
    // The environment without TOTK_* (lumen.ini is the one place the settings come from).
    std::vector<wchar_t> env;
    wchar_t *block = GetEnvironmentStringsW();
    for (wchar_t *p = block; *p; p += wcslen(p) + 1)
        if (_wcsnicmp(p, L"TOTK_", 5)) env.insert(env.end(), p, p + wcslen(p) + 1);
    FreeEnvironmentStringsW(block);
    // The bundled Python for the first-start shader preparation (runtime/boot.c prep_splash_start).
    std::wstring py = exe_dir() + L"\\python\\python.exe";
    if (file_exists(py)) {
        std::wstring py_var = L"LUMEN_PYTHON=" + py;
        env.insert(env.end(), py_var.begin(), py_var.end());
        env.push_back(0);
    }
    env.push_back(0);
    if (env.size() == 1) env.push_back(0);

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
        *err = "Не удалось запустить игру (ошибка " + std::to_string(GetLastError()) + ")";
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
    for (const wchar_t *n : names) {
        std::vector<unsigned char> px;
        UINT w, h;
        if (!file_exists(g_game.dir + L"\\" + n) || !image_load(g_game.dir + L"\\" + n, &px, &w, &h)) continue;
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

enum Screen { S_START, S_SETTINGS };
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
    return false;
}

static void play() {
    std::string err;
    if (!save_model(&err)) return say(err, true);
    if (!g_game.problems.empty()) return say("Игру нельзя запустить: не хватает файлов (см. список).", true);
    if (!launch_game(&err)) return say(err, true);
    say("Игра запущена. Лог: " + narrow(g_run.log), false);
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
    if (g_game.problems.empty()) pill("файлы игры найдены", C_OK, IM_COL32(32, 69, 47, 230));
    else pill("не хватает файлов", C_WARN, IM_COL32(74, 46, 26, 230));
    ImGui::SameLine();
    std::string dlaa = eff(g_items[4]) == "1" ? (g_game.has_dlss ? "DLAA включён" : "DLAA: нет nvngx_dlss.dll")
                                              : "DLAA выключен";
    pill(dlaa.c_str(), C_INK, IM_COL32(51, 57, 63, 230));
    if (g_run.finished) {
        ImGui::SameLine();
        std::string r = g_run.code == 0 ? "игра закрыта" : "игра завершилась с кодом " + std::to_string(g_run.code);
        pill(r.c_str(), g_run.code == 0 ? C_INK : C_WARN, IM_COL32(51, 57, 63, 230));
    }
    if (!g_game.problems.empty()) {   // one wrapped line, so the block stays under the picture's logo
        std::string all;
        for (const std::string &p : g_game.problems) all += (all.empty() ? "" : "; ") + p;
        ImGui::PushFont(f_small);
        ImGui::PushTextWrapPos(x + wrap);
        ImGui::PushStyleColor(ImGuiCol_Text, ImColor(C_WARN).Value);
        ImGui::TextWrapped("%s. Положите файлы в папку игры, см. README.md.", all.c_str());
        ImGui::PopStyleColor();
        ImGui::PopTextWrapPos();
        ImGui::PopFont();
    }
    if (g_run.finished && g_run.code != 0 && ImGui::SmallButton("Открыть лог"))
        ShellExecuteW(nullptr, L"open", g_run.log.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    ImGui::PushTextWrapPos(x + wrap);
    message_line();
    ImGui::PopTextWrapPos();
}

static void screen_start(ImVec2 size, float s) {
    ImDrawList *bg = ImGui::GetBackgroundDrawList();
    draw_background(bg, size, 0);
    // left shade under the text: dark at the edge, clear past the middle
    bg->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(size.x * 0.62f, size.y), IM_COL32(6, 8, 16, 225),
                                IM_COL32(6, 8, 16, 0), IM_COL32(6, 8, 16, 0), IM_COL32(6, 8, 16, 225));
    ImVec2 vs = f_small->CalcTextSizeA(f_small->FontSize, FLT_MAX, 0, kVersion);
    bg->AddText(f_small, f_small->FontSize, ImVec2(size.x - vs.x - 18 * s, 14 * s), IM_COL32(207, 200, 182, 255),
                kVersion);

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
    ImGui::TextUnformatted("Неофициальный PC-порт Pokémon Legends Z-A");
    ImGui::PopStyleColor();
    ImGui::Dummy(ImVec2(0, 10 * s));
    ImGui::BeginDisabled(g_run.running);
    if (button(g_run.running ? "Игра запущена" : "Играть", true, bw)) play();
    ImGui::EndDisabled();
    if (button("Настройки перед игрой", false, bw)) g_screen = S_SETTINGS;
    if (button("Выход", false, bw)) PostQuitMessage(0);
    ImGui::Dummy(ImVec2(0, 4 * s));
    start_status(left, 640 * s);
    ImGui::EndGroup();
}

// The start screen over the player's picture (launcher-bg.png): the key art carries the "LUMEN RECAST" logo in its lower
// middle, so there is no text title. Under the logo, centred: the subtitle, one wide "Играть", a smaller outlined
// "Настройки" below it and a quiet status line; the window's own close button is the way out. The block is placed by
// fractions of the picture's height, so it follows the picture's cover fit, and lifted when the window is short.
static void screen_start_art(ImVec2 size, float s) {
    ImDrawList *bg = ImGui::GetBackgroundDrawList();
    float k = std::max(size.x / g_bg_w, size.y / g_bg_h), top = (size.y - g_bg_h * k) * 0.5f, ih = g_bg_h * k;
    // A column anchored under the logo: the subtitle just below the logo's underline (about 0.75 of the picture's
    // height), then the buttons and the status. When the window is too short for it (a small window, 125-150 %
    // display scale), the whole column shrinks by one factor c instead of running onto the logo or off the bottom;
    // only below the smallest factor does it move up.
    float sub_px = f_body->FontSize, stat_px = f_status->FontSize;
    float sub_gap = 26 * s, play_h0 = 48 * s, gap0 = 10 * s, set_h0 = ImGui::GetFrameHeight(), st_gap0 = 14 * s;
    float msg = g_message.empty() ? 0 : (f_small->FontSize + ImGui::GetStyle().ItemSpacing.y) * 2;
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
    ImVec2 vs = f_small->CalcTextSizeA(f_small->FontSize, FLT_MAX, 0, kVersion);
    bg->AddText(f_small, f_small->FontSize, ImVec2(size.x - vs.x - 18 * s, size.y - vs.y - 12 * s),
                IM_COL32(170, 168, 160, 255), kVersion);

    const char *sub = "Неофициальный PC-порт Pokémon Legends Z-A";
    ImVec2 ts = f_body->CalcTextSizeA(sub_px * cf, FLT_MAX, 0, sub);
    bg->AddText(f_body, sub_px * cf, ImVec2((size.x - ts.x) * 0.5f, sub_y), IM_COL32(236, 232, 222, 255), sub);

    float by = sub_y + sub_px * cf + sub_gap * c, play_h = play_h0 * cf, play_w = std::min(340 * s * cf, size.x - 48 * s);
    float gap = gap0 * c, set_h = set_h0 * cf, set_w = std::min(200 * s * cf, play_w);
    ImGui::SetWindowFontScale(cf);

    // the one main action: wide, soft gold, dark text
    ImGui::SetCursorPos(ImVec2((size.x - play_w) * 0.5f, by));
    ImGui::BeginDisabled(g_run.running);
    ImGui::PushFont(f_button);
    if (button(g_run.running ? "Игра запущена" : "Играть", true, play_w, play_h)) play();
    ImGui::SetItemDefaultFocus();   // a gamepad's A starts the game without moving first
    ImGui::PopFont();
    ImGui::EndDisabled();

    // the secondary action: dark, with a thin see-through outline
    ImGui::SetCursorPos(ImVec2((size.x - set_w) * 0.5f, by + play_h + gap));
    if (button("Настройки", false, set_w, set_h)) g_screen = S_SETTINGS;
    ImGui::SetWindowFontScale(1);

    // one calm status line; the file details only when something is missing
    std::string st = g_game.problems.empty() ? "Готово к запуску" : "Не хватает:";
    for (size_t i = 0; i < g_game.problems.size(); i++) {   // each problem without its leading "нет "
        const std::string &p = g_game.problems[i];
        st += (i ? ", " : " ") + (p.compare(0, 7, "нет ") == 0 ? p.substr(7) : p);
    }
    if (eff(g_items[4]) == "1") st += g_game.has_dlss ? " · DLAA" : " · DLAA: нет nvngx_dlss.dll";
    if (g_run.finished)
        st += g_run.code == 0 ? " · игра закрыта" : " · игра завершилась с кодом " + std::to_string(g_run.code);
    ImU32 dot = g_game.problems.empty() && (!g_run.finished || g_run.code == 0) ? IM_COL32(126, 200, 150, 255) : C_WARN;
    float sy = by + play_h + gap + set_h + st_gap0 * c, r = 4 * s * cf;
    ImVec2 sts = f_status->CalcTextSizeA(stat_px * cf, FLT_MAX, 0, st.c_str());
    float sx = (size.x - (sts.x + r * 2 + 8 * s)) * 0.5f;
    bg->AddCircleFilled(ImVec2(sx + r, sy + sts.y * 0.5f), r, dot, 16);
    bg->AddText(f_status, stat_px * cf, ImVec2(sx + r * 2 + 8 * s, sy), IM_COL32(234, 230, 220, 255), st.c_str());
    float wrap = std::min(560 * s, size.x - 48 * s), wx = (size.x - wrap) * 0.5f;
    ImGui::SetCursorPos(ImVec2(wx, sy + sts.y + 6 * s));
    ImGui::BeginGroup();
    if (g_run.finished && g_run.code != 0 && ImGui::SmallButton("Открыть лог"))
        ShellExecuteW(nullptr, L"open", g_run.log.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    ImGui::PushTextWrapPos(wx + wrap);
    message_line();
    ImGui::PopTextWrapPos();
    ImGui::EndGroup();
}

static bool pick_folder(std::string *out) {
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

static void row_label(const Item &it) {
    ImGui::TextUnformatted(it.label);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() - ImGui::GetStyle().ItemSpacing.y * 0.7f);   // hint under its label
    ImGui::PushFont(f_small);
    ImGui::PushStyleColor(ImGuiCol_Text, ImColor(C_DIM).Value);
    ImGui::TextWrapped("%s", it.hint);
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
        if (ImGui::Checkbox(on ? "Включено" : "Выключено", &on)) it.value = on ? "1" : "0";
        ImGui::EndDisabled();
        if (dis) {
            ImGui::PushFont(f_small);
            ImGui::TextColored(ImColor(C_WARN).Value, "нет nvngx_dlss.dll рядом с игрой");
            ImGui::PopFont();
        }
        break;
    }
    case K_CHOICE: {
        const char *preview = cur.c_str();
        for (int i = 0; i < it.n_choices; i++)
            if (cur == it.choices[i].value) preview = it.choices[i].label;
        bool dis = !strcmp(it.key, "dlss") && !g_game.has_dlss;   // DLSS needs nvngx_dlss.dll beside the game
        ImGui::BeginDisabled(dis);
        if (ImGui::BeginCombo("##v", preview)) {
            for (int i = 0; i < it.n_choices; i++) {
                bool sel = cur == it.choices[i].value;
                if (ImGui::Selectable(it.choices[i].label, sel)) it.value = it.choices[i].value;
                if (sel) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        if (dis) {
            ImGui::PushFont(f_small);
            ImGui::TextColored(ImColor(C_WARN).Value, "нет nvngx_dlss.dll рядом с игрой");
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
        float browse = ImGui::CalcTextSize("Обзор…").x + ImGui::GetStyle().FramePadding.x * 2;
        ImGui::SetNextItemWidth(-browse - ImGui::GetStyle().ItemSpacing.x);
        if (ImGui::InputTextWithHint("##v", "по умолчанию", it.buf, sizeof it.buf)) it.value = it.buf;
        ImGui::SameLine();
        std::string picked;
        if (ImGui::Button("Обзор…") && pick_folder(&picked)) {
            it.value = picked;
            snprintf(it.buf, sizeof it.buf, "%s", picked.c_str());
        }
        if (!strcmp(it.key, "profile_dir") && it.value != it.loaded) {
            ImGui::PushFont(f_small);
            ImGui::TextColored(ImColor(C_WARN).Value, "Сохранения из старой папки будут не видны.");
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
}

static void leave_settings(bool save) {
    if (save) {
        std::string err;
        if (!save_model(&err)) return say(err, true);   // stay, with the changes still on screen
        say("Настройки сохранены", false);
    } else {
        load_model();   // drop what was not saved
        g_message.clear();
    }
    g_screen = S_START;
}

// The settings screen: nearly opaque panels over a dark picture, sections on the left (the active one with a gold bar),
// rows on the right, "Сохранить и назад" and "Отмена" at the bottom. Play stays on the start screen.
// ---------------------------------------------------------------------------------------------------- save slots
// A slot is a profile folder (slots/slots.hpp). The page keeps the list; "Сделать активным" writes the slot's folder into
// profile_dir, which Save then stores like any other setting. The running game's slot is noted at launch.
static SlotStore *g_slots;
static std::string g_slot_pick;        // id of the slot selected in the list
static char g_slot_name[64];           // name typed for create, rename, copy and (typed) delete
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

static SlotStore &slots_store() {
    if (!g_slots) {
        g_slots = new SlotStore(std::filesystem::path(g_game.dir) / L"saves",
                                [](const std::string &id) { return g_run.running && id == g_running_slot; });
        g_slots->load();
        std::filesystem::path prof = std::filesystem::path(g_game.dir) / L"profile";
        if (g_slots->slots().empty() && std::filesystem::is_directory(prof))
            g_slots->adopt_existing(prof, "Основной", stamp_now());   // the player's current save becomes slot 1
    }
    return *g_slots;
}

static void slot_say(const std::string &m, bool bad) {
    g_slot_msg = m;
    g_slot_msg_bad = bad;
}

static void slot_store_save() {
    SlotStore &st = slots_store();
    if (!st.save()) slot_say("Не удалось записать список слотов: " + st.last_error(), true);
}

// Note which slot the game starts with: the one whose folder is the profile the page would save.
static void note_running_slot() {
    g_running_slot.clear();
    Item *pi = profile_item();
    if (!pi || pi->value.empty()) return;
    for (const Slot &sl : slots_store().slots())
        if (sl.folder.u8string() == pi->value) g_running_slot = sl.id;
}

static void slots_block(float s) {
    SlotStore &st = slots_store();
    Item *pi = profile_item();
    ImGui::TextWrapped("Слоты: отдельные профили со своими сохранениями. Выберите слот и нажмите «Сделать активным».");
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
        ImGui::TextDisabled("Слотов пока нет. Введите название и нажмите «Новый слот».");
    }
    const Slot *pick = st.find(g_slot_pick);
    if (pick) {
        bool active = pi && pi->value == pick->folder.u8string();
        ImGui::TextDisabled("%s", active ? "Активный слот: этот" : "Этот слот не активен");
    }
    ImGui::SetNextItemWidth(360 * s);
    ImGui::InputText("Название", g_slot_name, sizeof g_slot_name);
    std::string name = g_slot_name;
    if (button("Сделать активным", true, 180 * s) && pick && pi) {
        pi->value = pick->folder.u8string();
        strncpy(pi->buf, pi->value.c_str(), sizeof pi->buf - 1);
        pi->buf[sizeof pi->buf - 1] = 0;
        slot_say("Слот «" + pick->name + "» выбран. Нажмите «Сохранить и назад».", false);
    }
    ImGui::SameLine();
    if (button("Новый слот", false, 140 * s)) {
        if (!valid_slot_name(name)) slot_say("Введите название слота (до 40 знаков, без табуляции).", true);
        else if (st.create(name)) { slot_store_save(); g_slot_pick = st.slots().back().id; slot_say("Слот «" + name + "» создан.", false); }
        else slot_say(st.last_error(), true);
    }
    ImGui::SameLine();
    if (button("Переименовать", false, 150 * s) && pick) {
        if (!st.rename(pick->id, name)) slot_say(st.last_error(), true);
        else { slot_store_save(); slot_say("Название изменено.", false); }
    }
    if (button("Копировать", false, 140 * s) && pick) {
        if (!valid_slot_name(name)) slot_say("Введите название для копии.", true);
        else if (!st.duplicate(pick->id, name)) slot_say(st.last_error(), true);
        else { slot_store_save(); slot_say("Слот скопирован.", false); }
    }
    ImGui::SameLine();
    if (button("Удалить", false, 120 * s) && pick) {
        if (!st.remove(pick->id, name, stamp_now())) slot_say(st.last_error(), true);
        else { slot_store_save(); g_slot_pick.clear(); slot_say("Слот удалён (папка в _deleted).", false); }
    }
    // Save files: open the folder, export to a folder the player picks, import from one (replaces the slot's save,
    // after a backup; the first click only arms it). Both need the game closed (checked in SlotStore).
    static bool import_armed = false;
    static std::string import_armed_for;
    if (import_armed && (!pick || import_armed_for != pick->id)) import_armed = false;
    ImGui::Dummy(ImVec2(0, 4 * s));
    if (button("Открыть папку", false, 160 * s) && pick) {
        ShellExecuteW(nullptr, L"open", widen(pick->folder.u8string()).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    ImGui::SameLine();
    if (button("Экспорт сохранения", false, 200 * s) && pick) {
        std::string dest;
        if (!pick_folder(&dest)) slot_say("Папка для экспорта не выбрана.", true);
        else if (!st.export_save(pick->id, std::filesystem::path(widen(dest)), stamp_now())) slot_say(st.last_error(), true);
        else slot_say("Сохранение скопировано в " + dest + ".", false);
    }
    ImGui::SameLine();
    if (button(import_armed ? "Нажмите ещё раз: заменить" : "Импорт сохранения", false, 260 * s) && pick) {
        if (!import_armed) {
            import_armed = true;
            import_armed_for = pick->id;
            slot_say("Текущее сохранение слота будет заменено (копия сохранится в backup). Нажмите ещё раз, чтобы выбрать папку.", true);
        } else {
            import_armed = false;
            std::string src;
            if (!pick_folder(&src)) slot_say("Папка для импорта не выбрана.", true);
            else if (!st.import_save(pick->id, std::filesystem::path(widen(src)), stamp_now())) slot_say(st.last_error(), true);
            else slot_say("Сохранение загружено в слот «" + pick->name + "». Прежнее сохранение в backup.", false);
        }
    }
    if (!g_slot_msg.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImColor(g_slot_msg_bad ? C_BAD : C_OK).Value);
        ImGui::TextWrapped("%s", g_slot_msg.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::Dummy(ImVec2(0, 8 * s));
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
    ImGui::TextUnformatted("Настройки");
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
        if (ImGui::Selectable(kPageNames[p], g_page == p, 0, ImVec2(side_w - 12 * s, 0))) g_page = p;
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
    if (g_page != P_FIXES) {   // a small text button at the right of the title
        const char *label = "Сбросить раздел";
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
    case P_GFX: page_note("FSR, цвет, HDR и тени меняются в игре: F1."); break;
    case P_LANG: page_note("Русский текст игры ставится модом."); break;
    case P_INPUT: page_note("Клавиши назначаются в игре: F1, «Управление»."); break;
    case P_PATHS: page_note("Относительный путь считается от папки игры."); break;
    case P_FIXES: page_note("Лаунчер записывает их при каждом сохранении."); break;
    default: break;
    }
    ImGui::EndChild();

    ImGui::SetCursorPos(ImVec2(x0, size.y - margin - bar_h + 14 * s));
    if (button("Сохранить и назад", true, 230 * s)) leave_settings(true);
    ImGui::SameLine();
    if (button("Отмена", false, 150 * s) || (ImGui::IsKeyPressed(ImGuiKey_Escape) && !ImGui::IsAnyItemActive()))
        leave_settings(false);
    ImGui::SameLine();
    if (unsaved()) ImGui::TextColored(ImColor(C_WARN).Value, "есть несохранённые изменения");
    else message_line();
}

static void frame(ImVec2 size, float s) {
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(size);
    ImGui::Begin("##root", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBackground |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
    static double next_check;
    if (g_screen == S_START && !g_run.running && ImGui::GetTime() >= next_check) {   // files may appear or go away
        check_files();
        next_check = ImGui::GetTime() + 2.0;
    }
    if (g_screen == S_START) g_bg ? screen_start_art(size, s) : screen_start(size, s);
    else screen_settings(size, s);
    ImGui::End();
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

static int screenshot(const std::wstring &out, int w, int h, Screen page, int section, float scale) {
    if (!make_device(nullptr)) return 2;
    load_background();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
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
    ID3D11Texture2D *rt = nullptr, *staging = nullptr;
    g_dev->CreateTexture2D(&d, nullptr, &rt);
    g_dev->CreateRenderTargetView(rt, nullptr, &g_rtv);
    d.BindFlags = 0;
    d.Usage = D3D11_USAGE_STAGING;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    g_dev->CreateTexture2D(&d, nullptr, &staging);
    for (int i = 0; i < 3; i++) {   // the first frames lay out windows and children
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
    g_ctx->CopyResource(staging, rt);
    D3D11_MAPPED_SUBRESOURCE map;
    int rc = 3;
    if (SUCCEEDED(g_ctx->Map(staging, 0, D3D11_MAP_READ, 0, &map))) {
        rc = png_save(out, (const unsigned char *)map.pData, w, h, map.RowPitch) ? 0 : 4;
        g_ctx->Unmap(staging, 0);
    }
    ImGui_ImplDX11_Shutdown();
    ImGui::DestroyContext();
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
        }
    }
    if (!result.empty()) {
        FILE *f = _wfopen(result.c_str(), L"wb");
        if (f) fwrite(out.data(), 1, out.size(), f), fclose(f);
    }
    return rc;
}

// --prepare: the headless setup of RecompLauncher's prepare step. Runs the bundled Python on installer\prepare_za.py
// with the same arguments and returns its exit code (0 ready, 1 missing, 2 not 2.0.2, 3 build failed, 4 extraction
// failed, 5 this PC or folder). The Python runs without a console window; its output goes to logs\prepare.log.
static int run_prepare(const std::wstring &dir, int argc, wchar_t **argv) {
    if (!cpu_runs_game()) {
        MessageBoxW(nullptr, widen(kNoCpu).c_str(), L"Lumen Recast", MB_OK | MB_ICONERROR);
        return 5;
    }
    std::wstring cmd = L"\"" + dir + L"\\python\\python.exe\" -X utf8 \"" + dir + L"\\installer\\prepare_za.py\" --root \"" +
                       dir + L"\"";
    for (int i = 2; i < argc; i++) cmd += L" \"" + std::wstring(argv[i]) + L"\"";
    // The Oodle decompressor for the shader warm-up is fetched from PyPI on the player's PC, with their yes (GPLv3;
    // the release does not carry it). Asked once: when ooz\ooz.pyd is already there, nothing is asked.
    if (!file_exists(dir + L"\\build\\lumen-prepare\\ooz\\ooz.pyd")) {
        int yes = MessageBoxW(nullptr,
            L"Для прогрева шейдеров нужен распаковщик ooz (лицензия GPLv3). Его скачают с официального PyPI "
            L"(pyooz 0.0.8), проверят контрольную сумму и положат в папку игры вместе с текстом лицензии. Скачать?",
            L"Lumen Recast", MB_YESNO | MB_ICONQUESTION);
        if (yes == IDYES) cmd += L" --ooz-consent";
    }
    // The setup writes why it stopped here (prepare_za.py fail); it has no window of its own.
    CreateDirectoryW((dir + L"\\logs").c_str(), nullptr);
    SECURITY_ATTRIBUTES inherit = {sizeof inherit, nullptr, TRUE};
    HANDLE log = CreateFileW((dir + L"\\logs\\prepare.log").c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherit,
                             CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (log == INVALID_HANDLE_VALUE) {
        MessageBoxW(nullptr,
            L"Нет прав на запись в папку Lumen Recast. Распакуйте её в обычную папку, не в Program Files.",
            L"Lumen Recast", MB_OK | MB_ICONERROR);
        return 5;
    }
    std::wstring why_file = dir + L"\\logs\\prepare-error.txt";
    DeleteFileW(why_file.c_str());
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(0);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = log;
    PROCESS_INFORMATION pi{};
    BOOL started = CreateProcessW(nullptr, buf.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, dir.c_str(),
                                  &si, &pi);
    CloseHandle(log);
    if (!started) return 1;   // the bundled Python did not start: exit code 1 (Lumen Recast could not start)
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (code) {
        std::string why;
        if (FILE *f = _wfopen(why_file.c_str(), L"rb")) {
            char text[4096];
            why.assign(text, fread(text, 1, sizeof text, f));
            fclose(f);
        }
        if (why.empty()) why = "Установка не удалась (код " + std::to_string(code) + ").";
        why += "\n\nПодробности: " + narrow(dir) + "\\logs\\prepare.log";
        MessageBoxW(nullptr, widen(why).c_str(), L"Lumen Recast", MB_OK | MB_ICONERROR);
    }
    return (int)code;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring dir = exe_dir(), shot, headless, result;
    bool dir_given = false;
    std::vector<std::string> sets;
    int smoke = 0;
    float shot_scale = 1;   // --scale: the Windows display scale a screenshot is drawn for (1.25 = 125 %)   // --smoke N: the real window path, never shown, N frames, then exit
    Screen page = S_START;
    int section = 0, sw = 1280, sh = 720;
    for (int i = 1; i < argc; i++) {
        std::wstring a = argv[i];
        bool more = i + 1 < argc;
        if (a == L"--dir" && more) { dir = argv[++i]; dir_given = true; }
        else if (a == L"--screenshot" && more) shot = argv[++i];
        else if (a == L"--page" && more) page = std::wstring(argv[++i]) == L"settings" ? S_SETTINGS : S_START;
        else if (a == L"--section" && more) section = std::max(0, std::min(P_COUNT - 1, _wtoi(argv[++i])));
        else if (a == L"--size" && more) swscanf(argv[++i], L"%dx%d", &sw, &sh);
        else if (a == L"--set" && more) sets.push_back(narrow(argv[++i]));
        else if (a == L"--headless" && more) headless = argv[++i];
        else if (a == L"--result" && more) result = argv[++i];
        else if (a == L"--scale" && more) shot_scale = std::max(0.5f, std::min(3.0f, (float)_wtof(argv[++i])));
        else if (a == L"--smoke" && more) smoke = std::max(1, _wtoi(argv[++i]));
    }
    if (argc > 1 && std::wstring(argv[1]) == L"--prepare") {
        int code = run_prepare(dir, argc, argv);
        LocalFree(argv);
        return code;
    }
    LocalFree(argv);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    // The game folder: the one --prepare built (build\lumen-prepare, beside this launcher) when it holds lumen.exe.
    std::wstring game_dir = dir;
    if (!dir_given && file_exists(game_exe_in(dir + L"\\build\\lumen-prepare"))) game_dir = dir + L"\\build\\lumen-prepare";
    g_game.dir = game_dir;
    g_game.ini_path = ini_in(game_dir);
    load_model();
    for (const std::string &kv : sets) {   // as if changed in the settings screen
        size_t eq = kv.find('=');
        for (int i = 0; eq != std::string::npos && i < kItemCount; i++)
            if (kv.compare(0, eq, g_items[i].key) == 0 && g_items[i].kind != K_FIXED) g_items[i].value = kv.substr(eq + 1);
    }
    if (!headless.empty()) return run_headless(headless, result);
    if (!shot.empty()) return screenshot(shot, sw, sh, page, section, shot_scale);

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
                           work.left + (work.right - work.left - ww) / 2, work.top + (work.bottom - work.top - wh) / 2,
                           ww, wh, nullptr, nullptr, inst, nullptr);
    if (!make_device(g_hwnd)) {
        MessageBoxW(g_hwnd, L"Не удалось запустить Direct3D 11.", L"Lumen Recast", MB_ICONERROR);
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
