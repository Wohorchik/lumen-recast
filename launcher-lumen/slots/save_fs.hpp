// File work on save folders: a walk that never follows links, a copy that is flushed to disk, and a SHA-256 listing to
// compare two copies.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// A symbolic link or a junction. Other reparse points (OneDrive placeholders) are ordinary files.
bool is_link(const std::filesystem::path &p);

struct TreeEntry {
    std::string rel;   // UTF-8, '/' between parts
    std::filesystem::path abs;
    uint64_t size = 0;
};

// Regular files of a save folder, sorted by rel. Fails on a link inside, on more than 2000 files or 256 MiB. Files other
// tools add next to a save (JKSV's .nx_save_meta.bin, desktop.ini and the like) are left out.
bool list_save_files(const std::filesystem::path &root, std::vector<TreeEntry> *out, std::string *err);

// Copies the listed files of src into dst (created; files are flushed to disk) and checks every copy by size and SHA-256.
bool copy_save_tree(const std::filesystem::path &src, const std::filesystem::path &dst, std::string *err);

bool file_sha256(const std::filesystem::path &p, std::string *hex);
