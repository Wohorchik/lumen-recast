// A dated copy of the saves before the game starts for the first time, and before the first start of every new build of
// lumen.exe (an update): <profile>\backups\save-YYYYMMDD-HHMMSS. Older copies are never removed.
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
    fs::path save = profile / L"save", dir = profile / L"backups", mark = dir / L"last-build.txt";
    if (!fs::is_directory(save, ec) || fs::is_empty(save, ec)) return true;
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
    fs::copy(save, to, fs::copy_options::recursive, ec);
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
