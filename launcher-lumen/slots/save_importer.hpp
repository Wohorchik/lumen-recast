// Finding and checking a Z-A save in whatever the player points at: a folder or ZIP made by this launcher, a JKSV or
// Checkpoint backup, an Ryujinx or yuzu save folder. Used by SlotStore::import_save.
#pragma once

#include <filesystem>
#include <string>

#include "za_check.hpp"

constexpr const char *kZaTitleId = "0100F43008C44000";
constexpr const char *kZaGameVersion = "2.0.2";   // the build this port runs

struct SaveSource {
    std::filesystem::path root;     // folder that holds "main" (and "backup"): copy this into save/<UID>
    std::filesystem::path temp;     // unpacked ZIP to delete afterwards, empty if none
    std::string kind;               // "папка", "ZIP Lumen", "JKSV", "Checkpoint", "Ryujinx", "yuzu"
    std::string warning;            // not an error: version unknown or different, several saves found
    ZaCheck check;                  // what the validator found in root/main
};

// src: a folder, a ZIP, or the "main" file itself. tmp_parent receives the unpacked ZIP. On failure *err is set and temp
// is removed. The caller removes temp when done.
bool resolve_save_source(const std::filesystem::path &src, const std::filesystem::path &tmp_parent, SaveSource *out,
                         std::string *err);
