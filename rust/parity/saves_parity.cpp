// PARITY old=launcher-lumen/slots/save_fs.cpp,launcher-lumen/slots/save_tx.cpp,launcher-lumen/slots/save_importer.cpp,launcher-lumen/slots/za_check.cpp,launcher-lumen/slots/zip.cpp new=launcher-lumen/rust/save_fs_rs.cpp,launcher-lumen/rust/save_tx_rs.cpp,launcher-lumen/rust/save_importer_rs.cpp,launcher-lumen/rust/za_check_rs.cpp,launcher-lumen/rust/zip_rs.cpp rename=is_link,file_sha256,list_save_files,copy_save_tree,save_tx_install,save_tx_recover,save_tx_crash_after,resolve_save_source,za_check_bytes,za_check_main,sha256_hex,crc32_of,zip_extract,zip_write lib=lumen_launcher
// Bringing a save into a slot: the C++ code against the Rust one. Each scenario is built twice in the same folder, one
// version runs on each, and the return values, the player's texts, the out parameters and everything on disk after
// every step must be the same. rust/parity/saves_parity.py builds and runs it.
//   saves_parity [rounds] [seed] [part] [k/n]; exit 1 on the first difference. Parts (all but kill without one):
//   install, journal, damage, blocked, limits, random (the rounds), kill (Linux: a process that dies at every system
//   call). k/n: only every n-th scenario from the k-th on, to share the work out.
// Works in ./parity-проба of the current folder and removes it.
//
// Where Rust answers differently on purpose, the scenario says so (`expect`) and the difference itself is checked.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "../../launcher-lumen/lang.hpp"
#include "../../launcher-lumen/slots/save_fs.hpp"
#include "../../launcher-lumen/slots/save_importer.hpp"
#include "../../launcher-lumen/slots/save_tx.hpp"
#include "../../launcher-lumen/slots/slots.hpp"
#include "../../launcher-lumen/slots/zip.hpp"
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#ifdef __linux__
#include <csignal>
#include <sys/ptrace.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using std::string;

bool old_is_link(const fs::path &);
bool old_file_sha256(const fs::path &, string *);
bool old_list_save_files(const fs::path &, std::vector<TreeEntry> *, string *);
bool old_copy_save_tree(const fs::path &, const fs::path &, string *);
bool old_save_tx_install(const fs::path &, const fs::path &, const fs::path &, const string &, string *);
bool old_save_tx_recover(const fs::path &, const fs::path &, string *, string *);
extern int old_save_tx_crash_after;
bool old_resolve_save_source(const fs::path &, const fs::path &, SaveSource *, string *);
bool old_zip_write(const fs::path &, const std::vector<ZipItem> &, string *);
string old_sha256_hex(const unsigned char *, size_t);

struct Api {
    const char *name;
    decltype(&old_is_link) is_link;
    decltype(&old_file_sha256) sha;
    decltype(&old_list_save_files) list;
    decltype(&old_copy_save_tree) copy;
    decltype(&old_save_tx_install) install;
    decltype(&old_save_tx_recover) recover;
    int *crash_after;
    decltype(&old_resolve_save_source) resolve;
};
static const Api kOld = {"C++",
                         old_is_link,
                         old_file_sha256,
                         old_list_save_files,
                         old_copy_save_tree,
                         old_save_tx_install,
                         old_save_tx_recover,
                         &old_save_tx_crash_after,
                         old_resolve_save_source};
static const Api kNew = {"Rust",          is_link,         file_sha256,          list_save_files,    copy_save_tree,
                         save_tx_install, save_tx_recover, &save_tx_crash_after, resolve_save_source};

// ---- the account uid: as slots.cpp makes and reads it, but the same bytes for both versions

static unsigned uids_made;
static bool uid_refused;   // create_account_uid says no

bool create_account_uid(const fs::path &profile, string *err) {
    if (uid_refused) {
        if (err) *err = "no uid today";
        return false;
    }
    std::error_code ec;
    fs::create_directories(profile, ec);
    string b = "0123456789abcdef";
    b[0] = (char)++uids_made;
    std::ofstream(profile / "account.uid", std::ios::binary) << b;
    return fs::exists(profile / "account.uid", ec);
}

string save_dir_name(const fs::path &profile) {
    std::ifstream in(profile / "account.uid", std::ios::binary);
    unsigned char b[16];
    if (!in || !in.read(reinterpret_cast<char *>(b), 16)) return "";
    uint64_t lo = 0, hi = 0;
    for (int i = 7; i >= 0; i--) lo = lo << 8 | b[i];
    for (int i = 15; i >= 8; i--) hi = hi << 8 | b[i];
    if (!lo && !hi) return "";
    char buf[40];
    std::snprintf(buf, sizeof buf, "%016llx%016llx", (unsigned long long)hi, (unsigned long long)lo);
    return buf;
}

static const string kUidBytes = "SLOTUIDSLOTUID16";
static string uid_of_slot() {   // the name kUidBytes gives, by the function above
    static string name;
    if (name.empty()) {
        std::ofstream("account.uid", std::ios::binary) << kUidBytes;
        name = save_dir_name(".");
        fs::remove("account.uid");
    }
    return name;
}

// ---- made-up saves (rust/crates/core/src/zasave.rs made_up_save)

static const unsigned char kIntro[64] = {0x9E, 0xC9, 0x9C, 0xD7, 0x0E, 0xD3, 0x3C, 0x44, 0xFB, 0x93, 0x03, 0xDC, 0xEB,
                                         0x39, 0xB4, 0x2A, 0x19, 0x47, 0xE9, 0x63, 0x4B, 0xA2, 0x33, 0x44, 0x16, 0xBF,
                                         0x82, 0xA2, 0xBA, 0x63, 0x55, 0xB6, 0x3D, 0x9D, 0xF2, 0x4B, 0x5F, 0x7B, 0x6A,
                                         0xB2, 0x62, 0x1D, 0xC2, 0x1B, 0x68, 0xE5, 0xC8, 0xB5, 0x3A, 0x05, 0x90, 0x00,
                                         0xE8, 0xA8, 0x10, 0x3D, 0xE2, 0xEC, 0xF0, 0x0C, 0xB2, 0xED, 0x4F, 0x6D};
static const unsigned char kOutro[64] = {0xD6, 0xC0, 0x1C, 0x59, 0x8B, 0xC8, 0xB8, 0xCB, 0x46, 0xE1, 0x53, 0xFC, 0x82,
                                         0x8C, 0x75, 0x75, 0x13, 0xE0, 0x45, 0xDF, 0x32, 0x69, 0x3C, 0x75, 0xF0, 0x59,
                                         0xF8, 0xD9, 0xA2, 0x5F, 0xB2, 0x17, 0xE0, 0x80, 0x52, 0xDB, 0xEA, 0x89, 0x73,
                                         0x99, 0x75, 0x79, 0xAF, 0xCB, 0x2E, 0x80, 0x07, 0xE6, 0xF1, 0x26, 0xE0, 0x03,
                                         0x0A, 0xE6, 0x6F, 0xF6, 0x41, 0xBF, 0x7E, 0x59, 0xC2, 0xAE, 0x55, 0xFD};
