// Drives mods/mod_install.cpp for tests/mod_install_test.py: mod_install_cli <zip> <mods dir> probe|install|replace
#include <cstdio>
#include <string>

#include "../mods/mod_install.hpp"

static const char *const kStatus[] = {"ok",        "not_zip", "unreadable", "corrupt",      "unsafe",   "too_big",
                                      "encrypted", "other_game", "no_mod",  "no_space",     "write_failed", "cancelled"};

int main(int argc, char **argv) {
    if (argc < 4) return 2;
    const std::filesystem::path zip = std::filesystem::u8path(argv[1]), dir = std::filesystem::u8path(argv[2]);
    const std::string what = argv[3];
    if (what == "recover") {
        const mods::Result r = mods::recover_interrupted(dir);
        printf("recover %s\n", kStatus[(int)r.status]);
        return 0;
    }
    mods::Plan plan = mods::probe(zip, dir);
    printf("probe %s\n", kStatus[(int)plan.status]);
    for (const mods::Item &it : plan.items)
        printf("item %s|%s|%llu|%d%d%d%d\n", it.name.c_str(), it.root.c_str(), (unsigned long long)it.files, it.exists,
               it.romfs, it.code, it.install);
    for (const std::string &b : plan.blocked) printf("blocked %s\n", b.c_str());
    if (what == "probe" || plan.status != mods::Status::ok) return 0;
    if (what == "replace")
        for (mods::Item &it : plan.items) it.install = true;
    mods::Progress progress;
    if (what == "cancel") progress.cancel = true;
    const mods::Result r = mods::apply(zip, dir, plan, &progress);
    printf("apply %s %llu\n", kStatus[(int)r.status], (unsigned long long)progress.done.load());
    for (const std::string &n : r.installed) printf("installed %s\n", n.c_str());
    return 0;
}
