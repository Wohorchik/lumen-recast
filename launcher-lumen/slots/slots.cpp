#define _CRT_RAND_S
#include "slots.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <algorithm>
#include <fstream>
#include <sstream>
#include <cstring>

#include "save_pack.hpp"
#include "zip.hpp"

namespace fs = std::filesystem;

// slots.txt format (UTF-8, one slot per line, fields separated by a tab):
//   # TotK launcher slots v1
//   <id> TAB <name> TAB <folder> TAB <adopted: 0 or 1>
namespace {

const char *kHeader = "# TotK launcher slots v1";

}  // namespace

bool valid_slot_name(const std::string &name) {
    if (name.empty() || name.size() > 40) return false;
    for (char c : name)
        if (c == '\t' || c == '\n' || c == '\r') return false;
    return true;
}

SlotStore::SlotStore(fs::path root, IsRunning is_running) : root_(std::move(root)), is_running_(std::move(is_running)) {}

const Slot *SlotStore::find(const std::string &id) const {
    for (const Slot &s : slots_)
        if (s.id == id) return &s;
    return nullptr;
}

std::string SlotStore::profile_dir(const std::string &id) const {
    const Slot *s = find(id);
    return s ? s->folder.string() : std::string();
}

bool SlotStore::guard(const std::string &id, const char *what) {
    if (!find(id)) {
        error_ = std::string(what) + ": no such slot";
        return false;
    }
    if (is_running_ && is_running_(id)) {
        error_ = std::string(what) + ": the game is running with this slot; close it first";
        return false;
    }
    return true;
}

std::string SlotStore::new_id() const {
    int n = 0;
    for (const Slot &s : slots_) {
        const std::string prefix = "slot-";
        if (s.id.rfind(prefix, 0) == 0) {
            int v = std::atoi(s.id.c_str() + prefix.size());
            if (v > n) n = v;
        }
    }
    return "slot-" + std::to_string(n + 1);
}

bool SlotStore::load() {
    slots_.clear();
    error_.clear();
    std::ifstream in(root_ / "slots.txt", std::ios::binary);
    if (!in) return true;  // no list yet: nothing registered
    std::string line;
    int lineno = 0;
    while (std::getline(in, line)) {
        lineno++;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> f;
        std::stringstream ss(line);
        std::string part;
        while (std::getline(ss, part, '\t')) f.push_back(part);
        if (f.size() != 4) {
            error_ = "slots.txt line " + std::to_string(lineno) + " is malformed";
            slots_.clear();
            return false;
        }
        Slot s;
        s.id = f[0];
        s.name = f[1];
        s.folder = fs::path(f[2]);
        s.adopted = f[3] == "1";
        slots_.push_back(s);
    }
    return true;
}

bool SlotStore::save() {
    error_.clear();
    std::error_code ec;
    fs::create_directories(root_, ec);
    if (ec) {
        error_ = "cannot create " + root_.string();
        return false;
    }
    const fs::path tmp = root_ / "slots.txt.tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            error_ = "cannot write " + tmp.string();
            return false;
        }
        out << kHeader << "\n";
        for (const Slot &s : slots_)
            out << s.id << '\t' << s.name << '\t' << s.folder.string() << '\t' << (s.adopted ? "1" : "0") << "\n";
        if (!out) {
            error_ = "write failed: " + tmp.string();
            return false;
        }
    }
    fs::rename(tmp, root_ / "slots.txt", ec);   // replaces the old list in one step
    if (ec) {
        error_ = "cannot replace slots.txt";
        return false;
    }
    return true;
}

bool SlotStore::adopt_existing(const fs::path &profile_dir, const std::string &name, const std::string &stamp) {
    error_.clear();
    if (!slots_.empty()) {
        error_ = "adopt_existing: the list already has slots";
        return false;
    }
    if (!valid_slot_name(name)) {
        error_ = "bad name";
        return false;
    }
    std::error_code ec;
    if (!fs::is_directory(profile_dir, ec)) {
        error_ = "profile folder not found: " + profile_dir.string();
        return false;
    }
    // Backup first. The original folder is never moved or edited.
    const fs::path backup = root_ / "backup" / (stamp + "-migrate");
    fs::create_directories(backup.parent_path(), ec);
    fs::copy(profile_dir, backup, fs::copy_options::recursive, ec);
    if (ec) {
        error_ = "backup failed, nothing changed: " + ec.message();
        return false;
    }
    Slot s;
    s.id = "slot-1";
    s.name = name;
    s.folder = fs::absolute(profile_dir);
    s.adopted = true;
    slots_.push_back(s);
    return save();
}