static const unsigned char kPad[127] = {
    0xA0, 0x92, 0xD1, 0x06, 0x07, 0xDB, 0x32, 0xA1, 0xAE, 0x01, 0xF5, 0xC5, 0x1E, 0x84, 0x4F, 0xE3, 0x53, 0xCA, 0x37,
    0xF4, 0xA7, 0xB0, 0x4D, 0xA0, 0x18, 0xB7, 0xC2, 0x97, 0xDA, 0x5F, 0x53, 0x2B, 0x75, 0xFA, 0x48, 0x16, 0xF8, 0xD4,
    0x8A, 0x6F, 0x61, 0x05, 0xF4, 0xE2, 0xFD, 0x04, 0xB5, 0xA3, 0x0F, 0xFC, 0x44, 0x92, 0xCB, 0x32, 0xE6, 0x1B, 0xB9,
    0xB1, 0x2E, 0x01, 0xB0, 0x56, 0x53, 0x36, 0xD2, 0xD1, 0x50, 0x3D, 0xDE, 0x5B, 0x2E, 0x0E, 0x52, 0xFD, 0xDF, 0x2F,
    0x7B, 0xCA, 0x63, 0x50, 0xA4, 0x67, 0x5D, 0x23, 0x17, 0xC0, 0x52, 0xE1, 0xA6, 0x30, 0x7C, 0x2B, 0xB6, 0x70, 0x36,
    0x5B, 0x2A, 0x27, 0x69, 0x33, 0xF5, 0x63, 0x7B, 0x36, 0x3F, 0x26, 0x9B, 0xA3, 0xED, 0x7A, 0x53, 0x00, 0xA4, 0x48,
    0xB3, 0x50, 0x9E, 0x14, 0xA0, 0x52, 0xDE, 0x7E, 0x10, 0x2B, 0x1B, 0x77, 0x6E};

static string seal(const string &body) {
    string b((const char *)kIntro, 64), out = body;
    b += body;
    b.append((const char *)kOutro, 64);
    const string hex = old_sha256_hex((const unsigned char *)b.data(), b.size());
    for (int i = 0; i < 32; i++) out += (char)std::stoi(hex.substr(i * 2, 2), nullptr, 16);
    return out;
}
// revision -1: no revision block; required false: one of the blocks every save has is missing; size 0: as it comes.
static string made_up_save(int mark, long revision = 2, bool required = true, size_t size = 0) {
    string b;
    const auto block = [&](uint32_t key, unsigned type, const string &data) {
        for (int i = 0; i < 4; i++) b += (char)(key >> 8 * i);
        uint32_t s = key;
        int c = 0;
        const auto step = [&] { s ^= s << 2, s ^= s >> 15, s ^= s << 13; };
        const auto put = [&](unsigned v) {
            b += (char)(v ^ s >> 8 * c);
            if (++c == 4) c = 0, step();
        };
        for (uint32_t k = key; k; k &= k - 1) step();
        put(type);
        for (int i = 0; type == 4 && i < 4; i++) put((unsigned)(data.size() >> 8 * i));
        for (char d : data) put((unsigned char)d);
    };
    const auto number = [](uint32_t v) { return string{(char)v, (char)(v >> 8), (char)(v >> 16), (char)(v >> 24)}; };
    for (uint32_t key : {0x0D66012Cu, 0x3AA1A9ADu, 0x21C9BD44u, 0xE3E89BD1u, 0x19722C89u, 0x2D87BE5Cu})
        if (required || key != 0x2D87BE5Cu) block(key, 10, number((uint32_t)mark));
    if (revision >= 0) block(0x0926555A, 10, number((uint32_t)revision));
    if (size) block(1, 4, string(size - 32 - 9 - b.size(), 'x'));
    for (size_t i = 0; i < b.size(); i++) b[i] ^= (char)kPad[i % 127];
    return seal(b);
}

// ---- scenarios

static uint64_t rs;
static uint64_t rnd64() {   // splitmix64
    uint64_t z = rs += 0x9E3779B97F4A7C15ull;
    z = (z ^ z >> 30) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ z >> 27) * 0x94D049BB133111EBull;
    return z ^ z >> 31;
}
static uint32_t below(uint32_t n) { return (uint32_t)((rnd64() >> 32) * n >> 32); }
static bool one_in(uint32_t n) { return below(n) == 0; }
template <class T> static T pick(std::initializer_list<T> of) { return of.begin()[below((uint32_t)of.size())]; }

static fs::path W;   // the folder every scenario is built in

static fs::path u8(const string &s) { return fs::u8path(s); }
static fs::path at(const string &rel) { return rel.empty() ? W : W / u8(rel); }

static void put(const fs::path &p, const string &data) {
    fs::create_directories(p.parent_path());
    std::ofstream o(p, std::ios::binary);
    o << data;
    o.close();
    if (!o) printf("cannot write %s\n", p.u8string().c_str()), exit(2);
}
static string get(const fs::path &p) {
    std::ifstream f(p, std::ios::binary);
    return string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}
static const fs::perms kWrite = fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write;

struct Item {
    enum Kind { file, folder, link, zip } kind;
    string path, data;   // link: data is the target, below W
    int age = 0;         // hours, sets the time of a file
    bool read_only = false;
    std::vector<ZipItem> zipped;
};
using Scene = std::vector<Item>;

static void build(const Scene &scene) {
    const auto now = fs::file_time_type::clock::now();
    static const auto base = now;
    for (const Item &i : scene) {
        const fs::path p = at(i.path);
        if (i.kind == Item::folder) {
            fs::create_directories(p);
        } else if (i.kind == Item::file) {
            put(p, i.data);
            fs::last_write_time(p, base - std::chrono::hours(i.age));
        } else if (i.kind == Item::zip) {
            fs::create_directories(p.parent_path());
            string err;
            if (!old_zip_write(p, i.zipped, &err)) printf("cannot pack: %s\n", err.c_str()), exit(2);
        }
    }
    for (const Item &i : scene) {   // Wine may not make links: the scenario then has none
        if (i.kind != Item::link) continue;
        const fs::path p = at(i.path), to = at(i.data);
        std::error_code ec;
        fs::create_directories(p.parent_path());
        fs::is_directory(to) ? fs::create_directory_symlink(to, p, ec) : fs::create_symlink(to, p, ec);
    }
    for (const Item &i : scene)
        if (i.read_only) fs::permissions(at(i.path), kWrite, fs::perm_options::remove);
}

static void clean() {
    std::error_code ec;
    if (!fs::exists(W, ec)) return;
    for (fs::recursive_directory_iterator it(W, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e;
        if (!it->is_symlink(e) && it->is_regular_file(e)) fs::permissions(it->path(), kWrite, fs::perm_options::add, e);
    }
    fs::remove_all(W, ec);
    if (fs::exists(W, ec)) printf("cannot clean %s\n", W.u8string().c_str()), exit(2);
}

// Names the importer makes up from the time.
static string no_times(string s) {
    for (const char *word : {"unzip-", "file-"})
        for (size_t a = 0; (a = s.find(word, a)) != string::npos;) {
            a += strlen(word);
            size_t b = a;
            while (b < s.size() && isdigit((unsigned char)s[b])) b++;
            if (b - a > 6) s.replace(a, b - a, "#");
        }
    return s;
}

// Everything below a folder: names, kinds, contents, what may be written. Links are not followed.
static string snap(const fs::path &root) {
    std::map<string, string> all;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e;
        const fs::path p = it->path();
        string what;
        if (it->is_symlink(e)) {
            what = "link " + fs::read_symlink(p, e).u8string();
        } else if (it->is_directory(e)) {
            what = "folder";
        } else {
            const uint64_t size = fs::file_size(p, e);
            string data = size < (4u << 20) ? get(p) : string();
            if (data.rfind("PK\3\4", 0) == 0) data = "archive";   // it has the time in it
            const bool text = data.size() < 300 && std::all_of(data.begin(), data.end(), [](char c) {
                                  return c == '\n' || (unsigned char)c >= 32;
                              });
            what =
                std::to_string(size) +
                ((fs::status(p, e).permissions() & fs::perms::owner_write) == fs::perms::none ? " read-only " : " ") +
                (text ? "[" + data + "]"
                      : old_sha256_hex((const unsigned char *)data.data(), data.size()).substr(0, 16));
        }
        all[no_times(p.lexically_relative(root).generic_u8string())] = what;
    }
    string s;
    for (const auto &kv : all) s += "    " + kv.first + ": " + kv.second + "\n";
    return s;
}

