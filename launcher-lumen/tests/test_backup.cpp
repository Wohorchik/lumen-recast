// Checks backup_saves (backup.hpp) in a folder of its own under the working directory.
// Build and run from launcher-lumen/: x86_64-w64-mingw32-clang++ -std=c++17 -static tests/test_backup.cpp -o test_backup.exe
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
    fs::remove_all(root);
    printf("%s\n", fails ? "FAILED" : "passed");
    return fails != 0;
}