bool SlotStore::create(const std::string &name) {
    error_.clear();
    if (!valid_slot_name(name)) {
        error_ = "bad name";
        return false;
    }
    const std::string id = new_id();
    const fs::path folder = root_ / "slots" / id;
    std::error_code ec;
    if (fs::exists(folder, ec)) {
        error_ = "folder already exists: " + folder.string();
        return false;
    }
    fs::create_directories(folder, ec);
    if (ec) {
        error_ = "cannot create " + folder.string();
        return false;
    }
    slots_.push_back(Slot{id, name, folder, false});
    return save();
}

bool SlotStore::rename(const std::string &id, const std::string &name) {
    error_.clear();
    if (!valid_slot_name(name)) {
        error_ = "bad name";
        return false;
    }
    if (!find(id)) {
        error_ = "no such slot";
        return false;
    }
    for (Slot &s : slots_)
        if (s.id == id) s.name = name;
    return save();   // the folder is not touched, so a running game is no problem for a rename
}

bool SlotStore::remove(const std::string &id, const std::string &typed_name, const std::string &stamp) {
    error_.clear();
    if (!guard(id, "remove")) return false;
    const Slot *s = find(id);
    if (typed_name != s->name) {
        error_ = "the typed name does not match the slot name";
        return false;
    }
    std::error_code ec;
    if (!s->adopted) {
        const fs::path dest = root_ / "_deleted" / (stamp + "-" + id);
        fs::create_directories(dest.parent_path(), ec);
        fs::rename(s->folder, dest, ec);   // same volume: one step, nothing copied
        if (ec) {
            error_ = "cannot move the folder to _deleted: " + ec.message();
            return false;
        }
    }
    // An adopted slot keeps its folder: the player's existing save is never moved away by this action.
    for (size_t i = 0; i < slots_.size(); i++)
        if (slots_[i].id == id) {
            slots_.erase(slots_.begin() + i);
            break;
        }
    return save();
}

bool SlotStore::duplicate(const std::string &id, const std::string &name) {
    error_.clear();
    if (!valid_slot_name(name)) {
        error_ = "bad name";
        return false;
    }
    if (!guard(id, "duplicate")) return false;
    const Slot *src = find(id);
    const std::string new_slot = new_id();
    const fs::path dest = root_ / "slots" / new_slot;
    std::error_code ec;
    if (fs::exists(dest, ec)) {
        error_ = "folder already exists: " + dest.string();
        return false;
    }
    fs::copy(src->folder, dest, fs::copy_options::recursive, ec);
    if (ec) {
        error_ = "copy failed: " + ec.message();
        return false;
    }
    slots_.push_back(Slot{new_slot, name, dest, false});
    return save();
}

std::string save_dir_name(const fs::path &profile) {
    std::ifstream in(profile / "account.uid", std::ios::binary);
    unsigned char b[16];
    if (!in || !in.read(reinterpret_cast<char *>(b), 16) || in.gcount() != 16) return "";
    uint64_t lo = 0, hi = 0;
    for (int i = 7; i >= 0; i--) lo = (lo << 8) | b[i];
    for (int i = 15; i >= 8; i--) hi = (hi << 8) | b[i];
    if (!lo && !hi) return "";
    char buf[40];
    std::snprintf(buf, sizeof buf, "%016llx%016llx", static_cast<unsigned long long>(hi), static_cast<unsigned long long>(lo));
    return buf;
}

bool SlotStore::pending_commit(const fs::path &profile) const {
    std::error_code ec;
    fs::path tx = profile / "save-tx";
    if (!fs::is_directory(tx, ec)) return false;
    for (const auto &e : fs::directory_iterator(tx, ec))
        if (e.path().filename().string().rfind("ready-", 0) == 0) return true;
    return false;
}