static long compared, expected, met, share, shares = 1;
static const char *part;
static string where;   // the scenario, for the report

using Run = std::function<void(const Api &, string &log)>;
// Given for a scenario where Rust answers differently on purpose: is this the difference that was meant?
using Expect = std::function<bool(const string &old_log, const string &new_log)>;

// must: expect has to hold when the two agree too.
static void both(const Scene &scene, const Run &run, const Expect &expect = nullptr, bool must = false) {
    if (met++ % shares != share) return;
    string log[2];
    int i = 0;
    for (const Api *api : {&kOld, &kNew}) {
        clean();
        fs::create_directories(W);
        build(scene);
        uids_made = 0;
        try {
            run(*api, log[i]);
        } catch (const std::exception &e) {
            log[i] += string("exception ") + e.what() + "\n";
        }
        i++;
    }
    compared++;
    if (log[0] == log[1] && !must) return;
    if ((must || log[0] != log[1]) && expect && expect(log[0], log[1])) {
        expected++;
        return;
    }
    printf("DIFFERENT in %s: %s\n", part, where.c_str());
    size_t a = 0;   // from the line where they part
    while (a < log[0].size() && a < log[1].size() && log[0][a] == log[1][a]) a++;
    const size_t line = log[0].rfind('\n', a) == string::npos ? 0 : log[0].rfind('\n', a) + 1;
    printf("same so far:\n%s", log[0].substr(0, line).c_str());
    printf("---- C++:\n%s---- Rust:\n%s", log[0].substr(line).c_str(), log[1].substr(line).c_str());
    exit(1);
}

static string step(const char *what, bool ok, const string &err, const string &note = "") {
    return string("== ") + what + ": " + (ok ? "ok" : "no") + " err[" + no_times(err) + "] note[" + no_times(note) +
           "]\n";
}

static const char *kToken = "20260101-000005-0a1b2c3d";
static bool install(const Api &api, string &log, int crash, const fs::path &source, const string &token = kToken) {
    string err = "untouched";
    *api.crash_after = crash;
    const bool ok = api.install(at("p"), source, at("backup"), token, &err);
    *api.crash_after = 0;
    log += step("install", ok, err) + snap(W);
    return ok;
}
static bool recover(const Api &api, string &log, const char *rescue = "rescue") {
    string err = "untouched", note = "old note";
    const bool ok = api.recover(at("p"), at(rescue), &note, &err);
    log += step("recover", ok, err, note) + snap(W);
    return ok;
}

static Item file(const string &path, const string &data, int age = 0, bool read_only = false) {
    return {Item::file, path, data, age, read_only, {}};
}
static Item folder(const string &path) { return {Item::folder, path, "", 0, false, {}}; }

static string good(int mark = 1) {
    static std::map<int, string> made;
    string &s = made[mark];
    if (s.empty()) s = made_up_save(mark);
    return s;
}

// ---- part install: every crash point, every state of the slot, everything that can happen before the next start

static void install_part() {
    const string uid = uid_of_slot(), dir = "p/save/" + uid;
    const std::vector<std::pair<const char *, Scene>> slots = {
        {"no profile", {}},
        {"empty profile", {folder("p")}},
        {"uid, no save", {file("p/account.uid", kUidBytes)}},
        {"uid, empty folder", {file("p/account.uid", kUidBytes), folder(dir)}},
        {"a save", {file("p/account.uid", kUidBytes), file(dir + "/main", good(7)), file(dir + "/backup", good(8))}},
        {"a damaged save",
         {file("p/account.uid", kUidBytes), file(dir + "/main", "damaged"), file(dir + "/имя и пробел", "x")}},
        {"a save with folders",
         {file("p/account.uid", kUidBytes), file(dir + "/main", good(7)), file(dir + "/a/b/c", "c"),
          folder(dir + "/empty"), file(dir + "/desktop.ini", "junk"), file("p/save/other/main", good(9))}},
        {"uid cut short", {file("p/account.uid", "short"), file(dir + "/main", good(7))}},
        {"uid of zeros", {file("p/account.uid", string(16, '\0')), file(dir + "/main", good(7))}},
        {"a save without uid", {file(dir + "/main", good(7))}},
        {"a journal",
         {file("p/account.uid", kUidBytes), file(dir + "/main", good(7)), file("p/save-import.journal", "junk")}},
        {"links",
         {file("p/account.uid", kUidBytes),
          file("elsewhere/main", good(7)),
          {Item::link, dir, "elsewhere", 0, false, {}}}},
        {"a link inside",
         {file("p/account.uid", kUidBytes),
          file(dir + "/main", good(7)),
          file("elsewhere/x", "x"),
          {Item::link, dir + "/l", "elsewhere", 0, false, {}}}},
        {"save is a link",
         {file("p/account.uid", kUidBytes),
          file("elsewhere/x", "x"),
          {Item::link, "p/save", "elsewhere", 0, false, {}}}},
    };
    const std::vector<std::pair<const char *, Scene>> sources = {
        {"good",
         {file("new/main", good(1)), file("new/backup", "bk"), file("new/sub/Данные", "d"),
          file("new/.DS_Store", "s")}},
        {"bad main", {file("new/main", "bad"), file("new/x", "x")}},
        {"no main", {file("new/x", "x")}},
        {"missing", {}},
        {"with a link", {file("new/main", good(1)), folder("other"), {Item::link, "new/l", "other", 0, false, {}}}},
    };
    // What happens between the crash and the next start of the launcher; `now` is the uid the profile has.
    using Change = std::function<void(const string &now)>;
    const auto start_game = [](const string &now) {
        if (now.empty()) create_account_uid(at("p"), nullptr);
        fs::create_directories(at("p/save") / save_dir_name(at("p")));
    };
    const auto remove = [](const string &rel) { return [rel](const string &) { fs::remove_all(at(rel)); }; };
    const std::vector<std::pair<const char *, Change>> between = {
        {"nothing", [](const string &) {}},
        {"the game started", start_game},
        {"the game saved",
         [&](const string &now) {
             start_game(now);
             put(at("p/save") / save_dir_name(at("p")) / "main", good(5));
         }},
        {"the game left a damaged save",
         [&](const string &now) {
             start_game(now);
             put(at("p/save") / save_dir_name(at("p")) / "main", "half");
         }},
        {"a commit waits",
         [&](const string &now) {
             start_game(now);
             put(at("p/save-tx/ready-0000000001/main"), good(5));
         }},
        {"other game work", [&](const string &) { put(at("p/save-tx/work/main"), good(5)); }},
        {"staging lost", remove(string("p/save/.import-") + kToken)},
        {"old lost", remove(string("p/save/.old-") + kToken)},
        {"target lost",
         [](const string &now) {
             if (!now.empty()) fs::remove_all(at("p/save") / now);
         }},
        {"uid lost", remove("p/account.uid")},
        {"uid damaged",
         [](const string &) {
             if (fs::exists(at("p"))) put(at("p/account.uid"), "bad");
         }},
        {"another uid",
         [](const string &) {
             if (fs::exists(at("p"))) put(at("p/account.uid"), "another uid 16 b");
         }},
    };
    for (const auto &slot : slots)
        for (const auto &source : sources)
            for (int crash = 0; crash <= 4; crash++)
                for (const auto &change : between) {
                    if (&source != &sources[0] && &change - &between[0] > 1) continue;   // nothing was staged
                    lang::english = !lang::english;
                    where = string(slot.first) + "; source " + source.first + "; crash " + std::to_string(crash) +
                            "; " + change.first;
                    Scene scene = slot.second;
                    scene.insert(scene.end(), source.second.begin(), source.second.end());
                    both(scene, [&](const Api &api, string &log) {
                        install(api, log, crash, at("new"));
                        change.second(save_dir_name(at("p")));
                        recover(api, log);
                        recover(api, log);
                        if (crash) install(api, log, 0, at("new"), "again");
                    });
                }
    // The rest needs no crash: a uid that cannot be made, folders that are files, a name that is taken.
    const Scene slot = {file("p/account.uid", kUidBytes), file(dir + "/main", good(7)), file("new/main", good(1))};
    for (int refused = 0; refused < 2; refused++) {
        where = "create_account_uid says no";
        uid_refused = refused;
        both({file("new/main", good(1)), folder("p")},
             [&](const Api &api, string &log) { install(api, log, 0, at("new")); });
    }
    uid_refused = false;
    for (const char *taken :
         {"p/save/.import-20260101-000005-0a1b2c3d/main", "p/save/.old-20260101-000005-0a1b2c3d", "backup",
          "p/save-import.journal.tmp/x", "backup/save", "p/save/.import-20260101-000005-0a1b2c3d"}) {
        where = string("in the way: ") + taken;
        Scene s = slot;
        s.push_back(file(taken, "in the way"));
        both(s, [&](const Api &api, string &log) {
            install(api, log, 0, at("new"));
            recover(api, log);
        });
    }
    where = "save is a file";
    both({file("p/save", "x"), file("new/main", good(1))},
         [&](const Api &api, string &log) { install(api, log, 0, at("new")); });
    // C++ takes a file named as the save folder for the old save and deletes it without a copy; Rust refuses.
    where = "save/<uid> is a file";
    both(
        {file("p/account.uid", kUidBytes), file(dir, "what is this"), file("new/main", good(1))},
        [&](const Api &api, string &log) { install(api, log, 0, at("new")); },
        [&](const string &o, const string &n) {
            return o.find("what is this") == string::npos && n.find("== install: no") == 0 &&
                   n.find("what is this") != string::npos;
        },
        true);
    // A token that recover would not take back.
    where = "a token with a path in it";
    both(
        slot, [&](const Api &api, string &log) { install(api, log, 0, at("new"), "../x"); },
        [&](const string &, const string &n) { return n.find("== install: no") == 0; }, true);
}

