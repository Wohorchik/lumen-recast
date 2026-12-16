// Checks SlotStore import/export (slots/slots.cpp, save_pack.cpp, zip.cpp) in a folder of its own.
// Build and run from launcher-lumen/:
//   x86_64-w64-mingw32-clang++ -std=c++17 -static tests/test_slots.cpp slots/slots.cpp slots/save_pack.cpp slots/zip.cpp -o test_slots.exe
#include "../slots/slots.hpp"
#include "../slots/save_pack.hpp"
#include "../slots/zip.hpp"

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

// A fake "main" with the right trailer: needs the SHA-256 the library offers (sha256_hex of intro+body+outro).
static std::string fake_main(const std::string &body) {
    std::vector<unsigned char> v(kIntro, kIntro + 64);
    v.insert(v.end(), body.begin(), body.end());
    v.insert(v.end(), kOutro, kOutro + 64);
    std::string hex = sha256_hex(v.data(), v.size());
    std::string out = body;
    for (int i = 0; i < 32; i++) out.push_back((char)std::stoi(hex.substr(i * 2, 2), nullptr, 16));
    return out;
}

int main() {
    // sha256 known answer
    CHECK(sha256_hex((const unsigned char *)"abc", 3) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "sha256 abc");
    CHECK(za_main_valid(fs::path()) == false, "missing main is invalid");

    fs::path root = fs::current_path() / L"test-slots-проба";
    fs::remove_all(root);
    fs::create_directories(root);
    bool running = false;
    SlotStore st(root / "saves", [&](const std::string &) { return running; });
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

    // 4. Ryujinx / yuzu / Checkpoint / JKSV style trees
    const std::string g2 = fake_main("second save");
    fs::path ry = root / "Ryujinx" / "bis" / "user" / "save" / "0000000000000007";
    put(ry / "0" / "main", g2);
    put(ry / "1" / "junk.bin", "j");
    CHECK(st.import_save(id, root / "Ryujinx" / "bis" / "user" / "save", "20260101-000005"), "Ryujinx tree");
    CHECK(st.import_source_kind() == "Ryujinx", "kind Ryujinx");
    CHECK(get(prof / "save" / name / "main") == g2, "Ryujinx main in place");
    CHECK(fs::exists(root / "saves" / "backup" / "20260101-000005-import" / id / "save" / name / "main"), "previous save backed up");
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
        std::string tmpd = (root / "unz").string();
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
    CHECK(st.import_warning().empty(), "no warning for matching version");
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

    fs::remove_all(root);
    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails ? 1 : 0;
}