bool SlotStore::export_save(const std::string &id, const fs::path &dest_parent, const std::string &stamp) {
    error_.clear();
    if (!guard(id, "export")) return false;
    const fs::path profile = find(id)->folder;
    if (pending_commit(profile)) {
        error_ = "a finished save commit is waiting: start the game once, close it, then export";
        return false;
    }
    const std::string name = save_dir_name(profile);
    if (name.empty()) {
        error_ = "no account.uid in this slot: start the game once first";
        return false;
    }
    const fs::path src = profile / "save" / name;
    std::error_code ec;
    if (!fs::is_directory(src, ec)) {
        error_ = "this slot has no save yet";
        return false;
    }
    const fs::path dest = dest_parent / (stamp + "-" + id + "-export");
    if (fs::exists(dest, ec)) {
        error_ = "export folder already exists: " + dest.string();
        return false;
    }
    fs::create_directories(dest_parent, ec);
    fs::copy(src, dest, fs::copy_options::recursive, ec);
    if (ec) {
        error_ = "export failed: " + ec.message();
        return false;
    }
    return true;
}

bool create_account_uid(const fs::path &profile, std::string *err) {
    // Same file the runtime writes (ov_system.c load_uid): 16 random bytes, lo then hi, not all zero, written via a temp
    // file and renamed so a crash never leaves a half-written uid.
    std::error_code ec;
    fs::create_directories(profile, ec);
    unsigned char b[16];
    std::random_device rd;
    do {
        for (int i = 0; i < 16; i += 4) {
            unsigned v = 0;
#ifdef _WIN32
            if (rand_s(&v) != 0) v = rd();
#else
            v = rd();
#endif
            memcpy(b + i, &v, 4);
        }
    } while (!std::any_of(b, b + 16, [](unsigned char c) { return c != 0; }));
    const fs::path tmp = profile / "account.uid.tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char *>(b), 16);
        out.close();
        if (!out) {
            if (err) *err = "cannot create account.uid";
            fs::remove(tmp, ec);
            return false;
        }
    }
    fs::rename(tmp, profile / "account.uid", ec);
    if (ec) {
        fs::remove(tmp, ec);
        if (err) *err = "cannot create account.uid: " + ec.message();
        return false;
    }
    return true;
}

bool SlotStore::export_zip_impl(const std::string &id, const fs::path &dest_parent, const std::string &stamp) {
    error_.clear();
    if (!guard(id, "export")) return false;
    const fs::path profile = find(id)->folder;
    if (pending_commit(profile)) {
        error_ = "a finished save commit is waiting: start the game once, close it, then export";
        return false;
    }
    const std::string name = save_dir_name(profile);
    const fs::path src = profile / "save" / name;
    std::error_code ec;
    if (name.empty() || !fs::is_directory(src, ec)) {
        error_ = "this slot has no save yet: start the game once first";
        return false;
    }
    if (!za_main_valid(src / "main")) {
        error_ = "the slot's save has no valid main file; nothing exported";
        return false;
    }
    std::vector<ZipItem> items;
    std::string files;
    for (fs::recursive_directory_iterator it_(src, ec), end_; !ec && it_ != end_; it_.increment(ec)) {
        const auto &e = *it_;
        if (!e.is_regular_file(ec)) continue;
        std::string rel = fs::relative(e.path(), src, ec).generic_u8string();
        ZipItem it;
        it.name = "save/" + rel;
        it.src = e.path();
        items.push_back(it);
        if (!files.empty()) files += ", ";
        files += "\"" + rel + "\"";
    }
    if (items.empty()) {
        error_ = "the save folder is empty";
        return false;
    }
    ZipItem man;
    man.name = "manifest.json";
    man.data = std::string("{\n  \"format\": \"LumenSave\",\n  \"version\": 1,\n  \"title_id\": \"") + kZaTitleId +
               "\",\n  \"game_version\": \"" + kZaGameVersion + "\",\n  \"created\": \"" + stamp + "\",\n  \"files\": [" + files + "]\n}\n";
    items.insert(items.begin(), man);
    fs::create_directories(dest_parent, ec);
    std::string zerr;
    if (!zip_write(dest_parent / (stamp + "-" + id + ".zip"), items, &zerr)) {
        error_ = "export failed: " + zerr;
        return false;
    }
    return true;
}