// ---- part journal: every combination of what a journal can say and what can be on disk

static string journal(const string &state, const string &uid, const string &token, const string &new_uid) {
    return "lumen-save-import 1\n" + (new_uid.empty() ? "" : "new_uid=" + new_uid + "\n") + "state=" + state +
           "\ntoken=" + token + "\nuid=" + uid + "\n";
}

static void journal_part() {
    const string uid = uid_of_slot(), dir = "p/save/" + uid, staging = string("p/save/.import-") + kToken,
                 old = string("p/save/.old-") + kToken;
    for (int n = 0; n < 2 * 4 * 3 * 6 * 3 * 4 * 3; n++) {
        int k = n;
        const auto of = [&](int m) {
            const int v = k % m;
            return k /= m, v;
        };
        const int swapping = of(2), had = of(4), staged = of(3), target = of(6), new_uid = of(3), account = of(4),
                  tx = of(3);
        Scene s = {folder("p/save"),
                   file("p/save-import.journal", journal(swapping ? "swapping" : "staging", uid, kToken,
                                                         new_uid == 2 ? "" : std::to_string(new_uid)))};
        if (had == 1) s.push_back(folder(old));
        if (had == 2) s.push_back(file(old + "/main", good(7))), s.push_back(file(old + "/a/b", "b"));
        if (had == 3) s.push_back(file(old + "/main", "damaged"));
        if (staged == 1) s.push_back(folder(staging));
        if (staged == 2) s.push_back(file(staging + "/main", good(1)));
        if (target == 1) s.push_back(folder(dir));
        if (target == 2) s.push_back(file(dir + "/main", good(1)));
        if (target == 3) s.push_back(file(dir + "/main", "damaged"));
        if (target == 4) s.push_back(file(dir + "/x", "no main here"));
        if (target == 5) s.push_back(file(dir + "/main/x", "main is a folder"));
        if (account == 1) s.push_back(file("p/account.uid", kUidBytes));
        if (account == 2) s.push_back(file("p/account.uid", "another uid 16 b"));
        if (account == 3) s.push_back(file("p/account.uid", "cut"));
        if (tx == 1) s.push_back(file("p/save-tx/ready-0000000002/main", good(5)));
        if (tx == 2)
            s.push_back(file("p/save-tx", "a file")),
                s.push_back(file(string("p/.uid-") + kToken + "/account.uid", kUidBytes));
        where = "journal " + std::to_string(n) + ": swapping " + std::to_string(swapping) + " old " +
                std::to_string(had) + " staging " + std::to_string(staged) + " target " + std::to_string(target) +
                " new_uid " + std::to_string(new_uid) + " account " + std::to_string(account) + " tx " +
                std::to_string(tx);
        lang::english = !lang::english;
        // The journal says the swap has not begun, but the old save lies aside and the slot has none: C++ calls that
        // unchanged and drops the journal, Rust puts the old save back (transaction.rs way).
        const bool forgotten = !swapping && had && target < 2;
        Expect expect;
        if (forgotten)
            expect = [&](const string &o, const string &n) {
                const string was = had == 1 ? "" : "    " + dir + (had == 2 ? "/a/b: 1 [b]" : "/main: 7 [damaged]");
                return o.find(old) != string::npos && n.find(old) == string::npos && n.find(was) != string::npos &&
                       (had == 1 || account != 1 || n.find("p/account.uid") != string::npos);
            };
        both(
            s,
            [&](const Api &api, string &log) {
                recover(api, log);
                recover(api, log);
            },
            expect, forgotten);
    }
}

// ---- part damage: a journal no launcher wrote

// What Rust takes for a journal; C++ also takes other names as long as they have none of / \ : .
static bool plain_journal(const string &text) {
    std::map<string, string> j;
    size_t a = 0;
    int line = 0;
    while (a <= text.size()) {
        size_t b = text.find('\n', a);
        if (b == string::npos) b = text.size();
        const string l = text.substr(a, b - a);
        const size_t eq = l.find('=');
        if (line++ && eq != string::npos) j[l.substr(0, eq)] = l.substr(eq + 1);
        a = b + 1;
    }
    const auto all = [](const string &s, const char *of) {
        return !s.empty() && s.find_first_not_of(of) == string::npos;
    };
    return j["uid"].size() == 32 && all(j["uid"], "0123456789abcdefABCDEF") &&
           all(j["token"], "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ-_") &&
           std::none_of(text.begin(), text.end(), [](char c) { return (unsigned char)c >= 0x80; });
}

