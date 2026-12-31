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
#include <ctime>

#include "profile_hold.hpp"
#include "save_fs.hpp"
#include "save_importer.hpp"
#include "save_tx.hpp"
#include "za_check.hpp"
#include "zip.hpp"

#include "../lang.hpp"

namespace fs = std::filesystem;

// slots.txt format (UTF-8, one slot per line, fields separated by a tab):
//   # TotK launcher slots v1
//   <id> TAB <name> TAB <folder> TAB <adopted: 0 or 1>
namespace {

std::string random_token() {
    std::random_device rd;
    unsigned v = rd();
#ifdef _WIN32
    rand_s(&v);
#endif
    char b[12];
    std::snprintf(b, sizeof b, "%08x", v);
    return b;
}

std::string format_stamp(const std::tm &t) {
    char b[32];
    std::strftime(b, sizeof b, "%Y%m%d-%H%M%S", &t);
    return b;
}
std::tm local_tm(std::time_t t) {
    std::tm out{};
#ifdef _WIN32
    localtime_s(&out, &t);
#else
    localtime_r(&t, &out);
#endif
    return out;
}
// The game names its save-backup folders in UTC (fs_host.c); ours are local time.
std::string local_from_utc(const std::string &stamp) {
    std::tm t{};
    if (std::sscanf(stamp.c_str(), "%4d%2d%2d-%2d%2d%2d", &t.tm_year, &t.tm_mon, &t.tm_mday, &t.tm_hour, &t.tm_min, &t.tm_sec) != 6)
        return stamp;
    t.tm_year -= 1900;
    t.tm_mon -= 1;
#ifdef _WIN32
    const std::time_t u = _mkgmtime(&t);
#else
    const std::time_t u = timegm(&t);
#endif
    return u == (std::time_t)-1 ? stamp : format_stamp(local_tm(u));
}

const char *busy_text() {
    return tr("этот профиль сейчас занят другой копией игры или лаунчера, закройте её и повторите",
                "this profile is in use by another copy of the game or launcher, close it and try again");
}

const char *kHeader = "# TotK launcher slots v1";

// A rename can reach the disk before the data does: without this a power loss leaves an empty list.
bool flush_file(const fs::path &p) {
#ifdef _WIN32
    HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    const bool ok = FlushFileBuffers(h) != 0;
    CloseHandle(h);
    return ok;
#else
    (void)p;
    return true;
#endif
}

// Copies a folder to a new one; a copy that fails half way leaves nothing.
bool copy_folder(const fs::path &from, const fs::path &to, std::error_code *ec) {
    fs::create_directories(to.parent_path(), *ec);
    if (!*ec) fs::copy(from, to, fs::copy_options::recursive, *ec);
    if (!*ec) return true;
    std::error_code ignored;
    fs::remove_all(to, ignored);
    return false;
}

}  // namespace

fs::path path_inside(const fs::path &base, const fs::path &p) {
    if (!p.is_absolute()) return p;
    const fs::path r = p.lexically_relative(base);
    if (r.empty() || *r.begin() == ".." || *r.begin() == ".") return p;
    return fs::u8path(r.generic_u8string());   // .string() throws on non-ASCII with libc++
}

bool valid_slot_name(const std::string &name) {
    int letters = 0;   // UTF-8: a Russian letter is two bytes
    for (char c : name) {
        if (c == '\t' || c == '\n' || c == '\r') return false;
        if ((c & 0xC0) != 0x80) letters++;
    }
    return letters > 0 && letters <= 40;
}

SlotStore::SlotStore(fs::path root, IsRunning is_running) : root_(std::move(root)), is_running_(std::move(is_running)) {}

const Slot *SlotStore::find(const std::string &id) const {
    for (const Slot &s : slots_)
        if (s.id == id) return &s;
    return nullptr;
}

std::string SlotStore::profile_dir(const std::string &id) const {
    const Slot *s = find(id);
    return s ? s->folder.u8string() : std::string();
}

