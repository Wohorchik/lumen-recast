// The launcher's model of the bind_ lines (lumen.ini [input]): the runtime's own tables and editing rules
// (runtime/input_map.c, linked into LumenRecast.exe), so the launcher writes exactly what the game's F1 Controls tab
// would. Window-system free: launcher-lumen/tests/test_input_bindings.cpp checks it on any OS.
#pragma once
#include <string>

extern "C" {
#include "input_map.h"
}

class IniFile;

struct BindModel {
    InputMap map;                        // what the rows show and edit
    std::string orig[ACTION_COUNT];      // input_map_line of the file's tables when loaded
};

// Builds the tables from the file's bind_ lines over the defaults, as the game does at start (input_map_configure).
void bind_load(BindModel *m, const IniFile &ini);
// The bind_ value the rows give action ("" at the defaults).
std::string bind_line(const BindModel &m, int action);
// An action's line differs from the one loaded.
bool bind_changed(const BindModel &m);
// Writes the lines that changed since bind_load into ini (a line at the defaults is commented out); other bind_
// lines, also ones the F1 menu wrote since, stay. Returns how many changed.
int bind_store(const BindModel &m, IniFile &ini);
// Every action back to the defaults (on screen; the file changes at save).
void bind_reset(BindModel *m);
// "bind_a": the ini key of action, as the runtime writes it.
std::string bind_ini_key(int action);
// Display names (Russian): the Switch action, a key or mouse button, a gamepad input by position.
const char *bind_action_label(int action);
std::string bind_key_label(int key);
const char *bind_pad_label(int pad);
// Stick directions and SHAKE take keys only.
inline bool bind_pad_allowed(int action) { return action < B_SL_LEFT; }
