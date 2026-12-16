// Checks the launcher's bind_ model (input_bindings.cpp over runtime/input_map.c) with IniFile: loading, editing,
// writing only what changed, keeping F1 lines and comments, reset, and that the lines read back the same.
// Build from launcher-lumen/ (input_map.c is C):
//   clang -c -I ../runtime ../runtime/input_map.c -o input_map.o
//   clang++ -std=c++17 -I ../runtime tests/test_input_bindings.cpp input_bindings.cpp ini.cpp input_map.o -o test_input_bindings
#include <cstdio>
#include <cstring>
#include <set>
#include <string>

#include "../ini.h"
#include "../input_bindings.hpp"

static int fails;
#define CHECK(c, what)                                                                                                 \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            printf("FAIL: %s\n", what);                                                                                \
            fails++;                                                                                                   \
        } else printf("ok:   %s\n", what);                                                                             \
    } while (0)

static bool same_tables(const InputMap &a, const InputMap &b) {
    for (int act = 0; act < ACTION_COUNT; act++) {
        uint8_t x[INPUT_BINDING_MAX], y[INPUT_BINDING_MAX];
        int n = input_map_keys_of(&a, act, x, INPUT_BINDING_MAX), m = input_map_keys_of(&b, act, y, INPUT_BINDING_MAX);
        if (n != m || memcmp(x, y, (size_t)n)) return false;
        for (int l = 0; l < PAD_LAYOUT_COUNT; l++) {
            n = input_map_pads_of(&a, act, l, x, INPUT_PAD_BINDING_MAX);
            m = input_map_pads_of(&b, act, l, y, INPUT_PAD_BINDING_MAX);
            if (n != m || memcmp(x, y, (size_t)n)) return false;
        }
    }
    return true;
}

int main() {
    // every action has a distinct ini key, the runtime's name in lower case
    std::set<std::string> keys;
    bool names_ok = true;
    for (int a = 0; a < ACTION_COUNT; a++) {
        std::string k = bind_ini_key(a);
        names_ok &= k.rfind("bind_", 0) == 0 && keys.insert(k).second && bind_action_label(a)[0];
    }
    CHECK(names_ok && (int)keys.size() == ACTION_COUNT && bind_ini_key(B_ZL) == "bind_zl" &&
              bind_ini_key(B_SL_UP) == "bind_lstick_up",
          "one ini key per action, as the runtime names them");
    CHECK(bind_pad_allowed(B_A) && bind_pad_allowed(B_DOWN) && !bind_pad_allowed(B_SL_UP) && !bind_pad_allowed(B_SHAKE),
          "stick directions and SHAKE are keyboard only");
    CHECK(bind_key_label(KEY_MOUSE_L) == "Левая кнопка мыши" && bind_key_label(KEY_Q) == "Q" &&
              bind_key_label(KEY_NUM_ADD) == "NUM_ADD" && std::string(bind_pad_label(PAD_EAST)).find("B") != std::string::npos,
          "labels for keys, mouse buttons and pad inputs");

    // a file without bind_ lines: the defaults, nothing to write
    const char *base = "\xEF\xBB\xBF# my settings\r\n[input]\r\nmouse_sens = 1.5\r\n\r\n[display]\r\nfullscreen = 1\r\n";
    IniFile f;
    f.parse(base);
    BindModel m;
    bind_load(&m, f);
    bool all_default = true;
    for (int a = 0; a < ACTION_COUNT; a++) all_default &= m.orig[a].empty();
    CHECK(all_default && !bind_changed(m), "no bind_ lines: defaults, unchanged");
    CHECK(bind_store(m, f) == 0 && !f.dirty() && f.text() == base, "unchanged model writes nothing");

    // a key moved by the rows: the two actions it touches get lines, nothing else changes
    int lost = input_map_set_key(&m.map, B_X, 0, KEY_E);
    CHECK(lost == B_A && bind_changed(m), "moving E to X takes it from A");
    CHECK(bind_store(m, f) == 2, "two lines written (X and A)");
    std::string v;
    CHECK(f.get("bind_x", &v) && v.find("key:e") != std::string::npos && f.get("bind_a", &v),
          "bind_x names E, bind_a is written");
    std::string text = f.text();
    CHECK(text.rfind("\xEF\xBB\xBF# my settings\r\n", 0) == 0 && text.find("mouse_sens = 1.5\r\n") != std::string::npos &&
              text.find("fullscreen = 1") != std::string::npos,
          "BOM, CRLF, comment and other settings stay");
    size_t input_at = text.find("[input]"), display_at = text.find("[display]"), bx = text.find("bind_x");
    CHECK(input_at < bx && bx < display_at, "the lines go into [input]");

    // read back: the same tables, nothing changed
    BindModel back;
    bind_load(&back, f);
    CHECK(same_tables(back.map, m.map) && !bind_changed(back), "the written lines read back the same tables");

    // a gamepad swap writes physical names, both layouts
    input_map_set_pad(&back.map, B_A, PAD_LAYOUT_XBOX, PAD_RPADDLE1);
    bind_store(back, f);
    CHECK(f.get("bind_a", &v) && v.find("pad:rpaddle1") != std::string::npos, "a paddle bound to A");
    BindModel pads;
    bind_load(&pads, f);
    uint8_t p[8];
    int np = input_map_pads_of(&pads.map, B_A, PAD_LAYOUT_NINTENDO, p, 8);
    CHECK(np == 1 && p[0] == PAD_RPADDLE1, "the paddle holds in the Nintendo layout too");

    // the F1 menu changed bind_y while the launcher was open: a save of other rows keeps it
    IniFile disk;
    disk.parse("[input]\nbind_y = key:k\n");
    BindModel open;
    bind_load(&open, disk);           // the launcher read the file before the F1 change below
    IniFile fresh;
    fresh.parse("[input]\nbind_y = key:k, pad:west\nbind_l = key:o\n");   // the file at save time
    input_map_set_key(&open.map, B_ZR, 1, KEY_J);
    CHECK(bind_store(open, fresh) == 1, "only the launcher's own change is written");
    CHECK(fresh.get("bind_y", &v) && v == "key:k, pad:west" && fresh.get("bind_l", &v) && v == "key:o" &&
              fresh.get("bind_zr", &v) && v.find("key:j") != std::string::npos,
          "lines the F1 menu wrote stay");

    // reset: lines at the defaults are commented out, the game reads its defaults again
    BindModel r;
    bind_load(&r, f);
    bind_reset(&r);
    int n = bind_store(r, f);
    CHECK(n >= 2 && !f.get("bind_a", &v) && !f.get("bind_x", &v), "reset comments the lines out");
    BindModel after;
    bind_load(&after, f);
    bool defaults = true;
    for (int a = 0; a < ACTION_COUNT; a++) defaults &= after.orig[a].empty();
    CHECK(defaults, "after reset the file gives the defaults");

    // a hand-written line with odd spacing and case, and an unknown entry: loaded as the game does, not rewritten
    IniFile hand;
    hand.parse("[input]\nBIND_B =  KEY:Q , bogus, pad:SOUTH\n");
    BindModel h;
    bind_load(&h, hand);
    uint8_t k[8];
    int nk = input_map_keys_of(&h.map, B_B, k, 8);
    CHECK(nk == 1 && k[0] == KEY_Q && !bind_changed(h) && bind_store(h, hand) == 0 && !hand.dirty(),
          "a hand-written line is read and left as written");

    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails ? 1 : 0;
}
