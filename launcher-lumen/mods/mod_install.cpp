#include "mod_install.hpp"

#include <algorithm>
#include <cwctype>
#include <map>
#include <set>
#ifdef _WIN32
#include <windows.h>
#endif

#include "mod_zip.hpp"

namespace fs = std::filesystem;

namespace mods {
namespace {

const char *const kTitle = "0100f43008c44000";   // Pokémon Legends: Z-A, lower case (runtime/mods.c)

std::string lower(std::string s) {
    for (char &c : s)
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return s;
}

// Case folding as Windows compares names.
std::wstring folded(const std::string &utf8) {
    std::wstring w = fs::u8path(utf8).generic_wstring();
#ifdef _WIN32
    CharUpperBuffW(&w[0], (DWORD)w.size());
#else
    for (wchar_t &c : w) c = (wchar_t)towupper(c);
#endif
    return w;
}

// CON, NUL, COM1 and the other names Windows keeps for devices, with any extension.
bool device_name(const std::string &part) {
    std::string s = lower(part.substr(0, part.find('.')));
    while (!s.empty() && s.back() == ' ') s.pop_back();
    if (s == "con" || s == "prn" || s == "aux" || s == "nul") return true;
    return s.size() == 4 && (s.compare(0, 3, "com") == 0 || s.compare(0, 3, "lpt") == 0) && s[3] >= '0' && s[3] <= '9';
}

// The parts of an entry's name; false when it could leave the destination or Windows would not keep it as written.
bool split(const std::string &name, std::vector<std::string> *parts) {
    parts->clear();
    if (name.empty() || name[0] == '/' || name.size() > 1024) return false;
    for (size_t i = 0; i <= name.size();) {
        size_t j = name.find('/', i);
        if (j == std::string::npos) j = name.size();
        const std::string part = name.substr(i, j - i);
        i = j + 1;
        if (part.empty() || part == ".") continue;
        if (part == ".." || part.back() == ' ' || part.back() == '.' || part.size() > 200 || device_name(part))
            return false;
        for (unsigned char c : part)
            if (c < 0x20 || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') return false;
        parts->push_back(part);
    }
    return parts->size() <= 32;
}

bool title_id(const std::string &s) {
    return s.size() == 16 && s.compare(0, 2, "01") == 0 &&
           s.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos;
}

bool part_name(const std::string &s) { return s == "romfs" || s == "romfslite" || s == "exefs"; }

// Where the mod's root ends in a path: the number of leading parts above it, or -1. *other: the path is another game's.
int root_depth(const std::vector<std::string> &p, size_t dirs, bool *other) {
    for (size_t i = 0; i < dirs && i <= 4; i++) {
        const std::string s = lower(p[i]), next = i + 1 < dirs ? lower(p[i + 1]) : "";
        if (part_name(s)) return (int)i;
        if (s == "atmosphere" && (next == "contents" || next == "exefs_patches")) {
            if (next == "contents" && i + 2 < dirs && lower(p[i + 2]) != kTitle) *other = true;
            return (int)i;
        }
        if (s == "contents" && title_id(next)) {
            *other = next != kTitle;
            return (int)i;
        }
        if (title_id(s) && part_name(next)) {
            *other = s != kTitle;
            return (int)i;
        }
    }
    return -1;
}

// A program or script Windows would run on a double click. A game mod has no use for one.
bool program_name(const std::string &leaf) {
    static const char *const kExt[] = {"exe", "dll", "com", "scr", "bat", "cmd", "ps1", "psm1", "vbs", "vbe", "js",
                                       "jse", "wsf", "wsh", "hta", "msi", "msp", "msix", "cpl", "sys", "lnk", "url",
                                       "pif", "reg", "jar", "sh", "py", "pyw", "scf", "inf", "chm", "appx", "gadget"};
    const size_t dot = leaf.rfind('.');
    if (dot == std::string::npos) return false;
    const std::string ext = lower(leaf.substr(dot + 1));
    for (const char *e : kExt)
        if (ext == e) return true;
    return false;
}

// Files a packer leaves behind; a macOS archive's __MACOSX mirrors the tree and would pass for a second mod.
bool junk(const std::vector<std::string> &p) {
    for (const std::string &s : p)
        if (s == "__MACOSX") return true;
    const std::string leaf = lower(p.back());
    return leaf == ".ds_store" || leaf == "thumbs.db" || leaf == "desktop.ini" || leaf.compare(0, 2, "._") == 0;
}

// A folder name for mods/: the characters Windows and lumen.ini's lists refuse become spaces.
std::string folder_name(const std::string &raw) {
    std::string o;
    for (unsigned char c : raw) {
        const bool bad = c < 0x20 || std::string("<>:\"/\\|?*;#").find((char)c) != std::string::npos;
        if (!bad) o.push_back((char)c);
        else if (!o.empty() && o.back() != ' ') o.push_back(' ');
    }
    if (o.size() > 80) {
        size_t n = 80;
        while (n && ((unsigned char)o[n] & 0xC0) == 0x80) n--;   // not inside a UTF-8 character
        o.resize(n);
    }
    while (!o.empty() && (o.back() == ' ' || o.back() == '.')) o.pop_back();
    while (!o.empty() && (o.front() == ' ' || o.front() == '.')) o.erase(o.begin());
    if (o.empty() || device_name(o)) o = "Mod";
    return o;
}

// A wrapper folder that says nothing about the mod.
bool generic_name(const std::string &s) {
    const std::string l = lower(s);
    return title_id(s) || l == "mod" || l == "mods" || l == "release" || l == "sd" || l == "sdcard" || l == "switch" ||
           l == "files" || l == "data" || l == "output";
}

// Beside mods, not in it: a folder left by a crash must not show up as a mod.
fs::path staging_of(const fs::path &mods_dir) {
    fs::path mods = fs::absolute(mods_dir).lexically_normal();
    if (!mods.has_filename()) mods = mods.parent_path();   // "D:\\mods\\": parent_path only takes the separator off
    return mods.parent_path() / "mods-staging";
}

struct File {
    size_t entry;
    int item;
    std::string rel;   // path inside the mod's folder
    bool dir;
};

struct Scan {
    Plan plan;
    std::vector<File> files;
};

Status of(ModZipStatus s) {
    switch (s) {
    case ModZipStatus::ok: return Status::ok;
    case ModZipStatus::io: return Status::unreadable;
    case ModZipStatus::too_big: return Status::too_big;
    case ModZipStatus::unsupported: return Status::encrypted;
    case ModZipStatus::cancelled: return Status::cancelled;
    default: return Status::corrupt;
    }
}

void scan(const fs::path &zip_path, const fs::path &mods_dir, ModZip &zip, Scan *out) {
    Plan &plan = out->plan;
    auto fail = [&](Status s, const std::string &what = "") {
        plan.status = s;
        plan.detail = what;
        plan.items.clear();
        out->files.clear();
    };
    if (lower(zip_path.extension().u8string()) != ".zip") return fail(Status::not_zip);
    if (const ModZipStatus zs = zip.open(zip_path, kMaxEntries); zs != ModZipStatus::ok) return fail(of(zs));

    // every name is checked before anything else: one bad entry refuses the archive
    const auto &entries = zip.entries();
    std::vector<std::vector<std::string>> parts(entries.size());
    for (size_t i = 0; i < entries.size(); i++) {
        const ModZipEntry &e = entries[i];
        if (e.is_link || !split(e.name, &parts[i])) return fail(Status::unsafe, e.name);
    }

    std::map<std::wstring, int> roots;   // folded root -> item
    std::vector<std::string> root_text;
    bool other_game = false;
    auto join = [](const std::vector<std::string> &p, size_t from, size_t to) {
        std::string s;
        for (size_t k = from; k < to; k++) s += (s.empty() ? "" : "/") + p[k];
        return s;
    };
    for (size_t i = 0; i < entries.size(); i++) {
        const auto &p = parts[i];
        if (p.empty() || junk(p)) continue;
        bool other = false;
        const int d = root_depth(p, p.size() - (entries[i].is_dir ? 0 : 1), &other);
        other_game = other_game || other;
        if (d < 0 || other) continue;
        const std::string root = join(p, 0, (size_t)d);
        if (roots.emplace(folded(root), (int)root_text.size()).second) root_text.push_back(root);
    }
    // a root inside another root belongs to the outer one
    std::vector<std::string> keep;
    std::sort(root_text.begin(), root_text.end(), [](const std::string &a, const std::string &b) {
        return a.size() != b.size() ? a.size() < b.size() : a < b;
    });
    std::vector<std::wstring> keys;
    for (const std::string &r : root_text) {
        const std::wstring k = folded(r);
        bool inside = false;
        for (const std::wstring &o : keys) inside = inside || o.empty() || k.compare(0, o.size() + 1, o + L"/") == 0;
        if (!inside) keys.push_back(k), keep.push_back(r);
    }
    if (keep.empty()) return fail(other_game ? Status::other_game : Status::no_mod);
    if (keep.size() > 64) return fail(Status::too_big);

    const std::string stem = zip_path.stem().u8string();
    std::set<std::wstring> used;
    for (const std::string &r : keep) {
        const std::string leaf = r.substr(r.find_last_of('/') + 1);
        std::string name = folder_name(!r.empty() && !generic_name(leaf) ? leaf : stem);
        for (int n = 2; !used.insert(folded(name)).second; n++)
            name = folder_name(!r.empty() && !generic_name(leaf) ? leaf : stem) + " (" + std::to_string(n) + ")";
        Item it;
        it.name = name;
        it.root = r;
        plan.items.push_back(std::move(it));
    }

    std::vector<std::set<std::wstring>> seen(plan.items.size()), dirs(plan.items.size());
    for (size_t i = 0; i < entries.size(); i++) {
        const auto &p = parts[i];
        const ModZipEntry &e = entries[i];
        if (p.empty() || junk(p)) continue;
        bool other = false;
        root_depth(p, p.size() - (e.is_dir ? 0 : 1), &other);
        if (other) continue;
        const std::wstring whole = folded(join(p, 0, p.size()));
        int item = -1;
        for (size_t k = 0; k < keys.size(); k++)
            if (keys[k].empty() || whole.compare(0, keys[k].size() + 1, keys[k] + L"/") == 0) item = (int)k;
        if (!e.is_dir && program_name(p.back())) {
            plan.blocked.push_back(join(p, 0, p.size()));
            continue;
        }
        if (item < 0) continue;
        Item &it = plan.items[item];
        const size_t skip = it.root.empty() ? 0 : (size_t)std::count(it.root.begin(), it.root.end(), '/') + 1;
        const std::string rel = join(p, skip, p.size());
        if (rel.empty()) continue;
        // every folder on the way is a folder, not also a file
        std::wstring key = folded(rel);
        for (size_t at = key.find(L'/'); at != std::wstring::npos; at = key.find(L'/', at + 1)) {
            if (seen[item].count(key.substr(0, at))) return fail(Status::unsafe, e.name);
            dirs[item].insert(key.substr(0, at));
        }
        if (e.is_dir) {
            if (seen[item].count(key)) return fail(Status::unsafe, e.name);
            dirs[item].insert(key);
        } else {
            if (dirs[item].count(key) || !seen[item].insert(key).second) return fail(Status::unsafe, e.name);
            if (e.encrypted || (e.method != 0 && e.method != 8)) return fail(Status::encrypted, e.name);
            if (e.uncomp_size > kMaxUnpacked - plan.bytes) return fail(Status::too_big);
            plan.bytes += e.uncomp_size;
            it.bytes += e.uncomp_size;
            it.files++;
            for (size_t k = skip; k + 1 < p.size(); k++) {
                const std::string s = lower(p[k]);
                if (s == "romfs" || s == "romfslite") { it.romfs = true; break; }
                if (s == "exefs" || s == "exefs_patches") { it.code = true; break; }
            }
        }
        out->files.push_back({i, item, rel, e.is_dir});
    }
    bool any = false;
    for (Item &it : plan.items) any = any || it.files;
    if (!any) return fail(other_game ? Status::other_game : Status::no_mod);

    std::error_code ec;
    for (Item &it : plan.items) {
        it.exists = fs::exists(fs::symlink_status(mods_dir / fs::u8path(it.name), ec)) ||
                    fs::exists(fs::symlink_status(staging_of(mods_dir) / "old" / fs::u8path(it.name), ec));
        it.install = it.files && !it.exists;
    }
    plan.status = Status::ok;
}

bool is_link(const fs::path &p) {
#ifdef _WIN32
    // junctions and symbolic links only (name surrogates): a cloud placeholder is a reparse point too, but is the folder
    WIN32_FIND_DATAW fd;
    const HANDLE h = FindFirstFileW(p.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    FindClose(h);
    return (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(fd.dwReserved0);
#else
    std::error_code ec;
    return fs::is_symlink(fs::symlink_status(p, ec));
#endif
}

// Removes a tree without following links or junctions: a link goes, what it points to stays.
bool remove_tree(const fs::path &p) {
    std::error_code ec;
    if (is_link(p)) {
#ifdef _WIN32
        return RemoveDirectoryW(p.c_str()) || DeleteFileW(p.c_str());
#else
        return fs::remove(p, ec);
#endif
    }
    if (fs::is_directory(p, ec)) {
        std::vector<fs::path> inside;
        for (fs::directory_iterator it(p, ec), end; !ec && it != end; it.increment(ec)) inside.push_back(it->path());
        for (const fs::path &c : inside)
            if (!remove_tree(c)) return false;
    }
#ifdef _WIN32
    SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL);
#endif
    fs::remove(p, ec);
    return !ec;
}

Result apply_impl(const fs::path &zip_path, const fs::path &mods_dir, const Plan &choice, Progress *progress) {
    Result res;
    auto fail = [&](Status s, const std::string &what = "") {
        res.status = s;
        res.detail = what;
        return res;
    };
    const Result recovery = recover_interrupted(mods_dir);
    if (recovery.status != Status::ok) return recovery;
    ModZip zip;
    Scan sc;
    scan(zip_path, mods_dir, zip, &sc);
    Plan &plan = sc.plan;
    if (plan.status != Status::ok) return fail(plan.status, plan.detail);
    // the archive may have changed since the player looked at it
    if (plan.items.size() != choice.items.size()) return fail(Status::corrupt);
    uint64_t need = 0;
    for (size_t i = 0; i < plan.items.size(); i++) {
        Item &it = plan.items[i];
        const Item &c = choice.items[i];
        if (it.root != c.root || it.name != c.name) return fail(Status::corrupt);
        // something that appeared under this name since then is not the player's to lose unasked
        it.install = c.install && it.files && (c.exists || !it.exists);
        if (it.install) need += it.bytes;
    }

    std::error_code ec;
    fs::create_directories(mods_dir, ec);
    if (ec) return fail(Status::write_failed, mods_dir.u8string());
    const fs::space_info space = fs::space(mods_dir, ec);
    if (!ec && space.available != (uintmax_t)-1 && space.available < need + (256u << 20)) return fail(Status::no_space);

    const fs::path staging = staging_of(mods_dir);
    if (fs::exists(fs::symlink_status(staging, ec)) && !remove_tree(staging))
        return fail(Status::write_failed, staging.u8string());
    fs::create_directories(staging / "old", ec);
    if (ec) return fail(Status::write_failed, staging.u8string());

    auto stop = [&](Status s, const std::string &what) {
        remove_tree(staging);
        return fail(s, what);
    };
    auto wrote = [&](uint64_t n) {
        if (progress) progress->done += n;
        return !progress || !progress->cancel;
    };
    for (const File &f : sc.files) {
        if (!plan.items[f.item].install) continue;
        if (progress && progress->cancel) return stop(Status::cancelled, "");
        // a short staging name: the path is no longer than the one in mods
        const fs::path target = staging / std::to_string(f.item) / fs::u8path(f.rel);
        fs::create_directories(f.dir ? target : target.parent_path(), ec);
        if (ec) return stop(Status::write_failed, f.rel);
        if (f.dir) continue;
        const ModZipStatus zs = zip.extract(f.entry, target, wrote);
        if (zs != ModZipStatus::ok)
            return stop(zs == ModZipStatus::io ? Status::write_failed : of(zs), zip.entries()[f.entry].name);
    }

    for (size_t i = 0; i < plan.items.size(); i++) {
        const Item &it = plan.items[i];
        if (!it.install) continue;
        const fs::path fresh = staging / std::to_string(i), dst = mods_dir / fs::u8path(it.name),
                       old = staging / "old" / fs::u8path(it.name);
        const bool had = fs::exists(fs::symlink_status(dst, ec));
        if (had) {
            fs::rename(dst, old, ec);
            if (ec) return stop(Status::write_failed, it.name);
        }
        fs::rename(fresh, dst, ec);
        if (ec) {
            std::error_code back;
            if (had) fs::rename(old, dst, back);
            if (back) return fail(Status::write_failed, old.u8string());   // keep staging: the old mod is in it
            return stop(Status::write_failed, it.name);
        }
        res.installed.push_back(it.name);
    }
    remove_tree(staging);
    return res;
}

}  // namespace

// Only restore missing destinations; a published replacement wins. Never delete staging here.
Result recover_interrupted(const fs::path &mods_dir) {
    Result r;
    auto fail = [&](const fs::path &p) {
        r.status = Status::write_failed;
        r.detail = p.u8string();
        return r;
    };
    const fs::path staging = staging_of(mods_dir), old = staging / "old";
    std::error_code ec;
    if (is_link(staging) || is_link(old)) return fail(staging);
    auto st = fs::symlink_status(old, ec);
    if (st.type() == fs::file_type::not_found) return r;
    if (ec || !fs::is_directory(st)) return fail(old);
    std::vector<fs::path> left;
    for (fs::directory_iterator it(old, ec), end; !ec && it != end; it.increment(ec))
        left.push_back(it->path());
    if (ec) return fail(old);
    for (const fs::path &p : left) {
        const fs::path dst = mods_dir / p.filename();
        auto d = fs::symlink_status(dst, ec);
        if (d.type() != fs::file_type::not_found) {
            if (ec || !fs::exists(d)) return fail(dst);
            continue;
        }
        fs::create_directories(mods_dir, ec);
        if (ec) return fail(mods_dir);
        fs::rename(p, dst, ec);
        if (ec) return fail(p);
    }
    return r;
}

Plan probe(const fs::path &zip_path, const fs::path &mods_dir) {
    try {
        ModZip zip;
        Scan sc;
        scan(zip_path, mods_dir, zip, &sc);
        return sc.plan;
    } catch (const std::exception &e) {
        Plan p;
        p.status = Status::unreadable;
        p.detail = e.what();
        return p;
    }
}

Result apply(const fs::path &zip_path, const fs::path &mods_dir, const Plan &choice, Progress *progress) {
    try {
        return apply_impl(zip_path, mods_dir, choice, progress);
    } catch (const std::exception &e) {
        Result r;
        r.status = Status::write_failed;
        r.detail = e.what();
        return r;
    }
}

}  // namespace mods
