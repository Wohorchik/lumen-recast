// Checks crash_explain.hpp: which endings open the crash window and which reason it names. Portable; build and run
// from launcher-lumen/:  c++ -std=c++17 -Wall tests/test_crash_explain.cpp -o test_crash_explain && ./test_crash_explain
#include <cstdio>
#include <string>

#include "../crash_explain.hpp"

using namespace explain;

static int fails;

static void is(Kind want, const Ending &e, const char *what) {
    Kind got = classify(e);
    if (got != want) {
        printf("FAIL: %s (kind %d, expected %d)\n", what, (int)got, (int)want);
        fails++;
    } else printf("ok:   %s\n", what);
}

static Ending ended(const char *state, const char *category = "", const char *line = "", const char *module = "") {
    Ending e;
    e.has_status = true;
    e.state = state;
    e.category = category;
    e.fatal_line = line;
    e.module = module;
    e.exit_code = 70;
    return e;
}

static Ending no_status(unsigned long code) {
    Ending e;
    e.exit_code = code;
    return e;
}

int main() {
    is(NONE, ended("exited"), "a clean exit opens no window");
    is(NONE, no_status(0), "no status and code 0 opens no window");
    is(MISSING_DLL, no_status(0xC0000135ul), "a missing DLL has no status");
    is(INTERNAL, no_status(3), "no status and another code is still reported");
    is(CUT_OFF, ended("running"), "a status left at running");
    is(HANG, ended("hang"), "closed while hung");
    is(DEVICE_LOST, ended("device_lost", "DEVICE_LOST"), "device lost by state");
    is(DEVICE_LOST, ended("fatal", "FATAL", "FATAL: vk: upload fence wait failed (-4; device lost?)"),
       "device lost by the message");
    is(VRAM, ended("fatal", "FATAL", "FATAL: vk: staging buffer of 4096 bytes failed (-2)"), "out of device memory");
    is(MEMORY, ended("fatal", "OUT_OF_MEMORY", "FATAL: vk: out of memory for a texture"), "out of memory");
    is(MEMORY, ended("fatal", "FATAL", "FATAL: vk: transient buffer of 64 bytes failed (-1)"), "out of host memory");
    is(SAVE_ACCESS, ended("fatal", "OUT_OF_MEMORY", "FATAL: fs: cannot complete an interrupted save commit"),
       "a save commit is not memory");
    is(SAVE_ACCESS, ended("fatal", "FATAL", "FATAL: fs: cannot create directory D:/x"), "a folder the game cannot make");
    is(GAME_FILES, ended("fatal", "FATAL", "FATAL: loader: main has SHA-256 ab, expected cd"), "another main");
    is(GAME_FILES, ended("fatal", "FATAL", "FATAL: RomFS read failure"), "RomFS");
    is(FILE_BUSY, ended("fatal", "FATAL", "FATAL: RomFS overlay D:/mods/a/romfs/x.bin cannot be opened: another program may hold it (close that and restart the game)"),
       "a mod's file another program holds is not a damaged game");
    Ending ini = no_status(70);
    ini.fatal_line = "FATAL: cfg: cannot read the settings file D:/lumen.ini: another program may hold it (close that and start the game again)";
    is(FILE_BUSY, ini, "a held lumen.ini, before there is a status");
    is(SAVE_ACCESS, ended("fatal", "FATAL", "FATAL: fs: cannot read D:/save/1/main (another program may hold it); the save itself is unchanged. Close the program"),
       "a held save file is still about the saves");
    is(GPU_DRIVER, ended("crash", "ACCESS_VIOLATION", "", "nvoglv64.dll"), "a fault in the NVIDIA driver");
    is(GPU_DRIVER, ended("crash", "ACCESS_VIOLATION", "", "AMDVLK64.dll"), "a fault in the AMD driver, any case");
    is(INTERNAL, ended("crash", "ACCESS_VIOLATION", "", ""), "a fault in the port");
    is(INTERNAL, ended("crash", "ACCESS_VIOLATION", "", "SDL3.dll"), "a fault in another DLL");
    is(NO_VULKAN, ended("fatal", "FATAL", "FATAL: gfx: no usable Vulkan device (see the vk: lines above)"), "no Vulkan");
    is(INTERNAL, ended("fatal", "FATAL", "FATAL: vk: cannot start the present thread"), "another vk fatal is not guessed");

    if (fatal_line("a\nFATAL: one\nb\nFATAL: two (-2)\r\nc\n") != "FATAL: two (-2)") printf("FAIL: the last FATAL line\n"), fails++;
    if (!fatal_line("nothing here\n").empty()) printf("FAIL: a log without FATAL\n"), fails++;
    for (int k = NONE; k <= FILE_BUSY; k++)
        if (!text((Kind)k).head[0] || !text((Kind)k).advice[0]) printf("FAIL: kind %d has no text\n", k), fails++;

    printf("%s\n", fails ? "FAILED" : "all passed");
    return fails ? 1 : 0;
}