static void damage_part() {
    const string uid = uid_of_slot(), dir = "p/save/" + uid, staging = string("p/save/.import-") + kToken,
                 old = string("p/save/.old-") + kToken;
    const string text = journal("swapping", uid, kToken, "0");
    std::vector<string> texts = {"",
                                 "\n",
                                 "junk",
                                 text + text,
                                 "\n" + text,
                                 text + "state=staging\n",
                                 text + "uid=" + string(32, 'a') + "\n",
                                 text + "=\n==\nx\n",
                                 text.substr(0, text.size() - 1),
                                 journal("swap", uid, kToken, "1"),
                                 journal("", uid, kToken, "1"),
                                 journal("swapping", "", kToken, "1"),
                                 journal("swapping", uid, "", "1"),
                                 journal("swapping", uid, kToken, "2"),
                                 journal("staging", uid, "..", "1"),
                                 journal("staging", "..", kToken, "1"),
                                 journal("staging", "a/b", kToken, "1"),
                                 journal("staging", "C:x", kToken, "1"),
                                 journal("staging", uid, "x\\y", "1"),
                                 text + string(100, '\0'),
                                 text + "uid=" + uid + " \n",
                                 journal("swapping", uid, "имя", "0"),
                                 journal("swapping", "short", kToken, "0")};
    string crlf;
    for (char c : text) crlf += c == '\n' ? string("\r\n") : string(1, c);
    texts.push_back(crlf);
    for (size_t n = 0; n < text.size(); n++) {
        texts.push_back(text.substr(0, n));
        for (char c : {'\n', '=', ' ', '/', 'z', '\0'}) {
            texts.push_back(text);
            texts.back()[n] = c;
        }
    }
    for (const string &t : texts) {
        where = "journal [" + t + "]";
        lang::english = !lang::english;
        const Scene s = {file("p/account.uid", kUidBytes), file("p/save-import.journal", t),
                         file(old + "/main", good(7)), file(staging + "/main", good(1))};
        const Expect expect = [&](const string &, const string &n) {   // refused, and nothing moved
            if (plain_journal(t))   // the swap of old without the journal saying so, as in part journal
                return t.rfind("state=staging") != string::npos && n.find("    " + dir + "/main") != string::npos;
            return true && n.find("== recover: no") == 0 && n.find("    " + old + "/main") != string::npos &&
                   n.find("    " + staging + "/main") != string::npos && n.find("    " + dir) == string::npos &&
                   n.find("p/save-import.journal: ") != string::npos;
        };
        both(s, [&](const Api &api, string &log) { recover(api, log); }, expect);
    }
    where = "the journal is a folder";
    both({file("p/save-import.journal/x", "x")}, [&](const Api &api, string &log) {
        recover(api, log);
        install(api, log, 0, at("new"));
    });
}

// ---- part blocked: moves that fail for good, tried for a second each

#ifdef _WIN32
// Another program that has a file open and shares it for reading only.
struct Held {
    HANDLE h;
    explicit Held(const fs::path &p, DWORD share = FILE_SHARE_READ)
        : h(CreateFileW(p.c_str(), GENERIC_READ, share, nullptr, OPEN_EXISTING, 0, nullptr)) {}
    ~Held() { CloseHandle(h); }
};
#endif

static void blocked_part() {
    const string uid = uid_of_slot(), dir = "p/save/" + uid, staging = string("p/save/.import-") + kToken,
                 old = string("p/save/.old-") + kToken;
    const Item j = file("p/save-import.journal", journal("swapping", uid, kToken, "0")),
               account = file("p/account.uid", kUidBytes);
    for (int english = 0; english < 2; english++) {
        lang::english = english;
        const auto twice = [&](const char *rescue) {
            return [rescue](const Api &api, string &log) {
                recover(api, log, rescue);
                std::error_code ec;
                fs::remove(at("blocked"), ec);
                recover(api, log, rescue);   // the way is free again
            };
        };
        where = "the rescue folder cannot be made, the game saved";
        both({j, account, file(old + "/main", good(7)), file(staging + "/main", good(1)), file(dir + "/main", good(5)),
              file("blocked", "")},
             twice("blocked/rescue"));
        where = "the rescue folder cannot be made, the new save is damaged";
        both({j, account, file(old + "/main", good(7)), file(dir + "/main", "damaged"), file("blocked", "")},
             twice("blocked/rescue"));
        where = "the rescue folder has that save already";
        both({j, account, file(old + "/main", good(7)), file(staging + "/main", good(1)), file(dir + "/main", good(5)),
              file("rescue/" + uid + "/main", good(6))},
             twice("rescue"));
        where = "a file lies where the save goes back";
        both({j, account, file(old + "/main", good(7)), file(staging + "/main", good(1)), file(dir, "file")},
             twice("rescue"));
#ifdef _WIN32
        const Scene slot = {account, file(dir + "/main", good(7)), file("new/main", good(1))};
        for (const char *held : {"main of the slot", "main of the source"}) {
            where = string("another program has it open: ") + held;
            both(slot, [&](const Api &api, string &log) {
                const Held h(held[8] == 't' && held[12] == 's' && held[13] == 'l' ? at(dir + "/main") : at("new/main"));
                install(api, log, 0, at("new"));
                recover(api, log);
            });
        }
        where = "another program has main for itself";
        both(slot, [&](const Api &api, string &log) {
            const Held h(at(dir + "/main"), 0);
            install(api, log, 0, at("new"));
        });
        // A good source, but nobody can read its manifest: Rust refuses. The C++ code goes on without the hashes, until
        // it is fixed too (#59).
        const string data = good(1);
        const Scene source = {
            file("s/manifest.json",
                 "{\"format\": \"LumenSave\", \"version\": 2, \"title_id\": \"0100F43008C44000\", \"game_version\": \"2.0.2\", "
                 "\"entries\": [{\"path\": \"save/main\", \"size\": " + std::to_string(data.size()) + ", \"sha256\": \"" +
                     old_sha256_hex((const unsigned char *)data.data(), data.size()) + "\"}]}"),
            file("s/save/main", data)};
        where = "manifest.json, read by nobody else";
        both(source, [&](const Api &api, string &log) {
            SaveSource out;
            string err;
            const bool ok = api.resolve(at("s"), at("tmp"), &out, &err);
            log += step("resolve", ok, err);
        }, [](const string &o, const string &n) { return o == n && n.find("resolve: ok") != string::npos; }, true);
        where = "another program has manifest.json for itself";
        both(
            source,
            [&](const Api &api, string &log) {
                const Held h(at("s/manifest.json"), 0);
                SaveSource out;
                string err;
                const bool ok = api.resolve(at("s"), at("tmp"), &out, &err);
                log += step("resolve", ok, err);
            },
            [](const string &, const string &n) { return n.find("resolve: no") != string::npos; }, true);
#endif
    }
}

// ---- part limits

