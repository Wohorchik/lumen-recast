// Replacing <profile>/save/<UID> so that a crash at any point leaves either the old save or the new one, never neither.
// A journal <profile>/save-import.journal is written before every step that cannot be repeated; save_tx_recover reads it.
#pragma once

#include <filesystem>
#include <string>

// Installs the save folder `source` as <profile>/save/<UID>. The current save is first copied to backup_dir/save/<UID>
// and the copy is verified. A profile without account.uid gets one, removed again if the install does not finish.
// `token` makes the temporary names unique.
bool save_tx_install(const std::filesystem::path &profile, const std::filesystem::path &source,
                     const std::filesystem::path &backup_dir, const std::string &token, std::string *err);

// Finishes or rolls back an interrupted install. Nothing to do: true. A save that cannot be placed is moved to
// rescue_dir, never deleted. *note says what was done, empty when nothing.
bool save_tx_recover(const std::filesystem::path &profile, const std::filesystem::path &rescue_dir, std::string *note,
                     std::string *err);

// Tests only: stop right after step N (1 journal, 2 staging copy, 3 old save moved aside, 4 new save moved in),
// leaving the disk as a crash there would. 0 = off.
extern int save_tx_crash_after;
