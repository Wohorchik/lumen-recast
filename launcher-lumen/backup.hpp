// A dated copy of the saves before the game starts for the first time, and before the first start of every new build of
// lumen.exe (an update): <profile>\backups\save-YYYYMMDD-HHMMSS, holding save\ and save-tx\. save-tx is copied too
// because the newest save can still be there (runtime/fs_host.c save_recover). Older copies are never removed.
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
    for (const wchar_t *name : {L"save", L"save-tx"}) {
        if (ec) break;
        std::error_code probe;
        if (fs::is_directory(profile / name, probe)) fs::copy(profile / name, to / name, fs::copy_options::recursive, ec);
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
