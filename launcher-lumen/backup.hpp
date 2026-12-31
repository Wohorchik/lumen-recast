// A dated copy of the saves before the game starts for the first time, and before the first start of every new build of
// lumen.exe (an update): <profile>\backups\save-YYYYMMDD-HHMMSS, holding save\ and save-tx\. save-tx is copied too
// because the newest save can still be there (runtime/fs_host.c save_recover), but not the game's working copies (work,
// work-<n>) or the staging copies new-<n>: it never loads those, and one that another program holds must not stop the
// game from starting. Older copies are never removed.
#pragma once
#include <cstdio>
#include <filesystem>
#include <string>

// profile: the profile folder (its saves are in save\). build: any text that changes with lumen.exe. stamp: the date for
// the folder name. Returns false when a copy was needed and could not be made; *error then says why. *made gets the new
// folder, empty when no copy was needed (no saves yet, or this build already has one).
inline bool backup_saves(const std::filesystem::path &profile, const std::string &build, const std::string &stamp,
                         std::filesystem::path *made, std::string *error) {
    namespace fs = std::filesystem;
    made->clear();
    std::error_code ec;
    fs::path dir = profile / L"backups", mark = dir / L"last-build.txt";
    auto holds = [&](const wchar_t *name) {
        fs::path p = profile / name;
        return fs::is_directory(p, ec) && !fs::is_empty(p, ec);
    };
    if (!holds(L"save") && !holds(L"save-tx")) return true;
    if (FILE *f = _wfopen(mark.c_str(), L"rb")) {
        char buf[256] = {};
        size_t n = fread(buf, 1, sizeof buf - 1, f);
        fclose(f);
        if (std::string(buf, n) == build) return true;
    }
    fs::create_directories(dir, ec);
    if (ec) return *error = ec.message(), false;
    fs::path to = dir / ("save-" + stamp);
    for (int n = 1; fs::exists(to, ec) && n < 100; n++) to = dir / ("save-" + stamp + "-" + std::to_string(n));
    if (fs::exists(to, ec)) return *error = "no free folder name", false;   // never touch an older copy
    fs::create_directory(to, ec);
    std::error_code probe;
    if (!ec && fs::is_directory(profile / L"save", probe))
        fs::copy(profile / L"save", to / L"save", fs::copy_options::recursive, ec);
    if (!ec && fs::is_directory(profile / L"save-tx", probe)) {
        fs::create_directory(to / L"save-tx", ec);
        // The game loads save\ or a finished commit (ready-<n>); beside one, "old" is only the save it replaced, which
        // another program can hold.
        std::error_code scan;
        const bool saved = fs::is_directory(profile / L"save", scan) && !fs::is_empty(profile / L"save", scan);
        bool newer = saved;
        scan.clear();
        for (fs::directory_iterator it(profile / L"save-tx", scan), end; !scan && it != end; it.increment(scan))
            newer |= it->path().filename().wstring().rfind(L"ready-", 0) == 0;
        for (fs::directory_iterator it(profile / L"save-tx", probe), end; !ec && !probe && it != end; it.increment(probe)) {
            const std::wstring name = it->path().filename().wstring();
            if (name == L"work" || name.rfind(L"work-", 0) == 0 || name.rfind(L"new-", 0) == 0) continue;
            fs::copy(it->path(), to / L"save-tx" / name, fs::copy_options::recursive, ec);
            // "new" is a save only when save\ holds none (an older build's cut-off commit)
            if (ec && ((name == L"new" && saved) || (name == L"old" && newer)))
                fs::remove_all(to / L"save-tx" / name, ec);
        }
        if (!ec) ec = probe;
    }
    if (ec) {
        *error = ec.message();
        std::error_code ignored;
        fs::remove_all(to, ignored);   // a half copy must not pass for a backup
        return false;
    }
    *made = to;
    FILE *f = _wfopen(mark.c_str(), L"wb");
    if (f) fwrite(build.data(), 1, build.size(), f), fclose(f);
    return true;
}