static string listing(const Api &api, const fs::path &root) {
    std::vector<TreeEntry> files = {{"left over", "x", 1}};
    string err = "untouched";
    const bool ok = api.list(root, &files, &err);
    string s = step("list", ok, err);
    if (ok)
        for (const TreeEntry &f : files) s += f.rel + " " + f.abs.u8string() + " " + std::to_string(f.size) + "\n";
    return s;
}
static void resolve(const Api &api, string &log, const fs::path &src, SaveSource *out) {
    string err = "untouched";
    out->warning = "left over";
    const bool ok = api.resolve(src, at("tmp/token"), out, &err);
    log += step("resolve", ok, err);
    if (ok) {
        const ZaCheck &c = out->check;
        log += no_times("root " + out->root.u8string() + "\ntemp " + out->temp.u8string()) + "\nkind " + out->kind +
               "\nwarning " + out->warning + "\ncheck " + std::to_string(c.ok) + c.error + " " +
               std::to_string(c.size) + " " + std::to_string(c.known_size) + " " + std::to_string(c.revision) + " " +
               std::to_string(c.blocks) + "\n";
        return;
    }
    if (!out->temp.empty()) log += "temp left\n";
    std::error_code ec;   // as SlotStore::import_save does
    fs::remove(at("tmp/token"), ec);
    fs::remove(at("tmp"), ec);
}

static void limits_part() {
    const auto check = [](
                           const Scene &s, const char *what, const std::function<void()> &more = [] {}) {
        for (int english = 0; english < 2; english++) {
            lang::english = english;
            where = what;
            both(s, [&](const Api &api, string &log) {
                more();
                log += listing(api, at("s"));
                SaveSource out;
                resolve(api, log, at("s"), &out);
            });
        }
    };
    const auto deep = [](int n) {
        string p = "s";
        for (int i = 1; i <= n; i++) p += "/" + std::to_string(i);
        return p;
    };
    for (int n = 6; n <= 10; n++) {
        check({file(deep(n) + "/main", good(1))}, "a deep save");
        check({file("s/main", good(1)), folder(deep(n))}, "a deep folder");
    }
    const auto many = [](int files, int folders, int service) {
        return [=] {
            for (int i = 0; i < files; i++) std::ofstream(at("s") / ("f" + std::to_string(i))) << 1;
            for (int i = 0; i < folders; i++) fs::create_directory(at("s") / ("d" + std::to_string(i)));
            for (int i = 0; i < service; i++) std::ofstream(at("s") / ("d" + std::to_string(i)) / "desktop.ini") << 1;
        };
    };
    const Scene main = {file("s/main", good(1))};
    check(main, "2000 files", many(1999, 0, 0));
    check(main, "2001 files", many(2000, 0, 0));
    check(main, "4000 entries", many(0, 2000, 1999));
    check(main, "4001 entries", many(0, 2000, 2000));
    if (std::getenv("SAVES_PARITY_FEW_FILES") == nullptr) {   // Wine takes a quarter of an hour for these
        check({folder("s/x")}, "20000 visited", many(19999, 0, 0));
        check({folder("s/x")}, "20001 visited", many(20000, 0, 0));
    }
    // As large as a save folder may be, and a byte more: files with holes, only listed.
    for (int more = 0; more < 2; more++) {
        where = "256 MiB and " + std::to_string(more);
        both({file("s/a", ""), file("s/b", string(1 + more, 'b'))}, [&](const Api &api, string &log) {
            fs::resize_file(at("s/a"), (256u << 20) - 1);
            log += listing(api, at("s"));
        });
    }
    check({file("s/main", "")}, "a main of 64 MiB", [] { fs::resize_file(at("s/main"), 64u << 20); });
    check({file("s/main", "")}, "a main too large", [] { fs::resize_file(at("s/main"), (64u << 20) + 1); });
    check({}, "no source");
    check({file("s", "x")}, "a file");
    where = "one file";
    both({file("a/x", "abc"), folder("d"), file("e", "")}, [&](const Api &api, string &log) {
        for (const char *f : {"a/x", "e", "none"}) {
            string hex = "left";
            const bool ok = api.sha(at(f), &hex);
            log += string(f) + " " + std::to_string(ok) + (ok ? hex : "") + " link " +
                   std::to_string(api.is_link(at(f))) + "\n";
        }
        string err = "untouched";
        const bool ok = api.copy(at("a"), at("new/folder"), &err);
        log += step("copy", ok, err);
        const bool again = api.copy(at("a"), at("new/folder"), &err);
        log += step("copy", again, err) + snap(W);
    });
}

// ---- part random: sources as players have them, whole and damaged, brought into slots in any state

static string some_main(bool *is_good = nullptr) {
    static string known;
    if (known.empty()) known = made_up_save(3, 2, true, 0x309FB3);
    const uint32_t k = below(24);
    if (is_good) *is_good = k >= 5;
    switch (k) {
    case 0: return "";
    case 1: return "not a save, but long enough to have a digest at its end";
    case 2: {
        string s = good(1);
        s[below((uint32_t)s.size())] ^= 1;
        return s;
    }
    case 3: {
        string s = good(2);
        return s.substr(0, s.size() - 1 - below(40));
    }
    case 4: return made_up_save(1, 2, false);
    case 5: return made_up_save((int)below(5), -1);
    case 6: return one_in(8) ? known : made_up_save(6, 0);
    default: return good((int)below(6));
    }
}

static string some_name() {
    return pick<const char *>({"save",
                               "Backup 1",
                               "Мои сохранения",
                               "0",
                               "1",
                               "a",
                               "b",
                               "0100F43008C44000",
                               "0x0100f43008c44000 Legends Z-A",
                               "save-backup",
                               "backups",
                               "save-tx",
                               "work",
                               "new-2",
                               "old",
                               "ready-0000000001",
                               "Checkpoint",
                               "JKSV",
                               "bis",
                               "nand",
                               "user",
                               "main",
                               "xyz.zip",
                               "s p"});
}

static void extras(Scene &s, const string &dir) {
    if (one_in(3)) s.push_back(file(dir + "/backup", some_main()));
    if (one_in(5))
        s.push_back(file(dir + "/" + pick<const char *>({".nx_save_meta.bin", "Desktop.ini", "Thumbs.db", ".DS_Store"}),
                         "service"));
    if (one_in(5)) s.push_back(file(dir + "/под папка/файл.bin", "x", 0, one_in(3)));
    if (one_in(12)) s.push_back(folder(dir + "/empty"));
    if (one_in(25))
        s.push_back(file("elsewhere/main", good(4))),
            s.push_back({Item::link, dir + "/link", "elsewhere", 0, false, {}});
}
static void add_save(Scene &s, const string &dir) {
    if (std::any_of(s.begin(), s.end(), [&](const Item &i) { return i.path == dir + "/main"; })) return;
    if (one_in(25)) {
        s.push_back(file("elsewhere/one/main", good(3)));
        s.push_back({Item::link, dir + "/main", "elsewhere/one/main", 0, false, {}});
    } else {
        s.push_back(file(dir + "/main", some_main(), (int)below(4), one_in(8)));
    }
    extras(s, dir);
}

