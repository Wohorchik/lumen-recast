// Save slots for the Lumen Recast launcher.
// A slot is one game profile folder. The game reads it from TOTK_PROFILE_DIR and keeps account.uid and save/ there.
// Layout under the launcher's saves root:
//   <root>/slots.txt            list of slots (tab-separated, see slots.cpp). A folder inside the folder that holds <root>
//                               (the game folder) is written relative to it, so the game folder can be moved or renamed.
//   <root>/slots/<id>/          folders of slots the launcher created
//   <root>/backup/<stamp>-*/    copies made before migration and before risky changes
//   <root>/_deleted/<stamp>-<id>/  slots moved here instead of being deleted
// A slot adopted from an existing folder keeps its folder where it is. Removing it only drops it from the list.
#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

class ProfileHold;

struct Slot {
    std::string id;      // "slot-1", "slot-2", ... never shown to the player
    std::string name;    // shown to the player, may be changed
    std::filesystem::path folder;
    bool adopted = false;  // true when the folder is outside <root>/slots (the player's existing save)
};

// An earlier save of a slot that can be put back with import_save(id, dir, ...).
struct SaveCopy {
    std::filesystem::path dir;   // holds "main"
    std::string stamp;           // YYYYMMDD-HHMMSS
    std::string origin;          // shown to the player
};

class SlotStore {
public:
    // is_running(id) must return true while the game runs with that slot (the launcher knows its child process).
    using IsRunning = std::function<bool(const std::string &id)>;

    SlotStore(std::filesystem::path root, IsRunning is_running);

    // Reads <root>/slots.txt; a missing file is an empty list, a file with neither the header nor a slot is damaged. After a failed load() the file is left as it
    // is: save(), create() and adopt_existing() refuse.
    bool load();
    bool save();   // writes <root>/slots.txt via a temp file and rename

    const std::vector<Slot> &slots() const { return slots_; }
    const Slot *find(const std::string &id) const;

    // Register an existing profile folder as a slot. Nothing in the folder is moved or changed.
    // Copies the folder to <root>/backup/<stamp>-migrate first. Fails if a slot already has the folder, or while a game
    // uses it (busy()); a failure leaves the list as it was, so it can be tried again.
    bool adopt_existing(const std::filesystem::path &profile_dir, const std::string &name, const std::string &stamp);

    bool lists_folder(const std::filesystem::path &folder) const;   // a slot has this folder

    // New empty slot in <root>/slots/<id>. Its first game start creates a new account.uid and a new save.
    bool create(const std::string &name);

    // Changes the display name only. The folder is not renamed.
    bool rename(const std::string &id, const std::string &name);

    // Moves the slot folder to <root>/_deleted/<stamp>-<id> and drops it from the list.
    // Needs typed_name equal to the slot name. An adopted slot is only dropped from the list, its folder stays.
    bool remove(const std::string &id, const std::string &typed_name, const std::string &stamp);

    // Copies the whole folder (including account.uid) to a new slot with the given name.
    bool duplicate(const std::string &id, const std::string &name);

    // Save export and import (v1 "Экспорт" / "Импорт"). Both need the game closed, and both refuse while a finished
    // commit waits in <profile>/save-tx/ready-N (the game would apply it on the next start and overwrite the import).
    // Export copies <profile>/save/<UID>/ to dest_parent/<stamp>-<id>-export (copy, the slot is not changed).
    bool export_save(const std::string &id, const std::filesystem::path &dest_parent, const std::string &stamp);
    // Import replaces <profile>/save/<UID>/ with the save found in src: a folder, a ZIP, a single "main" file, or a JKSV /
// Checkpoint / Ryujinx / yuzu backup (the folder with a valid Z-A "main" is searched for). Not a Z-A save: refused.
    // <UID> is the one in the target slot's account.uid, so the save matches this slot. A missing account.uid is
    // created first. The current save is copied to <root>/backup/<stamp>-import-<token>/<id>/ and verified before anything
    // changes; the swap is journaled (save_tx.hpp).
    bool import_save(const std::string &id, const std::filesystem::path &src, const std::string &stamp);

    // Export as a ZIP: dest_parent/<stamp>-<id>.zip with manifest.json (format LumenSave, version 2, title_id,
    // game_version) and save/<files>. No account UID inside: it is the machine's, not the save's.
    bool export_zip(const std::string &id, const std::filesystem::path &dest_parent, const std::string &stamp);

    // After import_save: what the source was ("Ryujinx", "ZIP Lumen", ...) and a warning to show (version unknown or
    // different, several saves found). Empty when there is nothing to say.
    const std::string &import_warning() const { return warning_; }
    const std::string &import_source_kind() const { return source_kind_; }

    // Newest first: copies taken before imports and the game's own save-backup folders.
    std::vector<SaveCopy> save_copies(const std::string &id) const;

    // Finishes or rolls back imports a crash interrupted (load() calls it; call again before starting the game).
    // Returns what was done or went wrong, empty when nothing.
    std::string recover();
    // The same for one folder that no list names (slots.txt could not be read): false when it could not be settled.
    bool broken() const { return broken_; }
    bool recover_folder(const std::filesystem::path &folder, std::string *note);
    const std::string &recovery_note() const { return recovery_; }   // what load() had to finish or roll back
    bool import_unfinished(const std::string &id) const;              // a journal recover() could not settle

    // Folder to open in the file manager ("Открыть папку сохранения").
    std::string open_folder(const std::string &id) const { return profile_dir(id); }

    // Value for TOTK_PROFILE_DIR when this slot starts.
    std::string profile_dir(const std::string &id) const;

    const std::string &last_error() const { return error_; }
    bool busy() const { return busy_; }   // the last refusal was a profile in use: worth another try later

private:
    bool export_zip_impl(const std::string &id, const std::filesystem::path &dest_parent, const std::string &stamp);
    bool import_save_impl(const std::string &id, const std::filesystem::path &src, const std::string &stamp);
    // False when the slot is running, in use by a game this launcher does not know of, or unknown. Else the caller has
    // the profile until hold goes away.
    bool guard(const std::string &id, ProfileHold *hold);
    bool take(const std::filesystem::path &profile, ProfileHold *hold);
    bool list_broken();
    bool pending_commit(const std::filesystem::path &profile) const;
    std::string new_id() const;
    std::string profile_id() const;
    std::filesystem::path rescue_dir(const std::string &id) const;
    std::filesystem::path root_;
    IsRunning is_running_;
    std::vector<Slot> slots_;
    bool busy_ = false;
    bool broken_ = false;   // slots.txt exists but could not be read
    std::string error_, warning_, source_kind_, recovery_;
};

// Creates <profile>/account.uid the way the runtime does (16 random bytes, temp file + rename).
bool create_account_uid(const std::filesystem::path &profile, std::string *err);

// Save folder name under <profile>/save/: the account uid as %016llx%016llx of hi then lo (fs_host.c).
// account.uid is 16 bytes: lo then hi, little-endian. Returns "" when the file is missing or malformed.
std::string save_dir_name(const std::filesystem::path &profile);

// p as written to slots.txt and lumen.ini: relative to base ("saves/slots/slot-2") when inside it, else p unchanged.
// The runtime resolves a relative profile_dir against the folder of lumen.exe (main.c portable_path).
std::filesystem::path path_inside(const std::filesystem::path &base, const std::filesystem::path &p);

// A name is usable when it is not empty, has no tab or line break, and is at most 40 characters.
bool valid_slot_name(const std::string &name);
