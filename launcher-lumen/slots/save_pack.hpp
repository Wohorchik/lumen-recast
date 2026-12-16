// Finding and checking a Z-A save in whatever the player points at: a folder or ZIP made by this launcher, a JKSV or
// Checkpoint backup, an Ryujinx or yuzu save folder. Used by SlotStore::import_save.
#pragma once

#include <filesystem>
#include <string>

constexpr const char *kZaTitleId = "0100F43008C44000";
constexpr const char *kZaGameVersion = "2.0.2";   // the build this port runs

// The "main" file of a Z-A save ends with SHA-256(INTRO + body + OUTRO) of the file's own bytes (tools/za_save.py).
bool za_main_valid(const std::filesystem::path &main_file);

struct SaveSource {
    std::filesystem::path root;     // folder that holds "main" (and "backup"): copy this into save/<UID>
    std::filesystem::path temp;     // unpacked ZIP to delete afterwards, empty if none
    std::string kind;               // "папка", "ZIP Lumen", "JKSV", "Checkpoint", "Ryujinx", "yuzu"
    std::string warning;            // not an error: version unknown or different, several saves found
};

// src: a folder, a ZIP, or the "main" file itself. tmp_parent receives the unpacked ZIP. On failure *err is set and temp
// is removed. The caller removes temp when done.
bool resolve_save_source(const std::filesystem::path &src, const std::filesystem::path &tmp_parent, SaveSource *out,
                         std::string *err);

std::string sha256_hex(const unsigned char *p, size_t n);
