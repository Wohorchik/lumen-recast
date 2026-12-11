// Minimal ZIP reader and writer for save import/export. No Zip64, no encryption.
// Reader: stored and deflate entries, CRC checked, names checked (no "..", no absolute paths, no drive letters).
// Writer: stored entries only (saves are small), UTF-8 names, written to a temp file and renamed.
#pragma once

#include <filesystem>
#include <string>
#include <vector>

struct ZipItem {
    std::string name;               // "dir/file", forward slashes, UTF-8
    std::string data;               // used when src is empty
    std::filesystem::path src;      // a file to read when not empty
};

// Unpacks into dest (created). Limits: 4096 entries, 1 GiB unpacked. false + *err on any problem.
bool zip_extract(const std::filesystem::path &zip, const std::filesystem::path &dest, std::string *err);

// Writes the archive atomically; fails when zip already exists.
bool zip_write(const std::filesystem::path &zip, const std::vector<ZipItem> &items, std::string *err);

uint32_t crc32_of(const unsigned char *p, size_t n, uint32_t crc = 0);
