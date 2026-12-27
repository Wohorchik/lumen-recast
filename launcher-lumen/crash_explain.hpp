// Why the game ended, in the player's words: a heading and what to do, from the session's status.json (report.hpp),
// the last "FATAL:" line of the game's log and the exit code. Pure and header-only; tested by tests/test_crash_explain.cpp.
// The kinds, and the sorting of messages into them, follow crash_explain.c of totk-pc-recomp (63521114, c0449444;
// MIT), rewritten for this runtime's messages.
#pragma once

#include <cctype>
#include <string>

namespace explain {

enum Kind {
    NONE,          // a normal end: no window
    INTERNAL,      // a fault of the port itself, or one nothing below recognises
    CUT_OFF,       // the game did not write its end: killed, the power went off
    HANG,
    DEVICE_LOST,
    VRAM,
    MEMORY,
    GPU_DRIVER,
    NO_VULKAN,
    GAME_FILES,
    SAVE_ACCESS,
    MISSING_DLL,
};

struct Ending {
    bool has_status = false;   // status.json was read
    std::string state;         // running, exited, crash, fatal, hang, device_lost
    std::string category;
    std::string module;        // the DLL of a crash outside lumen.exe
    std::string fatal_line;    // fatal_line() of the game's log, "" when there is none
    unsigned long exit_code = 0;
};

struct Text {
    const char *head;
    const char *advice;
};

inline std::string lower(std::string s) {
    for (char &c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

inline bool has(const std::string &hay, const char *needle) { return hay.find(needle) != std::string::npos; }

// The last "FATAL: " line of a log (rt_fatal and the crash handler write one), without the line end.
inline std::string fatal_line(const std::string &log) {
    size_t at = log.rfind("FATAL: ");
    if (at == std::string::npos) return "";
    size_t end = log.find_first_of("\r\n", at);
    return log.substr(at, end == std::string::npos ? std::string::npos : end - at);
}

inline bool gpu_driver(const std::string &module) {
    static const char *const names[] = {"nvoglv", "nvgpucomp", "nvwgf", "amdvlk", "amdxc", "atiumd", "atig6",
                                        "igvk",   "igc64",     "igd"};
    std::string m = lower(module);
    for (const char *n : names)
        if (m.compare(0, std::char_traits<char>::length(n), n) == 0) return true;
    return false;
}

inline Kind classify(const Ending &e) {
    if (!e.has_status) {
        // No status: the game never got as far as writing one, or reports were off.
        if (e.exit_code == 0) return NONE;
        if (e.exit_code == 0xC0000135ul || e.exit_code == 0xC0000139ul) return MISSING_DLL;   // DLL or entry point
        return INTERNAL;
    }
    if (e.state == "exited") return NONE;
    if (e.state == "hang") return HANG;
    if (e.state == "running") return CUT_OFF;

    std::string line = lower(e.fatal_line);
    if (e.state == "device_lost" || e.category == "DEVICE_LOST") return DEVICE_LOST;
    // The save messages first: they speak of commits and folders, which are not memory.
    if (has(line, "fs: ") && (has(line, "save") || has(line, "cannot create directory"))) return SAVE_ACCESS;
    if (has(line, "loader: cannot read") || has(line, "has sha-256") || has(line, "is not an nso") ||
        has(line, "data is corrupt") || has(line, "romfs") || has(line, "generated c and game files differ"))
        return GAME_FILES;
    // VkResult in brackets: -4 device lost, -2 out of device memory, -1 out of host memory.
    if (has(line, "device lost") || has(line, "(-4)")) return DEVICE_LOST;
    if (has(line, "vk: ") && has(line, "(-2)")) return VRAM;
    if (e.category == "OUT_OF_MEMORY" || (has(line, "vk: ") && has(line, "(-1)"))) return MEMORY;
    if (gpu_driver(e.module)) return GPU_DRIVER;
    if (has(line, "no usable vulkan device") || has(line, "no vulkan surface") || has(line, "window creation failed"))
        return NO_VULKAN;
    return INTERNAL;
}

inline Text text(Kind k) {
    switch (k) {
    case CUT_OFF:
        return {"Игра закрылась без объяснения",
                "Она не успела записать причину: так бывает, когда процесс сняли в диспетчере задач, компьютер "
                "выключился или Windows сама закрыла игру."};
    case HANG:
        return {"Игра зависла",
                "Кадры перестали выходить, и игру закрыли. Если это повторяется на одном и том же месте, соберите "
                "отчёт и напишите, что вы делали."};
    case DEVICE_LOST:
        return {"Видеокарта перестала отвечать",
                "Обновите драйвер видеокарты. Если стоит разгон, уберите его. Помогает и снижение разрешения или "
                "отключение DLSS."};
    case VRAM:
        return {"Не хватило видеопамяти",
                "Закройте программы, которые занимают видеокарту, или снизьте разрешение в настройках перед игрой."};
    case MEMORY:
        return {"Не хватило оперативной памяти",
                "Закройте лишние программы и проверьте, что файл подкачки Windows включён и на диске есть место."};
    case GPU_DRIVER:
        return {"Сбой в драйвере видеокарты",
                "Обновите драйвер видеокарты. Отключите оверлеи и программы, которые встраиваются в игры."};
    case NO_VULKAN:
        return {"Не удалось запустить Vulkan",
                "Обновите драйвер видеокарты. Нужна видеокарта с поддержкой Vulkan."};
    case GAME_FILES:
        return {"Не читаются файлы игры",
                "Файлы игры повреждены, перемещены или не той версии. Нажмите «Установить заново» и соберите "
                "игру ещё раз. Сохранения останутся."};
    case SAVE_ACCESS:
        return {"Нет доступа к сохранениям",
                "Игра не смогла прочитать или записать сохранение. Проверьте, есть ли место на диске и не держит ли "
                "папку profile антивирус или другая программа. Ничего из неё не удаляйте."};
    case MISSING_DLL:
        return {"Не хватает файлов программы",
                "Windows не нашла нужную библиотеку рядом с игрой. Проверьте, не удалил ли её антивирус, и "
                "установите игру заново. Сохранения останутся."};
    case INTERNAL:
    case NONE:
        break;
    }
    return {"Игра завершилась с ошибкой",
            "Это похоже на ошибку самого порта. Соберите отчёт и напишите, что вы делали перед вылетом. Если стоят "
            "моды, отключите их и проверьте, повторится ли сбой."};
}

}  // namespace explain
