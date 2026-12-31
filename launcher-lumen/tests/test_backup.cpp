// Checks backup_saves (backup.hpp) in a folder of its own under the working directory.
// Build and run from launcher-lumen/: x86_64-w64-mingw32-clang++ -std=c++17 -static tests/test_backup.cpp -o test_backup.exe
#include <windows.h>

#include "../backup.hpp"

static int fails;
#define CHECK(c, what)                                                                                                 \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            printf("FAIL: %s\n", what);                                                                                \
            fails++;                                                                                                   \
        } else printf("ok:   %s\n", what);                                                                             \
    } while (0)

namespace fs = std::filesystem;

static void put(const fs::path &p, const char *text) {
    if (FILE *f = _wfopen(p.c_str(), L"wb")) fputs(text, f), fclose(f);
}

int main() {
    fs::path root = fs::current_path() / L"test-backup-проба", profile = root / L"profile";
    fs::remove_all(root);
    fs::create_directories(profile);
    fs::path made;
    std::string err;

    CHECK(backup_saves(profile, "1", "20260101-000000", &made, &err) && made.empty(), "no save folder: nothing to copy");
    fs::create_directories(profile / L"save");
    CHECK(backup_saves(profile, "1", "20260101-000000", &made, &err) && made.empty(), "empty save folder: nothing");
    fs::create_directories(profile / L"save" / L"slot");
    put(profile / L"save" / L"slot" / L"main", "abc");
    CHECK(backup_saves(profile, "1", "20260101-000000", &made, &err) && !made.empty(), "first start with saves copies");
    CHECK(fs::file_size(made / L"save" / L"slot" / L"main") == 3, "the copy holds the file");
    CHECK(backup_saves(profile, "1", "20260101-000001", &made, &err) && made.empty(), "same build: no second copy");
    CHECK(backup_saves(profile, "2", "20260101-000000", &made, &err) && made.filename() == "save-20260101-000000-1",
          "a new build copies again, beside the older copy");
    CHECK(fs::exists(profile / L"backups" / L"save-20260101-000000"), "the older copy stays");
    fs::remove_all(profile / L"save");
    fs::create_directories(profile / L"save-tx" / L"ready-1");
    put(profile / L"save-tx" / L"ready-1" / L"main", "abcd");
    CHECK(backup_saves(profile, "3", "20260101-000002", &made, &err) && !made.empty() &&
              fs::file_size(made / L"save-tx" / L"ready-1" / L"main") == 4,
          "a save still waiting in save-tx is copied");
    // another program holds files of the folders the game never loads: the copy is still made, and the game can start
    fs::create_directories(profile / L"save" / L"slot");
    put(profile / L"save" / L"slot" / L"main", "abc");
    HANDLE held[4];
    const wchar_t *names[4] = {L"work", L"new-2", L"new", L"old"};
    for (int i = 0; i < 4; i++) {
        fs::create_directories(profile / L"save-tx" / names[i]);
        put(profile / L"save-tx" / names[i] / L"main", "half");
        held[i] = CreateFileW((profile / L"save-tx" / names[i] / L"main").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
                              0, nullptr);
    }
    CHECK(backup_saves(profile, "4", "20260101-000003", &made, &err) && !made.empty() &&
              fs::exists(made / L"save-tx" / L"ready-1" / L"main") && fs::exists(made / L"save" / L"slot" / L"main") &&
              !fs::exists(made / L"save-tx" / L"work") && !fs::exists(made / L"save-tx" / L"new-2") &&
              !fs::exists(made / L"save-tx" / L"new") && !fs::exists(made / L"save-tx" / L"old"),
          "held copies the game never loads do not stop the backup");
    CloseHandle(held[2]);
    fs::remove_all(profile / L"save-tx" / L"new");
    fs::remove_all(profile / L"save-tx" / L"ready-1");
    fs::remove_all(profile / L"save");
    CHECK(!backup_saves(profile, "5", "20260101-000004", &made, &err), "a held save-tx/old alone is the save: no start");
    CloseHandle(held[3]);
    fs::create_directories(profile / L"save-tx" / L"new");
    put(profile / L"save-tx" / L"new" / L"main", "half");
    held[2] = CreateFileW((profile / L"save-tx" / L"new" / L"main").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0,
                          nullptr);
    CHECK(!backup_saves(profile, "5", "20260101-000004", &made, &err) &&
              !fs::exists(profile / L"backups" / L"save-20260101-000004"),
          "a held save-tx/new with no save beside it may be the save: no copy, no start");
    for (int i = 0; i < 3; i++) CloseHandle(held[i]);
    fs::remove_all(root);
    printf("%s\n", fails ? "FAILED" : "passed");
    return fails != 0;
}