static string manifest(const std::map<string, string> &files, bool *twice) {
    string entries, title = "0100F43008C44000", game = "2.0.2", version = "2", format = "LumenSave";
    const uint32_t bad = below(24);
    const uint32_t which = files.empty() ? 0 : below((uint32_t)files.size());
    uint32_t i = 0;
    for (const auto &kv : files) {
        string path = "save/" + kv.first,
               hash = old_sha256_hex((const unsigned char *)kv.second.data(), kv.second.size());
        size_t size = kv.second.size();
        const bool this_one = i++ == which;
        if (this_one && bad == 0) hash[below(64)] ^= 1;
        if (this_one && bad == 1) size++;
        if (this_one && bad == 2) path += "x";
        if (this_one && bad == 3) continue;
        if (this_one && bad == 4) path = kv.first;
        const string one =
            "{\"path\": \"" + path + "\", \"size\": " + std::to_string(size) + ", \"sha256\": \"" + hash + "\"}";
        entries += (entries.empty() ? "" : ",\n    ") + one;
        if (this_one && bad == 5) entries += ", " + one, *twice = true;
    }
    if (bad == 6) entries += ", {\"path\": \"save/gone\", \"size\": 1, \"sha256\": \"00\"}";
    if (bad == 7) title = "0100F2C0115B6000";
    if (bad == 8) title = "0100f43008c44000";
    if (bad == 9) game = "1.0.0";
    if (bad == 10) game = "";
    if (bad == 11) version = "3";
    if (bad == 12) format = "Other";
    string m = "{\n  \"format\": \"" + format + "\",\n  \"version\": " + version + ",\n  \"title_id\": \"" + title +
               "\",\n  \"game_version\": \"" + game + "\",\n  \"save_revision\": 2,\n  \"files\": [\"main\"]";
    if (bad == 16) m.replace(m.find("  \"version\""), m.find("  \"title_id\"") - m.find("  \"version\""), "");
    if (bad != 13) m += ",\n  \"entries\": [\n    " + entries + "\n  ]";
    m += "\n}\n";
    if (bad == 14) m = m.substr(0, below((uint32_t)m.size()));
    if (bad == 15) m[below((uint32_t)m.size())] = pick({'"', '}', ']', '{', ':', ' ', '0'});
    return m;
}

static void random_part(long rounds, uint64_t seed) {
    const string uid = uid_of_slot(), dir = "p/save/" + uid;
    for (long round = 0; round < rounds; round++) {
        rs = seed + (uint64_t)round * 1000003;
        lang::english = one_in(2);
        Scene s;
        string src = "src", style;
        bool twice = false;
        switch (below(10)) {
        case 0: style = "folder", add_save(s, "src"); break;
        case 1:
            style = "JKSV";
            for (uint32_t i = 0, n = 1 + below(3); i < n; i++) add_save(s, "src/JKSV/Legends Z-A/" + some_name());
            break;
        case 2:
            style = "Checkpoint";
            for (uint32_t i = 0, n = 1 + below(3); i < n; i++)
                add_save(s, "src/switch/Checkpoint/saves/0x0100F43008C44000 Legends Z-A/" + some_name());
            break;
        case 3:
            style = "Ryujinx",
            src = pick<const char *>({"src", "src/bis/user/save", "src/bis/user/save/0000000000000001"});
            for (const char *f : {"1/0", "1/1", "2/0", "2/1", "3/1"})
                if (one_in(2)) add_save(s, string("src/bis/user/save/000000000000000") + f);
            s.push_back(folder(src));
            break;
        case 4:
            style = "yuzu";
            for (const char *title : {"0100F43008C44000", "0100F2C0115B6000"})
                if (one_in(2)) add_save(s, string("src/nand/user/save/0000000000000000/0123456789ABCDEF/") + title);
            s.push_back(folder("src"));
            break;
        case 5:
            style = "Lumen profile", s.push_back(folder("src"));
            for (const char *f :
                 {"save/abc", "save/def", "save-backup/20260101-000000-000", "backups/save-20260101-000000/save/abc",
                  "save-tx/work", "save-tx/work-2", "save-tx/new", "save-tx/new-3", "save-tx/old",
                  "save-tx/ready-0000000001", "save-tx/newer"})
                if (one_in(3)) add_save(s, string("src/") + f);
            if (one_in(6)) src = "src/save-backup", s.push_back(folder(src));
            break;
        case 6:
        case 7: {   // our own format, packed or not
            style = "Lumen";
            std::map<string, string> files;
            if (!one_in(15)) files["main"] = some_main();
            if (one_in(2)) files["backup"] = good(4);
            if (one_in(3)) files["папка/файл " + std::to_string(below(3))] = "x";
            const string m = manifest(files, &twice);
            std::vector<ZipItem> items = {{"manifest.json", m, {}}};
            for (const auto &kv : files) items.push_back({"save/" + kv.first, kv.second, {}});
            if (one_in(8)) items.push_back({"0100F43008C44000/main", good(5), {}});
            if (one_in(10)) items.push_back({"save/extra", "unlisted", {}});
            if (one_in(3)) {
                src = "src";
                const bool linked = one_in(12);
                for (const ZipItem &i : items) s.push_back(file((linked ? "elsewhere/" : "src/") + i.name, i.data));
                if (linked) s.push_back(file("src/manifest.json", m));
                if (linked) s.push_back({Item::link, "src/save", "elsewhere/save", 0, false, {}});
            } else {
                src = pick<const char *>({"in/save.zip", "in/Сохранение.lumensave", "in/JKSV.ZIP"});
                s.push_back({Item::zip, src, "", 0, false, items});
                if (one_in(10)) s.push_back(folder("in/unused"));
            }
            break;
        }
        case 8: {   // one picked file, an archive of something, a thing that is neither
            style = "a file";
            switch (below(4)) {
            case 0:
                src = "in/main";
                if (one_in(6)) {
                    s.push_back(file("elsewhere/real", good(1)));
                    s.push_back({Item::link, src, "elsewhere/real", 0, false, {}});
                } else {
                    s.push_back(file(src, some_main(), 0, one_in(4)));
                }
                extras(s, "in");
                break;
            case 1:
                src = pick<const char *>({"in/x.txt", "in/Main", "in/.zip", "in/main.bin"}),
                s.push_back(file(src, some_main()));
                break;
            case 2:
                src = "in/broken.zip",
                s.push_back(file(src, one_in(2) ? "" : "PK not at all, but it is long enough to look at"));
                break;
            default: {
                std::vector<ZipItem> items;
                // Each at a depth of its own: between two at one depth the time of unpacking decides, a matter of luck.
                string under;
                for (uint32_t i = 0, n = below(4); i < n; i++, under += "x/")
                    items.push_back({under + some_name() + std::to_string(i) + "/main", some_main(), {}});
                if (one_in(3)) items.push_back({"main", some_main(), {}});
                if (one_in(10)) items.push_back({"../evil", "x", {}});
                src = "in/a.zip", s.push_back({Item::zip, src, "", 0, false, items});
            }
            }
            break;
        }
        default:
            style = "anything", s.push_back(folder("src"));
            for (uint32_t i = 0, n = below(7); i < n; i++) {
                string p = "src";
                for (uint32_t k = 0, depth = below(5); k < depth; k++) p += "/" + some_name();
                add_save(s, p);
            }
            if (one_in(10))
                s.push_back(file("src/manifest.json",
                                 pick<const char *>({"", "{}", "{\"format\": \"LumenSave\"}", "LumenSave"})));
            if (one_in(20)) src = "none";
        }
        // A name can be a file here and a folder there: the first one stays.
        for (size_t i = 0; i < s.size(); i++)
            for (size_t k = 0; k < i; k++) {
                const string &a = s[i].path, &b = s[k].path;
                const bool clash = (s[k].kind != Item::folder && a.rfind(b + "/", 0) == 0) ||
                                   (s[i].kind != Item::folder && b.rfind(a + "/", 0) == 0) ||
                                   (a == b && !(s[i].kind == Item::folder && s[k].kind == Item::folder));
                if (clash) {
                    s.erase(s.begin() + (long)i--);
                    break;
                }
            }
        bool read_only_slot = false;
        const uint32_t slot = below(5);
        if (slot >= 1) s.push_back(file("p/account.uid", kUidBytes));
        if (slot == 2) s.push_back(folder(dir));
        if (slot >= 3) {
            add_save(s, dir);
            for (const Item &i : s) read_only_slot |= i.read_only && i.path.rfind(dir, 0) == 0;
        }
        if (one_in(30)) s.push_back(file("p/save-tx/ready-0000000001/main", good(5)));
        const int crash = one_in(3) ? 1 + (int)below(4) : 0;
        const bool slash = one_in(6);
        where = "seed " + std::to_string(seed) + " round " + std::to_string(round) + " (" + style + ") source " + src +
                "\n";
        for (const Item &i : s) where += "    " + i.path + (i.kind == Item::link ? " -> " + i.data : "") + "\n";

        Expect expect;
        if (twice)   // two lines for one file make up for a file that has none
            expect = [&](const string &o, const string &n) {
                return o.find("resolve: ok") != string::npos &&
                       n.find(lang::english ? "not in manifest.json" : "которых нет в manifest.json") != string::npos;
            };
#ifdef _WIN32
        // libc++ deletes no read-only file, so C++ leaves the replaced save behind as .old-<token>; Rust deletes it.
        if (read_only_slot && !expect)
            expect = [&](const string &o, const string &n) {
                return o.rfind(".old-") != string::npos && n.substr(n.rfind("== ")).find(".old-") == string::npos;
            };
#else
        (void)read_only_slot;
#endif
        both(
            s,
            [&](const Api &api, string &log) {
                SaveSource out;
                fs::path from = at(src);
                if (slash && fs::is_directory(from)) from /= "";
                resolve(api, log, from, &out);
                log += snap(W);
                if (log.find("resolve: ok") == string::npos) return;
                install(api, log, crash, out.root);
                std::error_code ec;
                if (!out.temp.empty()) fs::remove_all(out.temp, ec);
                recover(api, log);
                recover(api, log);
            },
            expect);
        if (round % 1000 == 999) printf("  %ld rounds\n", round + 1), fflush(stdout);
    }
}

