// Checks IniFile against the runtime's reading rules (cfg.c cfg_load/add) and the launcher's in-place writing.
// Build and run from launcher-lumen/: x86_64-w64-mingw32-clang++ -static tests/test_ini.cpp ini.cpp -o test_ini.exe
#include <cstdio>
#include <string>

#include "../ini.h"

static int fails;
#define CHECK(c, what)                                                                                                 \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            printf("FAIL: %s\n", what);                                                                                \
            fails++;                                                                                                   \
        } else printf("ok:   %s\n", what);                                                                             \
    } while (0)

int main() {
    IniFile f;
    std::string v;

    f.parse("\xEF\xBB\xBF[display]\r\nfullscreen = 1\r\nupscaler = fsr\r\ndlaa = 1\r\n");
    CHECK(f.get("fullscreen", &v) && v == "1", "BOM and CRLF are read");
    CHECK(f.get("TOTK_DLAA", &v) && v == "1", "TOTK_ prefix and case are ignored");
    CHECK(!f.get("fps_limit", &v), "missing key is unset");

    f.parse("a = 1\nA = 2\n");
    CHECK(f.get("a", &v) && v == "2", "the later line wins");

    f.parse("fps_limit = 30\nfps_limit =\nq = 5\nq = \"\"\n");
    CHECK(f.get("fps_limit", &v) && v == "30" && f.get("q", &v) && v == "5",
          "a later empty value is skipped and keeps the earlier one (cfg.c add)");
    f.unset("fps_limit");
    CHECK(!f.get("fps_limit", &v), "unset clears a key that also has an empty line");

    f.parse("x = \"quoted value\"\ny =\n# z = 5\n; w = 6\nnoequals\n");
    CHECK(f.get("x", &v) && v == "quoted value", "quotes are dropped");
    CHECK(!f.get("y", &v), "empty value counts as unset");
    CHECK(!f.get("z", &v) && !f.get("w", &v), "comment lines are not settings");

    f.parse("[display]\r\n# fps_limit = 60\r\nfullscreen = 1\r\n\r\n[audio]\r\nvolume = 80\r\n");
    f.set("fullscreen", "0", "display");
    CHECK(f.text() == "[display]\r\n# fps_limit = 60\r\nfullscreen = 0\r\n\r\n[audio]\r\nvolume = 80\r\n",
          "set rewrites the existing line in place and keeps CRLF");
    f.set("vk_present", "fifo", "display");
    CHECK(f.text() ==
              "[display]\r\n# fps_limit = 60\r\nfullscreen = 0\r\nvk_present = fifo\r\n\r\n[audio]\r\nvolume = 80\r\n",
          "set adds a new key at the end of its section, before the blank line");
    f.set("gpu", "vulkan", "z-a");
    CHECK(f.get("gpu", &v) && v == "vulkan" && f.text().find("\r\n\r\n[z-a]\r\ngpu = vulkan\r\n") != std::string::npos,
          "set creates a missing section at the end");
    CHECK(f.unset("volume") && !f.get("volume", &v) && f.text().find("# volume = 80") != std::string::npos,
          "unset comments the line out");

    f.parse("dlaa = 0\nDLAA = 1\n");
    f.set("dlaa", "0", "display");
    CHECK(f.text() == "# dlaa = 0\ndlaa = 0\n" && f.get("dlaa", &v) && v == "0",
          "set comments out earlier duplicates and keeps LF");

    f.parse("fullscreen = 1\n");
    f.set("fullscreen", "1", "display");
    CHECK(!f.dirty(), "setting the same value does not mark the file changed");

    f.parse("");
    f.set("fps_limit", "60", "frame rate");
    CHECK(f.text() == "[frame rate]\r\nfps_limit = 60\r\n", "an empty file gets a section and CRLF");

    CHECK(list_has("A|ZA-Far-Houses", "ZA-Far-Houses") && !list_has("ZA-Far-Houses2|x", "ZA-Far-Houses") &&
              !list_has("", "a"),
          "mods_disabled: whole names only");
    CHECK(list_with("A|B", "C", true) == "A|B|C" && list_with("A|C|B", "C", false) == "A|B" &&
              list_with("", "C", true) == "C" && list_with("C", "C", false).empty() && list_with("C", "C", true) == "C",
          "mods_disabled: one name added or taken out, the others kept in order");

    f.parse("[mods]\n");
    for (int i = 0; i < 3; i++) {
        f.set("mods_disabled", "X", "mods");
        f.unset("mods_disabled");
    }
    CHECK(f.text() == "[mods]\n# mods_disabled = X\n", "off and on again keeps one line");

    f.parse("[frame rate]\nfps_limit = 60\n");
    set_fps_limit(f, "30", "frame rate");
    CHECK(get_fps_limit(f) == "30" && f.get("fps60", &v) && v == "0", "a limit of 30 is written with fps60 = 0");
    set_fps_limit(f, "", "frame rate");
    CHECK(!f.get("fps_limit", &v) && !f.get("fps60", &v) && get_fps_limit(f).empty(), "a reset limit leaves no fps60 = 0 behind");
    f.parse("fps60 = 0\n");
    CHECK(get_fps_limit(f) == "30", "fps60 = 0 alone is shown as the 30 the game runs at");

    // round trip through the disk, in the current folder (the build folder)
    f.parse("\xEF\xBB\xBF[display]\nfullscreen = 1\n");
    f.set("dlaa", "1", "display");
    CHECK(f.save(L"test-roundtrip.ini"), "save writes the file");
    IniFile g;
    CHECK(g.load(L"test-roundtrip.ini") && g.text() == f.text(), "load reads back the same bytes, BOM and LF kept");
    CHECK(g.load(L"no-such-file.ini") && g.lines().empty(), "a missing file loads as empty");
    printf("%s\n", fails ? "FAILED" : "ALL OK");
    return fails != 0;
}