bool SlotStore::import_save_impl(const std::string &id, const fs::path &src, const std::string &stamp) {
    error_.clear();
    warning_.clear();
    source_kind_.clear();
    if (!guard(id, "import")) return false;
    const fs::path profile = find(id)->folder;
    std::error_code ec;
    if (pending_commit(profile)) {
        error_ = "a finished save commit is waiting: start the game once, close it, then import";
        return false;
    }
    // 0. What is it? Find the folder with a valid Z-A "main" in a folder, a ZIP or a JKSV / Checkpoint / Ryujinx / yuzu
    // backup. Nothing in the slot changes if this fails.
    SaveSource source;
    std::string why;
    if (!resolve_save_source(src, root_ / "_import-tmp" / stamp, &source, &why)) {
        error_ = why;
        fs::remove(root_ / "_import-tmp" / stamp, ec);
        fs::remove(root_ / "_import-tmp", ec);
        return false;
    }
    struct Cleanup {
        fs::path p;
        ~Cleanup() {
            std::error_code e;
            if (p.empty()) return;
            fs::remove_all(p, e);
            fs::remove(p.parent_path(), e);                    // <stamp>, only when empty
            fs::remove(p.parent_path().parent_path(), e);      // _import-tmp, only when empty
        }
    } cleanup{source.temp};
    warning_ = source.warning;
    source_kind_ = source.kind;

    // A slot that was never started has no account.uid yet: create one as the runtime does.
    std::string name = save_dir_name(profile);
    if (name.empty()) {
        std::string uerr;
        if (!create_account_uid(profile, &uerr)) {
            error_ = uerr;
            return false;
        }
        name = save_dir_name(profile);
        if (name.empty()) {
            error_ = "cannot read the new account.uid";
            return false;
        }
    }
    const fs::path save_root = profile / "save";
    const fs::path target = save_root / name;
    fs::create_directories(save_root, ec);

    // 1. Backup of the current save (if any). Nothing is changed before this succeeds.
    if (fs::is_directory(target, ec)) {
        const fs::path backup = root_ / "backup" / (stamp + "-import") / id / "save" / name;
        fs::create_directories(backup.parent_path(), ec);
        fs::copy(target, backup, fs::copy_options::recursive, ec);
        if (ec) {
            error_ = "backup failed, nothing changed: " + ec.message();
            return false;
        }
    }
    // 2. Stage the new save next to the target, then swap with two renames (like the game's own commit).
    const fs::path staging = save_root / (".import-" + stamp);
    fs::remove_all(staging, ec);
    fs::copy(source.root, staging, fs::copy_options::recursive, ec);
    if (ec) {
        error_ = "staging copy failed, the slot is unchanged: " + ec.message();
        fs::remove_all(staging, ec);
        return false;
    }
    const fs::path old = save_root / (".old-" + stamp);
    bool had_old = fs::exists(target, ec);
    if (had_old) {
        fs::rename(target, old, ec);
        if (ec) {
            fs::remove_all(staging, ec);
            error_ = "cannot move the current save aside: " + ec.message();
            return false;
        }
    }
    fs::rename(staging, target, ec);
    if (ec) {
        const std::string swap_err = ec.message();
        std::error_code rb;
        if (had_old) fs::rename(old, target, rb);   // put the old save back
        fs::remove_all(staging, ec);
        if (had_old && rb) error_ = "swap failed and the old save could not be put back: it is in " + old.u8string() + " and in backup";
        else error_ = "swap failed, the old save is restored: " + swap_err;
        return false;
    }
    if (had_old) fs::remove_all(old, ec);   // the backup copy made above keeps it safe
    return true;
}

bool SlotStore::export_zip(const std::string &id, const fs::path &dest_parent, const std::string &stamp) {
    try {
        return export_zip_impl(id, dest_parent, stamp);
    } catch (const std::exception &e) {
        error_ = std::string("export failed: ") + e.what();
        return false;
    }
}

bool SlotStore::import_save(const std::string &id, const fs::path &src, const std::string &stamp) {
    try {
        return import_save_impl(id, src, stamp);
    } catch (const std::exception &e) {
        error_ = std::string("import failed, check the slot: ") + e.what();
        return false;
    }
}
