// The gamepad for the launcher's remapping rows: SDL3.dll loaded at run time (LoadLibrary), gamepad subsystem only, no
// SDL window. Without the DLL or a pad the rows still remap keys and mouse buttons; the gamepad column says why it is off.
// UI thread only.
#pragma once
#include <cstdint>
#include <string>

extern "C" {
#include "input_map.h"
}

struct PadView {
    bool sdl = false;              // SDL3.dll loaded and its gamepad subsystem started
    bool connected = false;        // a pad is open
    std::string name;              // its name as SDL reports it
    bool east_a = false;           // its east face button is labelled A (a Nintendo layout pad)
    uint8_t down[PAD_COUNT] = {};  // PAD_* held by position, triggers past half
};

// Loads SDL3.dll from the first of dirs that has it (then the normal search) and starts the gamepad subsystem; once.
// false with *why when it cannot.
bool padcap_start(const std::wstring *dirs, int n, std::string *why);
// Opens the first gamepad when none is open, drops one that went away, reads it. Cheap: once per frame.
void padcap_poll(PadView *v);
void padcap_stop();
