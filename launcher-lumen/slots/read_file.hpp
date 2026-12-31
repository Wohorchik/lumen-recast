// A whole file, or nothing. std::ifstream ends the text at a read error as at the end of the file (libc++ sets no
// badbit for it), so a save cut short by a bad disk or another program's lock would pass for a complete one.
#pragma once

#include <cstdio>
#include <filesystem>
#include <string>

inline bool read_whole_file(const std::filesystem::path &p, std::string *out) {
    out->clear();
    std::error_code ec;
    if (std::filesystem::is_directory(p, ec)) return false;   // fopen opens a folder on Linux
#ifdef _WIN32
    FILE *f = _wfopen(p.c_str(), L"rb");
#else
    FILE *f = fopen(p.c_str(), "rb");
#endif
    if (!f) return false;
    char buf[65536];
    for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0;) out->append(buf, n);
    const bool ok = !ferror(f);
    fclose(f);
    if (!ok) out->clear();
    return ok;
}
