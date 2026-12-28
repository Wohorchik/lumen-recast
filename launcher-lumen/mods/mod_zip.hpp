// ZIP reader for mod archives (mod_install.hpp): central directory with Zip64, stored and Deflate entries streamed to a
// file, CRC-32 checked. Ported from totk-pc-recomp v0.6.0-rc1, runtime/mod_zip.c (MIT; THIRD_PARTY_NOTICES.md). The
// save importer's slots/zip.cpp stays apart: it unpacks in memory and caps at 256 MiB, too small for texture mods.
// Names are returned as the archive wrote them ('\' turned into '/'): mod_install.cpp decides which are safe.
#pragma once
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

struct ModZipEntry {
    std::string name;   // UTF-8, '/' separators; a directory keeps its trailing '/'
    uint64_t comp_size = 0, uncomp_size = 0, local_off = 0;
    uint32_t crc32 = 0;
    uint16_t method = 0;   // 0 = store, 8 = deflate
    bool is_dir = false, is_link = false, encrypted = false;
};

enum class ModZipStatus { ok, io, corrupt, too_big, unsupported, crc, cancelled };

class ModZip {
public:
    ModZip() = default;
    ModZip(const ModZip &) = delete;
    ModZip &operator=(const ModZip &) = delete;
    ~ModZip();
    ModZipStatus open(const std::filesystem::path &path, uint64_t max_entries);
    const std::vector<ModZipEntry> &entries() const { return entries_; }
    // Writes entry i to dest (its folder must exist; an existing file is an error). wrote is told each piece written and
    // may return false to stop. A failed file is removed.
    ModZipStatus extract(size_t i, const std::filesystem::path &dest, const std::function<bool(uint64_t)> &wrote);

private:
    FILE *f_ = nullptr;
    uint64_t size_ = 0;
    std::vector<ModZipEntry> entries_;
};
