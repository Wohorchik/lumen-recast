// Installs a player's mod from a .zip into the mods folder (docs/mods.md). The archive comes from strangers: nothing may
// land outside the new mod's folder, nothing installed is replaced without the player's word, and Windows programs are
// left out. The layout rules start from totk-pc-recomp v0.6.0-rc1, runtime/mod_install.c (MIT).
//
// A mod's root is the folder of the archive that holds romfs / romfslite / exefs, atmosphere/contents|exefs_patches,
// contents/<title id> or <title id>/romfs|exefs: wrapper folders above it are dropped, what lies beside it is not
// installed, and each root becomes one folder in mods (runtime/mods.c reads all these layouts inside it).
#pragma once
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace mods {

constexpr uint64_t kMaxEntries = 100000;
constexpr uint64_t kMaxUnpacked = 16ull << 30;   // bytes, all mods of one archive

enum class Status {
    ok,
    not_zip,        // another extension (.7z, .rar)
    unreadable,     // cannot open or read
    corrupt,
    unsafe,         // a path out of the folder, a link, two entries for one file: nothing is installed
    too_big,
    encrypted,      // password or a compression method the reader lacks
    other_game,     // only files for another title id
    no_mod,         // no romfs or exefs anywhere
    no_space,
    write_failed,
    cancelled,
};

struct Item {
    std::string name;     // folder in mods (UTF-8), made safe for Windows
    std::string root;     // its root inside the archive, "" for the archive's own
    bool exists = false;  // mods/<name> is already there
    bool romfs = false;   // has game files
    bool code = false;    // has ExeFS files (code patches or modules)
    uint64_t files = 0, bytes = 0;
    bool install = true;  // the player's choice; off to begin with when exists
};

struct Plan {
    Status status = Status::no_mod;
    std::string detail;                // the entry an error is about
    std::vector<Item> items;
    std::vector<std::string> blocked;  // programs in the archive, never installed
    uint64_t bytes = 0;                // of all items
};

// Reads the archive's list only; writes nothing.
Plan probe(const std::filesystem::path &zip, const std::filesystem::path &mods_dir);

struct Progress {
    std::atomic<uint64_t> done{0};
    std::atomic<bool> cancel{false};
};

struct Result {
    Status status = Status::ok;
    std::string detail;
    std::vector<std::string> installed;   // the folder names written
};

// Restore a replacement interrupted between its two renames (no archive needed).
Result recover_interrupted(const std::filesystem::path &mods_dir);

// Installs the items of choice whose install is set; an item that exists is replaced (that is what setting it means).
// The files go to <mods_dir>/../mods-staging first and move into place only when the whole archive is unpacked: a
// failure or a cancel leaves mods as it was.
Result apply(const std::filesystem::path &zip, const std::filesystem::path &mods_dir, const Plan &choice,
             Progress *progress);

}  // namespace mods