bool SlotStore::take(const fs::path &profile, ProfileHold *hold) {
    busy_ = !hold->take(profile);
    if (busy_) error_ = busy_text();
    return !busy_;
}

bool SlotStore::guard(const std::string &id, ProfileHold *hold) {
    if (!find(id)) {
        error_ = tr("такого слота нет", "there is no such slot");
        return false;
    }
    if (is_running_ && is_running_(id)) {
        error_ = tr("игра сейчас запущена, закройте её и повторите", "the game is running, close it and try again");
        return false;
    }
    return take(find(id)->folder, hold);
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
    // Numbers of removed slots stay taken: their copies are still in backup/ and _deleted/.
    std::error_code ec;
    for (std::filesystem::directory_iterator it(root_ / "backup", ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e;
        for (std::filesystem::directory_iterator u(it->path(), e), uend; !e && u != uend; u.increment(e)) {
            const std::string name = u->path().filename().u8string();
            if (name.rfind("slot-", 0) == 0) n = std::max(n, std::atoi(name.c_str() + 5));
        }
    }
    // Folders the list does not know (a lost or replaced slots.txt) keep their numbers too.
    for (std::filesystem::directory_iterator it(root_ / "slots", ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().u8string();
        if (name.rfind("slot-", 0) == 0) n = std::max(n, std::atoi(name.c_str() + 5));
    }
    for (std::filesystem::directory_iterator it(root_ / "_deleted", ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().u8string();
        const size_t at = name.rfind("slot-");
        if (at != std::string::npos) n = std::max(n, std::atoi(name.c_str() + at + 5));
    }
    return "slot-" + std::to_string(n + 1);
}

bool SlotStore::load() {
    slots_.clear();
    error_.clear();
    broken_ = false;
    std::ifstream in(root_ / "slots.txt", std::ios::binary);
    if (!in) {
        std::error_code ec;
        if (!fs::exists(root_ / "slots.txt", ec) && !ec) return true;   // no list yet: nothing registered
        error_ = tr("файл slots.txt не читается", "cannot read slots.txt");
        broken_ = true;
        return false;
    }
    std::string line;
    int lineno = 0;
    bool header = false;
    bool old_form = false;   // a path inside the game folder still written in full
    while (std::getline(in, line)) {
        lineno++;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        header |= line == kHeader;
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> f;
        std::stringstream ss(line);
        std::string part;
        while (std::getline(ss, part, '\t')) f.push_back(part);
        if (f.size() != 4) {
            error_ = tr("строка ", "line ") + std::to_string(lineno) + tr(" в slots.txt повреждена", " of slots.txt is damaged");
            slots_.clear();
            broken_ = true;
            return false;
        }
        Slot s;
        s.id = f[0];
        s.name = f[1];
        s.folder = fs::u8path(f[2]);
        if (s.folder.is_relative()) s.folder = root_.parent_path() / s.folder;
        else old_form |= path_inside(root_.parent_path(), s.folder).is_relative();
        s.adopted = f[3] == "1";
        slots_.push_back(s);
    }
    in.close();
    if (!header && slots_.empty()) {   // save() always writes the header: a power loss emptied the file
        error_ = tr("файл slots.txt пуст или повреждён", "slots.txt is empty or damaged");
        broken_ = true;
        return false;
    }
    if (old_form) save(), error_.clear();   // rewritten now: after the game folder moves the full paths are no use
    recovery_ = recover();
    return true;
}

std::filesystem::path SlotStore::rescue_dir(const std::string &id) const {
    return root_ / "backup" / (format_stamp(local_tm(std::time(nullptr))) + "-recovered-" + random_token()) / id / "save";
}

bool SlotStore::import_unfinished(const std::string &id) const {
    const Slot *s = find(id);
    std::error_code ec;
    return s && fs::exists(s->folder / "save-import.journal", ec);
}

std::string SlotStore::recover() {
    std::string all;
    for (const Slot &s : slots_) {
        if (is_running_ && is_running_(s.id)) continue;
        std::string note, err;
        const fs::path rescue = rescue_dir(s.id);
        if (!import_unfinished(s.id)) continue;
        ProfileHold hold;
        if (!hold.take(s.folder)) {
            all += s.name + ": " + busy_text() + ". ";
            continue;
        }
        if (!save_tx_recover(s.folder, rescue, &note, &err)) all += s.name + ": " + err + " ";
        else if (!note.empty()) all += s.name + ": " + note + " ";
    }
    return all;
}

bool SlotStore::recover_folder(const fs::path &folder, std::string *note) {
    std::string err;
    std::error_code ec;
    ProfileHold hold;
    if (!fs::exists(folder / "save-import.journal", ec)) {
        if (ec) *note = tr("Не удалось проверить журнал импорта: ", "Could not check the import journal: ") + ec.message();
        else note->clear();
        return !ec;
    }
    if (!hold.take(folder)) {
        *note = busy_text();
        return false;
    }
    if (save_tx_recover(folder, rescue_dir("unlisted"), note, &err)) return true;
    *note = err;
    return false;
}

// A list that could not be read is never written over: its slots would be forgotten.
bool SlotStore::list_broken() {
    if (broken_) error_ = tr("файл slots.txt не прочитан: исправьте или переименуйте его и перезапустите лаунчер",
                "slots.txt was not read: fix or rename it and restart the launcher");
    return broken_;
}

bool SlotStore::save() {
    error_.clear();
    if (list_broken()) return false;
    std::error_code ec;
    fs::create_directories(root_, ec);
    if (ec) {
        error_ = tr("не удалось создать папку ", "could not create folder ") + root_.u8string();
        return false;
    }
    const fs::path tmp = root_ / "slots.txt.tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            error_ = tr("не удалось записать ", "could not write ") + tmp.u8string();
            return false;
        }
        out << kHeader << "\n";
        for (const Slot &s : slots_)
            out << s.id << '\t' << s.name << '\t' << path_inside(root_.parent_path(), s.folder).u8string() << '\t' << (s.adopted ? "1" : "0") << "\n";
        out.close();   // a full disk shows up only when the buffer is written out
        if (!out || !flush_file(tmp)) {
            error_ = tr("не удалось записать ", "could not write ") + tmp.u8string();
            return false;
        }
    }
    fs::rename(tmp, root_ / "slots.txt", ec);   // replaces the old list in one step
    if (ec) {
        error_ = tr("не удалось заменить slots.txt", "could not replace slots.txt");
        return false;
    }
    return true;
}

bool SlotStore::adopt_existing(const fs::path &profile_dir, const std::string &name, const std::string &stamp) {
    error_.clear();
    if (list_broken()) return false;
    if (!valid_slot_name(name)) {
        error_ = tr("недопустимое название слота", "invalid slot name");
        return false;
    }
    std::error_code ec;
    if (!fs::is_directory(profile_dir, ec)) {
        error_ = tr("папка профиля не найдена: ", "profile folder not found: ") + profile_dir.u8string();
        return false;
    }
    if (lists_folder(profile_dir)) {
        error_ = tr("эта папка уже есть в списке слотов", "this folder is already in the slot list");
        return false;
    }
    ProfileHold hold;
    if (!take(profile_dir, &hold)) return false;
    // Backup first. The original folder is never moved or edited.
    const fs::path backup = root_ / "backup" / (stamp + "-migrate");
    if (fs::exists(backup, ec)) {
        error_ = tr("такая папка уже есть: ", "that folder already exists: ") + backup.u8string();
        return false;
    }
    if (!copy_folder(profile_dir, backup, &ec)) {
        error_ = tr("не удалось сделать копию, ничего не изменено: ", "could not make a copy, nothing was changed: ") + ec.message();
        return false;
    }
    Slot s;
    s.id = profile_id();
    s.name = name;
    s.folder = fs::absolute(profile_dir);
    s.adopted = true;
    slots_.push_back(s);
    if (save()) return true;
    slots_.pop_back();
    fs::remove_all(backup, ec);
    return false;
}

bool SlotStore::lists_folder(const fs::path &folder) const {
    for (const Slot &s : slots_) {
        std::error_code ec;
        if (s.folder == folder || fs::equivalent(s.folder, folder, ec)) return true;
    }
    return false;
}

// The profile folder is slot-1, also when it comes back to the list: its earlier copies are filed under that number.
std::string SlotStore::profile_id() const {
    const std::string id = "slot-1", tail = "-" + id;
    std::error_code ec;
    if (find(id) || fs::exists(root_ / "slots" / id, ec)) return new_id();
    for (fs::directory_iterator it(root_ / "_deleted", ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().u8string();
        if (name.size() > tail.size() && name.compare(name.size() - tail.size(), tail.size(), tail) == 0) return new_id();
    }
    return id;
}

bool SlotStore::create(const std::string &name) {
    error_.clear();
    if (list_broken()) return false;
    if (!valid_slot_name(name)) {
        error_ = tr("недопустимое название слота", "invalid slot name");
        return false;
    }
    const std::string id = new_id();
    const fs::path folder = root_ / "slots" / id;
    std::error_code ec;
    if (fs::exists(folder, ec)) {
        error_ = tr("такая папка уже есть: ", "that folder already exists: ") + folder.u8string();
        return false;
    }
    fs::create_directories(folder, ec);
    if (ec) {
        error_ = tr("не удалось создать папку ", "could not create folder ") + folder.u8string();
        return false;
    }
    slots_.push_back(Slot{id, name, folder, false});
    if (save()) return true;
    slots_.pop_back();
    fs::remove(folder, ec);
    return false;
}

bool SlotStore::rename(const std::string &id, const std::string &name) {
    error_.clear();
    if (!valid_slot_name(name)) {
        error_ = tr("недопустимое название слота", "invalid slot name");
        return false;
    }
    if (!find(id)) {
        error_ = tr("такого слота нет", "there is no such slot");
        return false;
    }
    for (Slot &s : slots_)
        if (s.id == id) s.name = name;
    return save();   // the folder is not touched, so a running game is no problem for a rename
}

bool SlotStore::remove(const std::string &id, const std::string &typed_name, const std::string &stamp) {
    error_.clear();
    ProfileHold hold;
    if (!guard(id, &hold)) return false;
    const Slot *s = find(id);
    if (typed_name != s->name) {
        error_ = tr("чтобы удалить слот, впишите в поле «Название» его точное название",
                "to delete a slot, type its exact name in the “Name” field");
        return false;
    }
    std::error_code ec;
    const fs::path dest = root_ / "_deleted" / (stamp + "-" + id);
    if (!s->adopted) {
        fs::create_directories(dest.parent_path(), ec);
        hold.drop();   // Windows renames no folder with an open file in it; a game starting now has one open and wins
        fs::rename(s->folder, dest, ec);   // same volume: one step, nothing copied
        if (ec) {
            error_ = tr("не удалось переместить папку в _deleted: ", "could not move the folder to _deleted: ") + ec.message();
            return false;
        }
    }
    // An adopted slot keeps its folder: the player's existing save is never moved away by this action.
    const std::vector<Slot> before = slots_;
    for (size_t i = 0; i < slots_.size(); i++)
        if (slots_[i].id == id) {
            slots_.erase(slots_.begin() + i);
            break;
        }
    if (save()) return true;
    slots_ = before;   // slots.txt still lists the slot, so its folder goes back too
    if (const Slot *kept = find(id); kept && !kept->adopted) {
        fs::rename(dest, kept->folder, ec);
        if (ec) error_ += tr("; папка слота осталась в ", "; the slot's folder stayed in ") + dest.u8string();
    }
    return false;
}

bool SlotStore::duplicate(const std::string &id, const std::string &name) {
    error_.clear();
    if (!valid_slot_name(name)) {
        error_ = tr("недопустимое название слота", "invalid slot name");
        return false;
    }
    ProfileHold hold;
    if (!guard(id, &hold)) return false;
    const Slot *src = find(id);
    const std::string new_slot = new_id();
    const fs::path dest = root_ / "slots" / new_slot;
    std::error_code ec;
    if (fs::exists(dest, ec)) {
        error_ = tr("такая папка уже есть: ", "that folder already exists: ") + dest.u8string();
        return false;
    }
    if (!copy_folder(src->folder, dest, &ec)) {
        error_ = tr("не удалось скопировать: ", "could not copy: ") + ec.message();
        return false;
    }
    slots_.push_back(Slot{new_slot, name, dest, false});
    if (save()) return true;
    slots_.pop_back();
    fs::remove_all(dest, ec);
    return false;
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
    ProfileHold hold;
    if (!guard(id, &hold)) return false;
    const fs::path profile = find(id)->folder;
    std::string note, rerr;
    if (!save_tx_recover(profile, rescue_dir(id), &note, &rerr)) {
        error_ = rerr;
        return false;
    }
    if (pending_commit(profile)) {
        error_ = tr("есть недописанное сохранение: запустите игру, закройте её и повторите экспорт",
                "there is a half-written save: start the game, close it and export again");
        return false;
    }
    const std::string name = save_dir_name(profile);
    if (name.empty()) {
        error_ = tr("в этом слоте нет account.uid: сначала один раз запустите игру",
                "this slot has no account.uid: start the game once first");
        return false;
    }
    const fs::path src = profile / "save" / name;
    std::error_code ec;
    if (!fs::is_directory(src, ec)) {
        error_ = tr("в этом слоте ещё нет сохранения", "this slot has no save yet");
        return false;
    }
    const fs::path dest = dest_parent / (stamp + "-" + id + "-export");
    if (fs::exists(dest, ec)) {
        error_ = tr("папка для экспорта уже есть: ", "the export folder already exists: ") + dest.u8string();
        return false;
    }
    std::string why;
    if (!copy_save_tree(src, dest, &why)) {
        error_ = tr("не удалось экспортировать: ", "could not export: ") + why;
        fs::remove_all(dest, ec);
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
            if (err) *err = tr("не удалось создать account.uid", "could not create account.uid");
            fs::remove(tmp, ec);
            return false;
        }
    }
    fs::rename(tmp, profile / "account.uid", ec);
    if (ec) {
        fs::remove(tmp, ec);
        if (err) *err = tr("не удалось создать account.uid: ", "could not create account.uid: ") + ec.message();
        return false;
    }
    return true;
}

bool SlotStore::export_zip_impl(const std::string &id, const fs::path &dest_parent, const std::string &stamp) {
    error_.clear();
    ProfileHold hold;
    if (!guard(id, &hold)) return false;
    const fs::path profile = find(id)->folder;
    std::string note, rerr;
    if (!save_tx_recover(profile, rescue_dir(id), &note, &rerr)) {
        error_ = rerr;
        return false;
    }
    if (pending_commit(profile)) {
        error_ = tr("есть недописанное сохранение: запустите игру, закройте её и повторите экспорт",
                "there is a half-written save: start the game, close it and export again");
        return false;
    }
    const std::string name = save_dir_name(profile);
    const fs::path src = profile / "save" / name;
    std::error_code ec;
    if (name.empty() || !fs::is_directory(src, ec)) {
        error_ = tr("в этом слоте ещё нет сохранения: сначала один раз запустите игру",
                "this slot has no save yet: start the game once first");
        return false;
    }
    const ZaCheck check = za_check_main(src / "main");
    if (!check.ok) {
        error_ = tr("в сохранении слота нет исправного файла main, ничего не экспортировано: ",
                "the slot's save has no valid main file, nothing was exported: ") + check.error;
        return false;
    }
    std::vector<TreeEntry> tree;
    std::string why;
    if (!list_save_files(src, &tree, &why)) {
        error_ = tr("не удалось экспортировать: ", "could not export: ") + why;
        return false;
    }
    std::vector<ZipItem> items;
    std::string files, entries;
    for (const TreeEntry &f : tree) {
        ZipItem it;
        it.name = "save/" + f.rel;
        it.src = f.abs;
        items.push_back(it);
        std::string hash;
        if (!file_sha256(f.abs, &hash)) {
            error_ = tr("не удалось экспортировать: не читается ", "could not export: cannot read ") + f.rel;
            return false;
        }
        if (!files.empty()) files += ", ";
        files += "\"" + f.rel + "\"";
        if (!entries.empty()) entries += ",\n    ";
        entries += "{\"path\": \"" + it.name + "\", \"size\": " + std::to_string(f.size) + ", \"sha256\": \"" + hash + "\"}";
    }
    ZipItem man;
    man.name = "manifest.json";
    // No account UID: it is the machine's, not the save's.
    man.data = std::string("{\n  \"format\": \"LumenSave\",\n  \"version\": 2,\n  \"title_id\": \"") + kZaTitleId +
               "\",\n  \"game_version\": \"" + kZaGameVersion + "\",\n  \"save_revision\": " + std::to_string(check.revision) +
               ",\n  \"created\": \"" + stamp + "\",\n  \"files\": [" + files + "],\n  \"entries\": [\n    " + entries + "\n  ]\n}\n";
    items.insert(items.begin(), man);
    fs::create_directories(dest_parent, ec);
    std::string zerr;
    if (!zip_write(dest_parent / (stamp + "-" + id + ".zip"), items, &zerr)) {
        error_ = tr("не удалось экспортировать: ", "could not export: ") + zerr;
        return false;
    }
    return true;
}

bool SlotStore::import_save_impl(const std::string &id, const fs::path &src, const std::string &stamp) {
    error_.clear();
    warning_.clear();
    source_kind_.clear();
    ProfileHold hold;
    if (!guard(id, &hold)) return false;
    const fs::path profile = find(id)->folder;
    const std::string token = stamp + "-" + random_token();
    const fs::path backup = root_ / "backup" / (stamp + "-import-" + token.substr(stamp.size() + 1)) / id;
    std::error_code ec;
    std::string note, why;
    if (!save_tx_recover(profile, rescue_dir(id), &note, &why)) {
        error_ = why;
        return false;
    }
    if (pending_commit(profile)) {
        error_ = tr("есть недописанное сохранение: запустите игру, закройте её и повторите импорт",
                "there is a half-written save: start the game, close it and import again");
        return false;
    }
    // What is it? Find the folder with a valid Z-A "main" in a folder, a ZIP or a JKSV / Checkpoint / Ryujinx / yuzu
    // backup. Nothing in the slot changes if this fails.
    SaveSource source;
    const fs::path tmp = root_ / "_import-tmp" / token;
    if (!resolve_save_source(src, tmp, &source, &why)) {
        error_ = why;
        fs::remove(tmp, ec);
        fs::remove(root_ / "_import-tmp", ec);
        return false;
    }
    struct Cleanup {
        fs::path p;
        ~Cleanup() {
            std::error_code e;
            if (p.empty()) return;
            fs::remove_all(p, e);
            fs::remove(p.parent_path(), e);                    // <token>, only when empty
            fs::remove(p.parent_path().parent_path(), e);      // _import-tmp, only when empty
        }
    } cleanup{source.temp};
    warning_ = note.empty() ? source.warning : note + " " + source.warning;
    source_kind_ = source.kind;
    if (!save_tx_install(profile, source.root, backup, token, &why)) {
        error_ = why;
        return false;
    }
    return true;
}

std::vector<SaveCopy> SlotStore::save_copies(const std::string &id) const {
    std::vector<SaveCopy> out;
    const Slot *s = find(id);
    if (!s) return out;
    std::error_code ec;
    auto add = [&](const fs::path &dir, const std::string &label, const char *origin) {
        std::error_code e;
        if (!fs::is_regular_file(dir / "main", e)) return;
        out.push_back({dir, label, origin});
    };
    // Copies made by imports: <root>/backup/<stamp>-import-*/<id>/save/<uid>/
    for (fs::directory_iterator it(root_ / "backup", ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e;
        const std::string label = it->path().filename().u8string();
        for (fs::directory_iterator u(it->path() / id / "save", e), uend; !e && u != uend; u.increment(e))
            add(u->path(), label.substr(0, 15),
                label.find("-recovered-") != std::string::npos ? tr("убрано после сбоя", "removed after a failure") : tr("перед импортом",
                "before import"));
        // A save moved aside by a rollback (save_tx_recover): it must stay visible so it can be restored.
        std::error_code er;
        for (fs::directory_iterator r(it->path() / id / "rescue", er), rend; !er && r != rend; r.increment(er))
            add(r->path(), label.substr(0, 15), tr("спасено при откате", "saved during rollback"));
    }
    // Copies taken before a new build first started (backup.hpp): <profile>/backups/save-<stamp>/{save,save-tx}. A
    // finished commit waiting in save-tx/ready-<n> was newer than save/<uid>.
    for (fs::directory_iterator it(s->folder / "backups", ec), end; !ec && it != end; it.increment(ec)) {
        const std::string label = it->path().filename().u8string();
        if (label.rfind("save-", 0) != 0) continue;
        std::error_code e;
        fs::path newest;
        for (fs::directory_iterator r(it->path() / "save-tx", e), rend; !e && r != rend; r.increment(e)) {
            const std::string name = r->path().filename().u8string();
            if (name.rfind("ready-", 0) == 0 && (newest.empty() || name > newest.filename().u8string())) newest = r->path();
        }
        std::error_code er;
        for (fs::directory_iterator u(it->path() / "save", er), uend; newest.empty() && !er && u != uend; u.increment(er))
            add(u->path(), label.substr(5, 15), tr("перед обновлением", "before update"));
        if (!newest.empty()) add(newest, label.substr(5, 15), tr("перед обновлением", "before update"));
    }
    ec.clear();
    // The game's own copies: <profile>/save-backup/<stamp>/, and unfinished-<stamp>/, a first save that was cut off
    // (fs_host.c new_set_aside; an import checks it like any other source).
    for (fs::directory_iterator it(s->folder / "save-backup", ec), end; !ec && it != end; it.increment(ec)) {
        std::string label = it->path().filename().u8string();
        const std::string cut = "unfinished-";
        const bool unfinished = label.rfind(cut, 0) == 0;
        if (unfinished) label.erase(0, cut.size());
        add(it->path(), local_from_utc(label.substr(0, 15)), unfinished ? tr("недописанная", "half-written") : tr("копия игры",
                "game's own copy"));
    }
    std::sort(out.begin(), out.end(), [](const SaveCopy &a, const SaveCopy &b) { return a.stamp > b.stamp; });
    return out;
}

bool SlotStore::export_zip(const std::string &id, const fs::path &dest_parent, const std::string &stamp) {
    try {
        return export_zip_impl(id, dest_parent, stamp);
    } catch (const std::exception &e) {
        error_ = std::string(tr("не удалось экспортировать: ", "could not export: ")) + e.what();
        return false;
    }
}

bool SlotStore::import_save(const std::string &id, const fs::path &src, const std::string &stamp) {
    try {
        return import_save_impl(id, src, stamp);
    } catch (const std::exception &e) {
        error_ = std::string(tr("не удалось импортировать, проверьте слот: ", "could not import, check the slot: ")) + e.what();
        return false;
    }
}
