// Checks report.cpp: the status.json reading, the decisions to offer a report or take a hang dump, the session folder,
// the launcher log rotation and the single-instance lock. Build and run from launcher-lumen/:
//   x86_64-w64-mingw32-clang -c ../runtime/platform/minidump_privacy_win.c -o mdp.o
//   x86_64-w64-mingw32-clang++ -std=c++17 -static tests/test_report.cpp report.cpp mdp.o -o test_report.exe
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <cstdio>
#include <string>

#include "../report.hpp"

static int fails;
#define CHECK(c, what)                                                                                                 \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            printf("FAIL: %s\n", what);                                                                                \
            fails++;                                                                                                   \
        } else printf("ok:   %s\n", what);                                                                             \
    } while (0)

static bool exists(const std::wstring &p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

int main() {
    using namespace report;

    Status s = parse_status("{\n  \"schema\": 1,\n  \"pid\": 4321,\n  \"state\": \"crash\",\n"
                            "  \"category\": \"ACCESS_VIOLATION\",\n  \"hang_ms\": 0\n}\n");
    CHECK(s.ok && s.state == "crash" && s.category == "ACCESS_VIOLATION", "state and category are read");
    CHECK(s.pid == 4321, "pid is read as a number");
    CHECK(offer_after_exit(s), "a crash offers a report");

    Status none = parse_status("");
    CHECK(!none.ok && !offer_after_exit(none), "an empty or missing status offers nothing");

    Status ok = parse_status("{\"state\":\"exited\",\"pid\":5}");
    CHECK(!offer_after_exit(ok), "a clean exit offers nothing");

    Status esc = parse_status("{\"state\": \"fatal\", \"category\": \"a\\\"b\"}");
    CHECK(esc.category == "a\"b", "escaped quote in a string");

    Status hang = parse_status("{\"state\":\"hang\",\"hang_ms\":25000}");
    CHECK(take_hang_dump(hang, true), "hang for 25 s with consent takes a dump");
    CHECK(!take_hang_dump(hang, false), "hang without consent takes no dump");
    Status short_hang = parse_status("{\"state\":\"hang\",\"hang_ms\":3000}");
    CHECK(!take_hang_dump(short_hang, true), "hang under 20 s takes no dump");
    CHECK(!take_hang_dump(s, true), "a crash is not a hang dump");

    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    std::wstring root = std::wstring(tmp) + L"lumen-report-test-" + std::to_wstring(GetCurrentProcessId());
    CreateDirectoryW(root.c_str(), nullptr);

    CHECK(!dump_consent(root), "no consent file means no dumps");
    CreateDirectoryW((root + L"\\reports").c_str(), nullptr);
    HANDLE f = CreateFileW((root + L"\\reports\\dump-consent.txt").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD w = 0;
    WriteFile(f, "1", 1, &w, nullptr);
    CloseHandle(f);
    CHECK(dump_consent(root), "consent file with 1 allows dumps");

    std::wstring dir = new_session_dir(root, 777);
    CHECK(!dir.empty() && exists(dir), "session folder is created");
    CHECK(dir.find(L"reports\\sessions\\") != std::wstring::npos && dir.find(L"-777") != std::wstring::npos,
          "session name has the stamp and pid");

    CHECK(!dump_process(nullptr, nullptr, root + L"\\x.dmp"), "a null process is refused");

    for (int i = 0; i < 3; i++) log_line(root, "line " + std::to_string(i));
    CHECK(exists(root + L"\\logs\\launcher.log"), "launcher.log is written");

    // Rotation: make launcher.log 1 MiB, then the next line moves it to launcher.1.log.
    HANDLE big = CreateFileW((root + L"\\logs\\launcher.log").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
    SetFilePointer(big, 1024 * 1024, nullptr, FILE_BEGIN);
    SetEndOfFile(big);
    CloseHandle(big);
    log_line(root, "after rotation");
    CHECK(exists(root + L"\\logs\\launcher.1.log"), "a full log rotates to launcher.1.log");

    void *lock1 = single_instance_lock();
    void *lock2 = single_instance_lock();
    CHECK(lock1 != nullptr && lock2 == nullptr, "a second launcher gets no lock");
    if (lock1) CloseHandle(lock1);

    if (fails) {
        printf("%d failed\n", fails);
        return 1;
    }
    printf("test_report ok\n");
    return 0;
}