// ---- part kill: a process that dies at every single system call (Linux), here only the Rust code

#ifdef __linux__
// Runs f in a process of its own and kills it before its n-th system call. False: it ended by itself before that.
static bool dies_at(long n, const std::function<void()> &f) {
    const pid_t pid = fork();
    if (!pid) {
        ptrace(PTRACE_TRACEME, 0, nullptr, nullptr);
        raise(SIGSTOP);
        f();
        _exit(0);
    }
    int status;
    waitpid(pid, &status, 0);
    for (long stops = 0; stops < 2 * n; stops++) {   // one stop on the way in, one on the way out
        if (ptrace(PTRACE_SYSCALL, pid, nullptr, nullptr)) printf("ptrace is not allowed here\n"), exit(2);
        waitpid(pid, &status, 0);
        if (WIFEXITED(status) || WIFSIGNALED(status)) return false;
    }
    kill(pid, SIGKILL);
    waitpid(pid, &status, 0);
    return true;
}

static void kill_part() {
    const string uid = uid_of_slot(), dir = "p/save/" + uid;
    const Scene source = {file("new/main", good(1)), file("new/sub/x", "x")};
    const auto tree = [](const string &rel) { return snap(at(rel)); };
    long runs = 0;
    const auto check = [&](bool ok, const char *what, long n) {
        if (ok) return;
        printf("KILLED in %s at call %ld: %s\n%s", where.c_str(), n, what, snap(W).c_str());
        exit(1);
    };
    // What must hold after any crash and the recovery from it.
    const auto settled = [&](const string &was, const string &fresh, long n) {
        string note, err;
        check(kNew.recover(at("p"), at("rescue"), &note, &err), "recover says no", n);
        const string now = save_dir_name(at("p")), have = now.empty() ? "" : tree("p/save/" + now);
        check(have == was || have == fresh, "neither the old save nor the new one", n);
        check(was.empty() || have == was || tree("backup/save/" + uid) == was, "the old save has no copy", n);
        check(!fs::exists(at("p/save-import.journal")), "a journal is left", n);
        if (fs::exists(at("p/save")))
            for (const auto &e : fs::directory_iterator(at("p/save")))
                check(e.path().filename().string()[0] != '.', "something is left", n);
        runs++;
    };
    const auto set = [&](bool had) {
        clean();
        build(source);
        fs::create_directories(at("p"));
        if (had) build({file("p/account.uid", kUidBytes), file(dir + "/main", good(7)), file(dir + "/a/b", "b")});
        uids_made = 0;
    };
    for (int had = 0; had < 2; had++) {
        set(had);
        const string was = had ? tree(dir) : "", fresh = tree("new");
        where = string("an install, ") + (had ? "a save" : "no save");
        const auto run = [] {
            string e;
            kNew.install(at("p"), at("new"), at("backup"), kToken, &e);
        };
        for (long n = 1;; n++) {
            set(had);
            if (!dies_at(n, run)) break;
            settled(was, fresh, n);
        }
        // The recovery itself dies, after each of the four crashes.
        for (int crash = 1; crash <= 4; crash++)
            for (int game = 0; game < 2; game++) {
                where = string("a recovery, ") + (had ? "a save" : "no save") + ", crash " + std::to_string(crash) +
                        (game ? ", the game started" : "");
                for (long n = 1;; n++) {
                    set(had);
                    string log;
                    install(kNew, log, crash, at("new"));
                    if (game) fs::create_directories(at("p/save") / save_dir_name(at("p")));
                    if (!dies_at(n, [] {
                            string note, e;
                            kNew.recover(at("p"), at("rescue"), &note, &e);
                        }))
                        break;
                    settled(was, fresh, n);
                }
            }
    }
    printf("kill: %ld deaths, one whole save after each\n", runs);
}
#endif

int main(int argc, char **argv) {
    const long rounds = argc > 1 ? atol(argv[1]) : 2000;
    const uint64_t seed = argc > 2 ? strtoull(argv[2], nullptr, 0) : 1;
    const string only = argc > 3 ? argv[3] : "";
    if (argc > 4 && (sscanf(argv[4], "%ld/%ld", &share, &shares) != 2 || shares < 1)) return 2;
    setvbuf(stdout, nullptr, _IONBF, 0);
    W = fs::current_path() / u8("parity-проба");
    const std::vector<std::pair<const char *, std::function<void()>>> parts = {
        {"install", install_part}, {"journal", journal_part}, {"damage", damage_part},
        {"blocked", blocked_part}, {"limits", limits_part},   {"random", [&] { random_part(rounds, seed); }},
#ifdef __linux__
        {"kill", kill_part},
#endif
    };
    for (const auto &p : parts) {
        if (only.empty() ? !strcmp(p.first, "kill") : only != p.first) continue;
        part = p.first;
        compared = expected = 0;
        p.second();
        if (compared) printf("%s: %ld scenarios, %ld of them different on purpose\n", part, compared, expected);
        fflush(stdout);
    }
    clean();
    printf("saves: the same\n");
    return 0;
}
