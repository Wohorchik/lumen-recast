// Drives mods/mod_install.hpp for mods_parity.py, many archives in one process:
//   mods_batch <job file>
// A line of the job file: number, archive, mods folder, actions (comma-separated), second archive; tabs between them,
// UTF-8. After "== number" come the plan and the result of every action. Bytes below space and '\' are escaped.
#include <clocale>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

#include "../../launcher-lumen/mods/mod_install.hpp"

static const char *const kStatus[] = {"ok",        "not_zip",    "unreadable", "corrupt",  "unsafe",       "too_big",
                                      "encrypted", "other_game", "no_mod",     "no_space", "write_failed", "cancelled"};

static std::string shown(const std::string &s) {
    std::string o;
    char hex[8];
    for (unsigned char c : s) {
        if (c >= ' ' && c != '\\') o.push_back((char)c);
        else snprintf(hex, sizeof hex, "\\x%02x", c), o += hex;
    }
    return o;
}

static std::vector<std::string> cut(const std::string &s, char at) {
    std::vector<std::string> o(1);
    for (char c : s)
        if (c == at) o.emplace_back();
        else o.back().push_back(c);
    return o;
}

static void act(const std::string &what, const std::filesystem::path &zip, const std::filesystem::path &dir,
                const std::filesystem::path &other) {
    if (what == "recover") {
        const mods::Result r = mods::recover_interrupted(dir);
        printf("recover %s|%s\n", kStatus[(int)r.status], shown(r.detail).c_str());
        return;
    }
    mods::Plan plan = mods::probe(zip, dir);
    printf("probe %s|%s\n", kStatus[(int)plan.status], shown(plan.detail).c_str());
    printf("bytes %llu\n", (unsigned long long)plan.bytes);
    for (const mods::Item &it : plan.items)
        printf("item %s|%s|%llu|%llu|%d%d%d%d\n", shown(it.name).c_str(), shown(it.root).c_str(),
               (unsigned long long)it.files, (unsigned long long)it.bytes, it.exists, it.romfs, it.code, it.install);
    for (const std::string &b : plan.blocked) printf("blocked %s\n", shown(b).c_str());
    if (what == "probe" || plan.status != mods::Status::ok) return;
    for (size_t i = 0; i < plan.items.size(); i++) {
        if (what == "replace") plan.items[i].install = true;
        if (what == "some") plan.items[i].install = i % 2 == 0;
    }
    if (what == "appears") {   // a folder of this name comes up while the player reads the plan
        const std::filesystem::path mine = dir / std::filesystem::u8path(plan.items[0].name);
        std::error_code ec;
        std::filesystem::create_directories(mine, ec);
        std::ofstream(mine / "mine") << "mine";
        for (mods::Item &it : plan.items) it.install = true;
    }
    mods::Progress progress;
    progress.cancel = what == "cancel";
    const mods::Result r = mods::apply(what == "other" ? other : zip, dir, plan, &progress);
    printf("apply %s|%s\n", kStatus[(int)r.status], shown(r.detail).c_str());
    printf("done %llu\n", (unsigned long long)progress.done.load());
    for (const std::string &n : r.installed) printf("installed %s\n", shown(n).c_str());
}

int main(int argc, char **argv) {
#ifndef _WIN32
    setlocale(LC_ALL, "C.UTF-8");   // towupper, which stands in for Windows' own case table
#endif
    std::ifstream jobs(argc > 1 ? argv[1] : "", std::ios::binary);
    if (!jobs) return 2;
    for (std::string line; std::getline(jobs, line);) {
        const std::vector<std::string> f = cut(line, '\t');
        if (f.size() != 5) return 2;
        printf("== %s\n", f[0].c_str());
        using std::filesystem::u8path;
        for (const std::string &what : cut(f[3], ',')) act(what, u8path(f[1]), u8path(f[2]), u8path(f[4]));
        fflush(stdout);
    }
    return 0;
}
