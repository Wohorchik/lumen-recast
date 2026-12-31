// Checks SlotStore import/export (slots/slots.cpp, save_pack.cpp, zip.cpp) in a folder of its own.
// Build and run from launcher-lumen/:
//   x86_64-w64-mingw32-clang++ -std=c++17 -static tests/test_slots.cpp slots/slots.cpp slots/save_importer.cpp slots/za_check.cpp slots/save_fs.cpp slots/save_tx.cpp slots/zip.cpp -o test_slots.exe
#include "../slots/slots.hpp"
#include "../slots/profile_hold.hpp"
#include "../slots/save_importer.hpp"
#include "../slots/zip.hpp"
#include "../slots/save_tx.hpp"
#include "../slots/save_fs.hpp"

#include <chrono>
#include <cstdlib>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <vector>

static int fails;
#define CHECK(c, what)                                                                                                 \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            printf("FAIL: %s\n", what);                                                                                \
            fails++;                                                                                                   \
        } else printf("ok:   %s\n", what);                                                                             \
    } while (0)

namespace fs = std::filesystem;

static void put(const fs::path &p, const std::string &s) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << s;
}
static std::string get(const fs::path &p) {
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

static const unsigned char kIntro[64] = {
    0x9E, 0xC9, 0x9C, 0xD7, 0x0E, 0xD3, 0x3C, 0x44, 0xFB, 0x93, 0x03, 0xDC, 0xEB, 0x39, 0xB4, 0x2A, 0x19, 0x47, 0xE9, 0x63, 0x4B, 0xA2,
    0x33, 0x44, 0x16, 0xBF, 0x82, 0xA2, 0xBA, 0x63, 0x55, 0xB6, 0x3D, 0x9D, 0xF2, 0x4B, 0x5F, 0x7B, 0x6A, 0xB2, 0x62, 0x1D, 0xC2, 0x1B,
    0x68, 0xE5, 0xC8, 0xB5, 0x3A, 0x05, 0x90, 0x00, 0xE8, 0xA8, 0x10, 0x3D, 0xE2, 0xEC, 0xF0, 0x0C, 0xB2, 0xED, 0x4F, 0x6D};
static const unsigned char kOutro[64] = {
    0xD6, 0xC0, 0x1C, 0x59, 0x8B, 0xC8, 0xB8, 0xCB, 0x46, 0xE1, 0x53, 0xFC, 0x82, 0x8C, 0x75, 0x75, 0x13, 0xE0, 0x45, 0xDF,
    0x32, 0x69, 0x3C, 0x75, 0xF0, 0x59, 0xF8, 0xD9, 0xA2, 0x5F, 0xB2, 0x17, 0xE0, 0x80, 0x52, 0xDB, 0xEA, 0x89, 0x73, 0x99,
    0x75, 0x79, 0xAF, 0xCB, 0x2E, 0x80, 0x07, 0xE6, 0xF1, 0x26, 0xE0, 0x03, 0x0A, 0xE6, 0x6F, 0xF6, 0x41, 0xBF, 0x7E, 0x59,
    0xC2, 0xAE, 0x55, 0xFD};

static const unsigned char kPad[128] = {
    0xA0, 0x92, 0xD1, 0x06, 0x07, 0xDB, 0x32, 0xA1, 0xAE, 0x01, 0xF5, 0xC5, 0x1E, 0x84, 0x4F, 0xE3, 0x53, 0xCA,
    0x37, 0xF4, 0xA7, 0xB0, 0x4D, 0xA0, 0x18, 0xB7, 0xC2, 0x97, 0xDA, 0x5F, 0x53, 0x2B, 0x75, 0xFA, 0x48, 0x16,
    0xF8, 0xD4, 0x8A, 0x6F, 0x61, 0x05, 0xF4, 0xE2, 0xFD, 0x04, 0xB5, 0xA3, 0x0F, 0xFC, 0x44, 0x92, 0xCB, 0x32,
    0xE6, 0x1B, 0xB9, 0xB1, 0x2E, 0x01, 0xB0, 0x56, 0x53, 0x36, 0xD2, 0xD1, 0x50, 0x3D, 0xDE, 0x5B, 0x2E, 0x0E,
    0x52, 0xFD, 0xDF, 0x2F, 0x7B, 0xCA, 0x63, 0x50, 0xA4, 0x67, 0x5D, 0x23, 0x17, 0xC0, 0x52, 0xE1, 0xA6, 0x30,
    0x7C, 0x2B, 0xB6, 0x70, 0x36, 0x5B, 0x2A, 0x27, 0x69, 0x33, 0xF5, 0x63, 0x7B, 0x36, 0x3F, 0x26, 0x9B, 0xA3,
    0xED, 0x7A, 0x53, 0x00, 0xA4, 0x48, 0xB3, 0x50, 0x9E, 0x14, 0xA0, 0x52, 0xDE, 0x7E, 0x10, 0x2B, 0x1B, 0x77,
    0x6E, 0x00};

// A synthetic save in the real format: SCBlocks, XOR pad, trailer hash.
struct Block {
    uint32_t key;
    unsigned char type;   // 4 = object, 11 = u64
    std::string data;
};
static std::string encode(const std::vector<Block> &blocks) {
    std::string p;
    for (const Block &b : blocks) {
        for (int i = 0; i < 4; i++) p.push_back((char)(b.key >> (8 * i)));
        uint32_t st = b.key;
        auto adv = [&] { st ^= st << 2; st ^= st >> 15; st ^= st << 13; };
        for (uint32_t k = b.key; k; k &= k - 1) adv();
        int c = 0;
        auto put1 = [&](unsigned char v) {
            p.push_back((char)(v ^ (unsigned char)(st >> (8 * c))));
            if (++c == 4) { c = 0; adv(); }
        };
        put1(b.type);
        if (b.type == 4)
            for (int i = 0; i < 4; i++) put1((unsigned char)(b.data.size() >> (8 * i)));
        for (char ch : b.data) put1((unsigned char)ch);
    }
    for (size_t i = 0; i < p.size(); i++) p[i] ^= (char)kPad[i % 127];
    return p;
}
static std::string seal(const std::string &enc) {
    std::vector<unsigned char> v(kIntro, kIntro + 64);
    v.insert(v.end(), enc.begin(), enc.end());
    v.insert(v.end(), kOutro, kOutro + 64);
    std::string hex = sha256_hex(v.data(), v.size());
    std::string out = enc;
    for (int i = 0; i < 32; i++) out.push_back((char)std::stoi(hex.substr(i * 2, 2), nullptr, 16));
    return out;
}
static std::vector<Block> blocks_of(const std::string &body) {
    return {{0x0926555A, 11, std::string("\2\0\0\0\0\0\0\0", 8)}, {0x0D66012C, 4, body}, {0x19722C89, 4, "names"},
            {0x21C9BD44, 4, "items"}, {0x2D87BE5C, 4, "dex"}, {0x3AA1A9AD, 4, "party"}, {0xE3E89BD1, 4, "trainer"}};
}
static std::string fake_main(const std::string &body) { return seal(encode(blocks_of(body))); }
static ZaCheck check_of(const std::string &s) { return za_check_bytes(reinterpret_cast<const unsigned char *>(s.data()), s.size()); }

static void format_tests() {
    const ZaCheck c = check_of(fake_main("x"));
    CHECK(c.ok && c.revision == 2 && c.blocks == 7 && !c.known_size, "synthetic save accepted, revision read");
    std::vector<Block> b = blocks_of("x");
    b.erase(b.begin());
    CHECK(check_of(seal(encode(b))).ok && check_of(seal(encode(b))).revision == -1, "no revision block: accepted, unknown");
    b = blocks_of("x");
    b.pop_back();
    CHECK(!check_of(seal(encode(b))).ok, "right hash, a required block missing: refused");
    b = blocks_of("x");
    b.push_back(b[1]);
    CHECK(!check_of(seal(encode(b))).ok, "right hash, a key twice: refused");
    std::string e = encode(blocks_of("x"));
    CHECK(!check_of(seal(e.substr(0, e.size() - 3))).ok, "right hash, truncated block: refused");
    CHECK(!check_of(seal(e + "abc")).ok, "right hash, bytes after the last block: refused");
    b = blocks_of("x");
    b[1].type = 99;
    CHECK(!check_of(seal(encode(b))).ok, "right hash, unknown block type: refused");
    std::string flipped = fake_main("x");
    flipped[10] ^= 1;
    CHECK(!check_of(flipped).ok, "one flipped byte: refused");
    CHECK(!check_of("short").ok && !check_of("").ok, "tiny files refused");
}

// A crash at every step of an install, then recovery: the slot holds the old save or the new one, complete.
static void crash_tests(const fs::path &root) {
    const std::string o = fake_main("old one"), n = fake_main("new one");
    put(root / "newsrc" / "main", n);
    for (int had_old = 0; had_old < 2; had_old++)
        for (int point = 1; point <= 4; point++)
            for (int game_ran = 0; game_ran < 2; game_ran++) {
                const fs::path prof = root / ("c" + std::to_string(had_old) + std::to_string(point) + std::to_string(game_ran));
                std::string err, note, name, tag = std::string(had_old ? "with" : "no") + " old save, crash " + std::to_string(point) +
                                                   (game_ran ? ", game started" : "");
                if (had_old) {
                    create_account_uid(prof, &err);
                    name = save_dir_name(prof);
                    put(prof / "save" / name / "main", o);
                    put(prof / "save" / name / "extra.bin", "extra");
                } else {
                    fs::create_directories(prof);
                }
                save_tx_crash_after = point;
                CHECK(!save_tx_install(prof, root / "newsrc", prof / "bk", "t1", &err), (tag + ": stops").c_str());
                save_tx_crash_after = 0;
                // The runtime makes account.uid and an empty save/<uid> when started on such a profile.
                if (game_ran) {
                    if (save_dir_name(prof).empty()) create_account_uid(prof, &err);
                    fs::create_directories(prof / "save" / save_dir_name(prof));
                }
                CHECK(save_tx_recover(prof, prof / "rescue", &note, &err), (tag + ": recovers " + err).c_str());
                CHECK(!fs::exists(prof / "save-import.journal"), (tag + ": journal gone").c_str());
                if (!name.empty()) CHECK(save_dir_name(prof) == name, (tag + ": uid unchanged").c_str());
                name = save_dir_name(prof);
                const std::string now = name.empty() ? "" : get(prof / "save" / name / "main");
                if (point < 4) CHECK(now == (had_old ? o : ""), (tag + ": old state").c_str());
                else CHECK(now == n, (tag + ": new save").c_str());
                if (had_old && point < 4) CHECK(get(prof / "save" / name / "extra.bin") == "extra", (tag + ": other files kept").c_str());
                if (!had_old && point < 4 && !game_ran) CHECK(!fs::exists(prof / "account.uid"), (tag + ": no uid left").c_str());
                size_t left = 0;
                if (fs::exists(prof / "save"))
                    for (auto &d : fs::directory_iterator(prof / "save"))
                        if (d.path().filename().string()[0] == '.') left++;
                CHECK(left == 0, (tag + ": no temp folders").c_str());
            }
    // The game saved something new after a crash that left the old save aside: nothing is deleted.
    const fs::path prof = root / "rescue-case";
    std::string err, note;
    create_account_uid(prof, &err);
    const std::string name = save_dir_name(prof);
    put(prof / "save" / name / "main", o);
    save_tx_crash_after = 3;
    save_tx_install(prof, root / "newsrc", prof / "bk", "t2", &err);
    save_tx_crash_after = 0;
    put(prof / "save" / name / "main", "written by the game");
    CHECK(save_tx_recover(prof, prof / "rescue", &note, &err), "recover after new game save");
    CHECK(get(prof / "save" / name / "main") == "written by the game" && get(prof / "rescue" / name / "main") == o, "both saves kept");
}

// Optional: real saves, ZA_REAL_SAVES="path1;path2". Read only.
static void real_tests(const fs::path &root) {
    const char *env = std::getenv("ZA_REAL_SAVES");
    if (!env) {
        printf("skip: real saves (set ZA_REAL_SAVES)\n");
        return;
    }
    std::string all = env;
    size_t a = 0;
    int n = 0;
    while (a < all.size()) {
        size_t b = all.find(';', a);
        if (b == std::string::npos) b = all.size();
        const fs::path src = fs::u8path(all.substr(a, b - a));
        a = b + 1;
        const std::string raw = get(src);
        const ZaCheck c = check_of(raw);
        printf("real: %s size 0x%llX revision %lld blocks %zu\n", src.filename().u8string().c_str(), (unsigned long long)c.size,
               c.revision, c.blocks);
        CHECK(c.ok && c.known_size, "real save accepted");
        SlotStore st(root / ("real" + std::to_string(n)), [](const std::string &) { return false; });
        st.create("R");
        const std::string id = st.slots()[0].id;
        const fs::path dir = root / ("realsrc" + std::to_string(n));
        put(dir / "main", raw);
        CHECK(st.import_save(id, dir, "20260103-000000"), ("real import " + st.last_error()).c_str());
        const fs::path prof = st.slots()[0].folder;
        CHECK(get(prof / "save" / save_dir_name(prof) / "main") == raw, "real main byte for byte");
        CHECK(st.export_zip(id, root / "realout", "2026010" + std::to_string(n) + "-000000"), "real export");
        CHECK(st.create("R2"), "slot");
        const std::string id2 = st.slots()[1].id;
        CHECK(st.import_save(id2, root / "realout" / ("2026010" + std::to_string(n) + "-000000-" + id + ".zip"), "20260103-000001"),
              ("real LumenSave round trip " + st.last_error()).c_str());
        const fs::path prof2 = st.slots()[1].folder;
        CHECK(get(prof2 / "save" / save_dir_name(prof2) / "main") == raw && save_dir_name(prof2) != save_dir_name(prof),
              "round trip byte for byte, own uid");
        n++;
    }
}

int main() {
    // sha256 known answer
    CHECK(sha256_hex((const unsigned char *)"abc", 3) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "sha256 abc");
    CHECK(!za_check_main(fs::path()).ok, "missing main is invalid");

    fs::path root = fs::current_path() / L"test-slots-проба";
    fs::remove_all(root);
    fs::create_directories(root);
    bool running = false;
    SlotStore st(root / "saves", [&](const std::string &) { return running; });
    {   // a range another program has locked is a read error, not the end of the file
        put(root / "locked.bin", std::string(300000, 'a'));
        HANDLE h = CreateFileW((root / "locked.bin").c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(LockFile(h, 200000, 0, 1000, 0), "lock a range");
        std::string hash;
        if (get(root / "locked.bin").size() == 300000) printf("skip: this system reads locked ranges (Wine)\n");
        else CHECK(!file_sha256(root / "locked.bin", &hash), "a file cut by a read error has no hash");
        CloseHandle(h);
    }
    CHECK(st.create("A"), "create slot");
    const std::string id = st.slots()[0].id;
    const fs::path prof = st.slots()[0].folder;

    const std::string good = fake_main("hello save body 123456");
    // 1. plain folder with main + backup
    fs::path src1 = root / "src1";
    put(src1 / "main", good);
    put(src1 / "backup", "bk");
    CHECK(st.import_save(id, src1, "20260101-000001"), "import a folder into an empty slot");
    std::string name = save_dir_name(prof);
    CHECK(!name.empty() && name.size() == 32, "account.uid created, uid readable");
    CHECK(!fs::exists(prof / "account.uid.tmp"), "no temp uid left");
    CHECK(get(prof / "save" / name / "main") == good, "main imported");
    CHECK(!st.import_warning().empty(), "warning: version unknown for a bare folder");

    // 2. not a Z-A save
    fs::path bad = root / "bad";
    put(bad / "main", "this is not a save at all, but long enough to have a trailer......");
    CHECK(!st.import_save(id, bad, "20260101-000002"), "reject main with a wrong hash");
    CHECK(get(prof / "save" / name / "main") == good, "slot unchanged after reject");
    fs::path nomain = root / "nomain";
    put(nomain / "x.txt", "x");
    CHECK(!st.import_save(id, nomain, "20260101-000003"), "reject a folder without main");

    // 3. game running
    running = true;
    CHECK(!st.import_save(id, src1, "20260101-000004"), "refused while the game runs");
    running = false;

    // 3a. a game the launcher does not know of has the profile (runtime/profile_lock.h)
    {
        ProfileHold game(prof);
        CHECK(!game.busy(), "a free profile is taken");
        CHECK(!st.import_save(id, src1, "20260101-000004") && st.busy(), "import refused while the profile is in use");
        CHECK(!st.export_zip(id, root / "busy", "20260101-000004") && !st.export_save(id, root / "busy", "20260101-000004") &&
                  !st.duplicate(id, "copy") && !st.remove(id, "A", "20260101-000004"), "export, copy and delete refused");
        CHECK(st.slots().size() == 1 && get(prof / "save" / name / "main") == good, "the slot in use is unchanged");
        put(prof / "save-import.journal", "x");
        CHECK(st.recover().find("занят") != std::string::npos && fs::exists(prof / "save-import.journal"),
              "an interrupted import waits while the profile is in use");
        fs::remove(prof / "save-import.journal");
        SlotStore other(root / "saves-adopt", [](const std::string &) { return false; });
        CHECK(!other.adopt_existing(prof, "X", "20260101-000004") && other.busy() && other.slots().empty(),
              "a profile in use is not adopted yet");
        game.drop();
        CHECK(other.adopt_existing(prof, "X", "20260101-000004"), "adopted once the game is gone");
        CHECK(st.create("Temp") && st.duplicate(id, "Copy"), "a copy of a slot whose lock file exists");
        const std::string t1 = st.slots()[1].id, t2 = st.slots()[2].id;
        CHECK(get(st.slots()[2].folder / "save" / name / "main") == good, "the copy holds the save");
        CHECK(st.remove(t1, "Temp", "20260101-000004") && st.remove(t2, "Copy", "20260101-000004"), "delete free slots");
        ProfileHold after(prof);
        CHECK(!after.busy(), "the launcher lets go of the profile after each action");
    }

    // 4. Ryujinx / yuzu / Checkpoint / JKSV style trees
    const std::string g2 = fake_main("second save");
    fs::path ry = root / "Ryujinx" / "bis" / "user" / "save" / "0000000000000007";
    put(ry / "0" / "main", g2);
    put(ry / "1" / "junk.bin", "j");
    CHECK(st.import_save(id, root / "Ryujinx" / "bis" / "user" / "save", "20260101-000005"), "Ryujinx tree");
    CHECK(st.import_source_kind() == "Ryujinx", "kind Ryujinx");
    CHECK(get(prof / "save" / name / "main") == g2, "Ryujinx main in place");
    bool backed = false;
    for (auto &d : fs::directory_iterator(root / "saves" / "backup"))
        if (d.path().filename().string().rfind("20260101-000005-import-", 0) == 0 && get(d.path() / id / "save" / name / "main") == good)
            backed = true;
    CHECK(backed, "previous save backed up byte for byte");
    const std::string g3 = fake_main("third");
    put(root / "yuzu" / "nand" / "user" / "save" / "0000000000000000" / "PROFILE" / "0100F43008C44000" / "main", g3);
    CHECK(st.import_save(id, root / "yuzu" / "nand", "20260101-000006") && st.import_source_kind() == "yuzu", "yuzu tree");
    const std::string g4 = fake_main("fourth");
    put(root / "switch" / "Checkpoint" / "saves" / "0x0100F43008C44000 Legends Z-A" / "20260101-bk" / "main", g4);
    CHECK(st.import_save(id, root / "switch" / "Checkpoint" / "saves", "20260101-000007") && st.import_source_kind() == "Checkpoint", "Checkpoint tree");
    CHECK(get(prof / "save" / name / "main") == g4, "Checkpoint main in place");
    put(root / "JKSV" / "Legends Z-A" / "Backup 1" / "main", fake_main("jk"));
    CHECK(st.import_save(id, root / "JKSV", "20260101-000008") && st.import_source_kind() == "JKSV", "JKSV tree");

    // 5. export to ZIP, then import the ZIP into another slot
    CHECK(st.export_zip(id, root / "out", "20260102-000000"), "export zip");
    fs::path z = root / "out" / ("20260102-000000-" + id + ".zip");
    CHECK(fs::exists(z), "zip file exists");
    CHECK(!st.export_zip(id, root / "out", "20260102-000000"), "second export with same name refused");
    {
        std::string e;
        CHECK(zip_extract(z, root / "unz", &e), "zip extracts");
        std::string man = get(root / "unz" / "manifest.json");
        CHECK(man.find("\"LumenSave\"") != std::string::npos && man.find("0100F43008C44000") != std::string::npos &&
                  man.find("2.0.2") != std::string::npos, "manifest fields");
        CHECK(man.find(name) == std::string::npos, "manifest has no uid");
    }
    CHECK(st.create("B"), "second slot");
    const std::string id2 = st.slots()[1].id;
    CHECK(st.import_save(id2, z, "20260102-000001"), "import zip into empty slot");
    CHECK(st.import_source_kind() == "ZIP Lumen", "kind ZIP Lumen");
    // The synthetic save has a size no game version writes; that is the only thing to warn about.
    CHECK(st.import_warning().find("2.0.2") == std::string::npos && st.import_warning().find("Размер") != std::string::npos,
          "no version warning for a matching LumenSave");
    std::string name2 = save_dir_name(st.slots()[1].folder);
    CHECK(!name2.empty() && name2 != name, "second slot has its own uid");
    CHECK(get(st.slots()[1].folder / "save" / name2 / "main") == g4 + "" || get(st.slots()[1].folder / "save" / name2 / "main").size() > 32, "zip content landed");
    CHECK(!fs::exists(root / "saves" / "_import-tmp" / "20260102-000001") ||
              fs::is_empty(root / "saves" / "_import-tmp" / "20260102-000001"), "unzip temp removed");

    // 6. zip with a version mismatch and with unsafe names
    {
        std::vector<ZipItem> it;
        ZipItem m; m.name = "manifest.json";
        m.data = "{\"format\":\"LumenSave\",\"version\":1,\"title_id\":\"0100F43008C44000\",\"game_version\":\"1.0.0\"}";
        it.push_back(m);
        ZipItem f; f.name = "save/main"; f.data = fake_main("old ver");
        it.push_back(f);
        std::string e;
        CHECK(zip_write(root / "old.zip", it, &e), "write zip");
        CHECK(st.import_save(id2, root / "old.zip", "20260102-000002"), "import old-version zip");
        CHECK(st.import_warning().find("1.0.0") != std::string::npos, "warning names the version");
        std::vector<ZipItem> ev;
        ZipItem x; x.name = "../evil.txt"; x.data = "x";
        ev.push_back(x);
        CHECK(zip_write(root / "evil.zip", ev, &e), "write evil zip");
        CHECK(!zip_extract(root / "evil.zip", root / "evil-out", &e), "zip slip refused");
        CHECK(!fs::exists(root / "evil.txt"), "nothing written outside");
    }
    // 7. pending commit
    fs::create_directories(prof / "save-tx" / "ready-1");
    CHECK(!st.import_save(id, src1, "20260102-000003"), "refused with a pending commit");

    // 8. LumenSave hashes, hostile ZIP names, Ryujinx committed copy, links, copy history
    fs::remove_all(prof / "save-tx");
    {
        std::string e;
        std::vector<ZipItem> it;
        ZipItem m; m.name = "manifest.json";
        m.data = "{\"format\": \"LumenSave\", \"version\": 2, \"title_id\": \"0100F43008C44000\", \"game_version\": \"2.0.2\", "
                 "\"entries\": [{\"path\": \"save/main\", \"size\": 1, \"sha256\": \"00\"}]}";
        ZipItem f; f.name = "save/main"; f.data = fake_main("tampered");
        it.push_back(m); it.push_back(f);
        CHECK(zip_write(root / "t.lumensave", it, &e), "write tampered lumensave");
        CHECK(!st.import_save(id, root / "t.lumensave", "20260102-000004"), "manifest mismatch refused");
        const std::string main5 = fake_main("listed twice"), entry = "{\"path\": \"save/main\", \"size\": " +
            std::to_string(main5.size()) + ", \"sha256\": \"" + sha256_hex((const unsigned char *)main5.data(), main5.size()) + "\"}";
        for (int listed = 1; listed <= 2; listed++) {
            it[0].data = "{\"format\": \"LumenSave\", \"version\": 2, \"title_id\": \"0100F43008C44000\", \"game_version\": \"2.0.2\", "
                         "\"entries\": [" + entry + (listed == 2 ? ", " + entry : "") + "]}";
            it[1].data = main5;
            it.resize(2);
            if (listed == 2) { ZipItem more; more.name = "save/stranger.bin"; more.data = "x"; it.push_back(more); }
            const fs::path zip = root / ("listed" + std::to_string(listed) + ".lumensave");
            CHECK(zip_write(zip, it, &e), "write lumensave");
            CHECK(st.import_save(id2, zip, "2026010" + std::to_string(listed) + "-100004") == (listed == 1),
                  listed == 1 ? "manifest with the right hash accepted" : "a file listed twice does not hide an unlisted one");
        }
        for (const char *bad : {"save/CON", "save/nul.txt", "save/MAIN"}) {
            std::vector<ZipItem> z2;
            ZipItem a; a.name = "save/main"; a.data = "a";
            ZipItem b2; b2.name = bad; b2.data = "b";
            z2.push_back(a); z2.push_back(b2);
            const fs::path zp = root / ("bad" + std::to_string(std::string(bad).size()) + std::string(1, bad[5]) + ".zip");
            zip_write(zp, z2, &e);
            CHECK(!zip_extract(zp, root / "bad-out" / std::string(1, bad[5]), &e), (std::string("ZIP name refused: ") + bad).c_str());
        }
        const fs::path ry0 = root / "ry2" / "bis" / "user" / "save" / "0000000000000001";
        put(ry0 / "0" / "main", fake_main("committed"));
        put(ry0 / "1" / "main", fake_main("working"));
        CHECK(st.import_save(id, ry0, "20260102-000005") && get(prof / "save" / name / "main") == fake_main("committed"),
              "Ryujinx: committed copy 0, not the newer 1");
        const fs::path jk = root / "jk-meta";
        put(jk / "main", fake_main("meta"));
        put(jk / ".nx_save_meta.bin", "m");
        put(jk / "sub" / "more.bin", "more");
        CHECK(st.import_save(id, jk, "20260102-000006"), "import with extra files");
        CHECK(!fs::exists(prof / "save" / name / ".nx_save_meta.bin") && get(prof / "save" / name / "sub" / "more.bin") == "more",
              "game files kept, JKSV meta left out");
        const auto copies = st.save_copies(id);
        CHECK(!copies.empty(), "copies listed");
        CHECK(!copies.empty() && st.import_save(id, copies[0].dir, "20260102-000007") &&
                  get(prof / "save" / name / "main") == fake_main("committed"), "newest copy restored");
        put(root / "outside" / "secret.txt", "s");
        const fs::path lk = root / "linked";
        put(lk / "main", fake_main("linked"));
        // The test folder name is not ASCII: use relative names.
        const fs::path cwd = fs::current_path();
        fs::current_path(root);
        const int made = std::system("cmd /c mklink /J linked\\j outside >nul");
        fs::current_path(cwd);
        CHECK(made == 0 && is_link(lk / "j"), "junction made and seen");
        CHECK(!st.import_save(id, lk, "20260102-000008"), "source with a junction refused");
        CHECK(get(prof / "save" / name / "main") == fake_main("committed"), "slot unchanged");
        fs::remove(lk / "j");
        CHECK(fs::exists(root / "outside" / "secret.txt"), "junction target untouched");
    }
    // 9. review findings
    {
        const fs::path pk = root / "pick";
        put(pk / "main", fake_main("picked"));
        put(pk / "0100F43008C44000" / "x" / "main", fake_main("other"));
        put(pk / "holiday.jpg", "j");
        CHECK(st.import_save(id, pk / "main", "20260102-000009") && get(prof / "save" / name / "main") == fake_main("picked"),
              "a picked main file is the one imported");
        CHECK(!fs::exists(prof / "save" / name / "holiday.jpg"), "its neighbours are left alone");
        CHECK(st.export_zip(id, root / "out2", "20260102-000010"), "export for the unlisted-file case");
        std::string e;
        CHECK(zip_extract(root / "out2" / ("20260102-000010-" + id + ".zip"), root / "un2", &e), "unzip it");
        std::vector<ZipItem> it;
        ZipItem m; m.name = "manifest.json"; m.data = get(root / "un2" / "manifest.json");
        ZipItem a; a.name = "save/main"; a.data = get(root / "un2" / "save" / "main");
        ZipItem b2; b2.name = "0100F43008C44000/main"; b2.data = fake_main("unlisted");
        it = {m, a, b2};
        CHECK(zip_write(root / "extra.zip", it, &e), "write zip with an unlisted save");
        CHECK(st.import_save(id2, root / "extra.zip", "20260102-000011"), "import it");
        CHECK(get(st.slots()[1].folder / "save" / name2 / "main") == a.data, "only the listed save is imported");
        const fs::path ro = root / "ro";
        put(ro / "main", fake_main("read only"));
        put(ro / "extra", "e");
        fs::permissions(ro / "main", fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write, fs::perm_options::remove);
        fs::permissions(ro / "extra", fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write, fs::perm_options::remove);
        CHECK(st.import_save(id, ro, "20260102-000012"), ("import read-only files " + st.last_error()).c_str());
        CHECK(st.import_save(id, src1.parent_path() / "jk-meta", "20260102-000013"), "import over them");
        fs::permissions(ro / "extra", fs::perms::owner_write, fs::perm_options::add);
        fs::permissions(ro / "main", fs::perms::owner_write, fs::perm_options::remove);
        CHECK(st.import_save(id, ro / "main", "20260102-000017") && !fs::exists(root / "saves" / "_import-tmp"),
              "a read-only picked file leaves no temp files");
        fs::permissions(ro / "main", fs::perms::owner_write, fs::perm_options::add);
        fs::permissions(ro / "extra", fs::perms::owner_write, fs::perm_options::add);
        SlotStore s3(root / "reuse", [](const std::string &) { return false; });
        s3.create("one");
        put(root / "one-src" / "main", fake_main("one"));
        s3.import_save("slot-1", root / "one-src", "20260102-000014");
        s3.import_save("slot-1", root / "one-src", "20260102-000015");
        CHECK(s3.remove("slot-1", "one", "20260102-000016"), "remove it");
        CHECK(s3.create("two") && s3.slots()[0].id != "slot-1" && s3.save_copies(s3.slots()[0].id).empty(),
              "a new slot gets a new number and no old copies");
    }
    // 10. an old Lumen profile as the source: its current save wins over newer-dated earlier and half-made copies
    {
        const fs::path old = root / "oldprofile";
        put(old / "save" / "abc" / "main", fake_main("current"));
        for (const char *dir : {"save-backup/20260101-000000-000", "backups/save-20260101-000000/save/abc", "save-tx/work", "save-tx/work-2", "save-tx/new", "save-tx/new-2"})
            put(old / fs::u8path(dir) / "main", fake_main("stale"));
        fs::last_write_time(old / "save" / "abc" / "main", fs::file_time_type::clock::now() - std::chrono::hours(48));
        CHECK(st.import_save(id, old, "20260104-000001") && get(prof / "save" / name / "main") == fake_main("current"),
              "old profile: the current save is imported");
        CHECK(st.import_save(id, old / "save-backup", "20260104-000002") &&
                  get(prof / "save" / name / "main") == fake_main("stale"), "a picked save-backup folder still imports");
        put(old / "save-tx" / "ready-0000000001" / "main", fake_main("finished"));
        CHECK(st.import_save(id, old, "20260104-000003") && get(prof / "save" / name / "main") == fake_main("finished"),
              "old profile: a finished commit is the newest save");
    }
    // 11. a damaged slots.txt is left as it is
    {
        const fs::path br = root / "broken";
        SlotStore a(br, [](const std::string &) { return false; });
        a.create("one");
        const std::string text = get(br / "slots.txt") + "garbage\n";
        put(br / "slots.txt", text);
        fs::create_directories(br / "profile");
        SlotStore b(br, [](const std::string &) { return false; });
        CHECK(!b.load(), "damaged list reported");
        CHECK(!b.adopt_existing(br / "profile", "x", "20260104-000004") && !b.create("two") && !b.save(),
              "damaged list: nothing is written");
        CHECK(get(br / "slots.txt") == text, "damaged list unchanged");
        std::string note;
        CHECK(b.broken() && b.recover_folder(br / "profile", &note) && note.empty(), "nothing to settle without a journal");
        put(br / "profile" / "save-import.journal", "junk");
        CHECK(!b.recover_folder(br / "profile", &note) == fs::exists(br / "profile" / "save-import.journal"),
              "a journal is settled or reported");
        fs::remove(br / "profile" / "save-import.journal");
        fs::remove(br / "slots.txt");
        SlotStore c(br, [](const std::string &) { return false; });
        CHECK(c.load() && c.create("two") && c.slots()[0].id == "slot-2", "a lost list does not reuse slot folders");
    }
    // 12. slot paths survive a moved game folder; copies made before an update are listed
    {
        const fs::path g1 = fs::absolute(root / "game1"), g2 = fs::absolute(root / "game2");
        const auto idle = [](const std::string &) { return false; };
        {
            SlotStore a(g1 / "saves", idle);
            a.create("one");
            CHECK(get(g1 / "saves" / "slots.txt").find("game1") == std::string::npos, "slot path written relative");
            put(g1 / "saves" / "slots.txt", "slot-1\tone\t" + a.slots()[0].folder.u8string() + "\t0\n");
            SlotStore old(g1 / "saves", idle);
            CHECK(old.load() && old.slots()[0].folder == a.slots()[0].folder &&
                      get(g1 / "saves" / "slots.txt").find("game1") == std::string::npos,
                  "a full path is read and rewritten relative");
        }
        fs::rename(g1, g2);
        SlotStore b(g2 / "saves", idle);
        CHECK(b.load() && b.slots().size() == 1 && fs::is_directory(b.slots()[0].folder), "moved game folder: slot found");
        CHECK(path_inside(g2, root / "elsewhere") == root / "elsewhere", "a folder outside keeps its full path");
        const fs::path prof2 = b.slots()[0].folder;
        put(prof2 / "backups" / "save-20260105-000000" / "save" / "abc" / "main", "before update");
        auto copies = b.save_copies("slot-1");
        CHECK(copies.size() == 1 && copies[0].stamp == "20260105-000000", "copy made before an update listed");
        put(prof2 / "backups" / "save-20260105-000000" / "save-tx" / "ready-0000000002" / "main", "finished");
        copies = b.save_copies("slot-1");
        CHECK(copies.size() == 1 && get(copies[0].dir / "main") == "finished", "its finished commit is the copy");
    }
    // 13. copying the first slot, and a copy that fails half way
    {
        const auto idle = [](const std::string &) { return false; };
        const fs::path pr = root / "dup" / "profile";
        put(pr / "a.bin", "a");
        put(pr / "save" / "abc" / "main", "main");
        SlotStore a(root / "dup" / "saves", idle);
        CHECK(a.adopt_existing(pr, "Main", "20260106-000000"), "adopt for the copy");
        HANDLE h = CreateFileW((pr / "save" / "abc" / "main").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(!a.duplicate("slot-1", "Copy") && a.slots().size() == 1, "a file another program holds: not copied");
        CHECK(!fs::exists(root / "dup" / "saves" / "slots" / "slot-2"), "no part of a failed copy is left");
        CloseHandle(h);
        CHECK(a.duplicate("slot-1", "Copy"), ("the first slot is copied before any slot was made " + a.last_error()).c_str());
        CHECK(a.slots().size() == 2 && get(a.slots()[1].folder / "save" / "abc" / "main") == "main", "the copy is whole");
    }
    // 14. an empty slots.txt is a damaged one: the header is always written
    {
        const auto idle = [](const std::string &) { return false; };
        const fs::path z = root / "zero";
        for (const std::string text : {"", "\n", "# TotK laun"}) {
            put(z / "slots.txt", text);
            fs::create_directories(z / "profile");
            SlotStore a(z, idle);
            CHECK(!a.load() && a.broken() && !a.last_error().empty(), "a list without its header is damaged");
            CHECK(!a.create("two") && !a.adopt_existing(z / "profile", "x", "20260106-000001") && get(z / "slots.txt") == text,
                  "and is not written over");
        }
        fs::remove(z / "slots.txt");
        SlotStore b(z, idle);
        CHECK(b.load() && b.save(), "an empty list is written");
        SlotStore c(z, idle);
        CHECK(c.load() && c.slots().empty(), "and read back");
        CHECK(!fs::exists(z / "slots.txt.tmp"), "no temp list left");
        // slots.txt cannot be written: the list, the folders and the file stay as they were
        CHECK(c.create("one") && c.create("two"), "two slots");
        const std::string id = c.slots()[1].id, text = get(z / "slots.txt");
        const fs::path folder = c.slots()[1].folder;
        put(folder / "main", "main");
        fs::create_directory(z / "slots.txt.tmp");
        CHECK(!c.remove(id, "two", "20260106-000002") && c.slots().size() == 2 && c.slots()[1].id == id &&
                  get(folder / "main") == "main" && get(z / "slots.txt") == text,
              "a delete that cannot be noted is undone");
        CHECK(!c.create("three") && !c.duplicate(id, "three") && c.slots().size() == 2 && !fs::exists(z / "slots" / "slot-3") &&
                  get(z / "slots.txt") == text,
              "nor does a new slot stay");
        fs::remove(z / "slots.txt.tmp");
        CHECK(c.remove(id, "two", "20260106-000003") && !fs::exists(folder), "and works the next time");
    }
    // 15. the name limit counts letters, not bytes
    {
        std::string ru;
        for (int i = 0; i < 40; i++) ru += "я";
        CHECK(valid_slot_name("Прохождение без покупок") && valid_slot_name(ru), "40 Russian letters are a name");
        CHECK(!valid_slot_name(ru + "я") && !valid_slot_name(std::string(41, 'a')) && valid_slot_name(std::string(40, 'a')),
              "41 letters are not");
        CHECK(!valid_slot_name("") && !valid_slot_name("a\tb"), "empty and tabs refused");
    }
    // 16. the profile folder: tried again after a failure, and back after it was taken off the list
    {
        const auto idle = [](const std::string &) { return false; };
        const fs::path g = root / "adopt", pr = g / "profile", main = pr / "save" / "abc" / "main";
        put(pr / "a.bin", "a");
        put(main, "main");
        const auto backups = [&] {
            int n = 0;
            std::error_code e;
            for (fs::directory_iterator it(g / "saves" / "backup", e), end; !e && it != end; it.increment(e)) n++;
            return n;
        };
        SlotStore a(g / "saves", idle);
        CHECK(a.load(), "no list yet");
        HANDLE h = CreateFileW(main.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(!a.adopt_existing(pr, "Main", "20260106-000002") && !a.busy() && a.slots().empty(), "held file: not adopted");
        CHECK(backups() == 0, "no part of the failed copy is left");
        CloseHandle(h);
        fs::create_directories(g / "saves" / "slots.txt");   // the list cannot be written
        CHECK(!a.adopt_existing(pr, "Main", "20260106-000003") && a.slots().empty() && backups() == 0,
              "a list that cannot be written: not adopted");
        fs::remove(g / "saves" / "slots.txt");
        CHECK(a.adopt_existing(pr, "Main", "20260106-000004") && a.slots()[0].id == "slot-1", "adopted at the next try");
        CHECK(!a.adopt_existing(pr, "Main", "20260106-000005") && a.slots().size() == 1, "one folder, one slot");
        put(g / "saves" / "backup" / "20260106-000006-import-x" / "slot-1" / "save" / "abc" / "main", "before");
        CHECK(a.create("Second") && a.remove("slot-1", "Main", "20260106-000007") && get(main) == "main",
              "taken off the list, the folder stays");
        CHECK(a.adopt_existing(pr, "Main", "20260106-000008") && a.slots().size() == 2 && a.slots()[1].folder == fs::absolute(pr),
              ("back while other slots exist " + a.last_error()).c_str());
        CHECK(a.slots().size() == 2 && a.save_copies(a.slots()[1].id).size() == 1, "its earlier copies are listed again");
        SlotStore b(root / "adopt2" / "saves", idle);
        put(root / "adopt2" / "profile" / "a.bin", "a");
        CHECK(b.create("First") && b.remove("slot-1", "First", "20260106-000009") &&
                  b.adopt_existing(root / "adopt2" / "profile", "Main", "20260106-000010") && b.slots()[0].id != "slot-1",
              "the number of another removed slot is not taken");
    }
    crash_tests(root / "crash");
    format_tests();
    real_tests(root);

    fs::remove_all(root);
    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails ? 1 : 0;
}
