// Checks runtime/profile_lock.h with real processes: a second one is refused, another profile is free, and the lock of a
// killed process goes away by itself. Needs no game files.
//   cc -O2 -Wall -I runtime tests/profile_lock_check.c -o profile_lock_check && ./profile_lock_check
#include "profile_lock.h"

#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <process.h>
#define P(s) L##s
#define make_dir(p) CreateDirectoryW(p, NULL)
#define msleep(ms) Sleep(ms)
#else
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#define P(s) s
#define make_dir(p) mkdir(p, 0777)
#define msleep(ms) usleep((ms) * 1000)
#endif

static int fails;
#define CHECK(c, what) \
    do { \
        int ok_ = (c); \
        printf("%s %s\n", ok_ ? "ok:  " : "FAIL:", what); \
        fails += !ok_; \
    } while (0)

static const ProfileLockChar *A = P("lock-check-профиль-a"), *B = P("lock-check-b"), *READY = P("lock-check-ready");

static int is_there(const ProfileLockChar *p) {
#ifdef _WIN32
    return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
#else
    return !access(p, F_OK);
#endif
}

static void remove_file(const ProfileLockChar *p) {
#ifdef _WIN32
    DeleteFileW(p);
#else
    unlink(p);
#endif
}

// "hold": takes A and stays until it is killed.
static int child(void) {
    intptr_t h;
    if (profile_lock_take(A, &h) != PROFILE_LOCK_HELD) return 3;
    make_dir(READY);
    for (;;) msleep(1000);
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc > 1 && !strcmp(argv[1], "hold")) return child();
    make_dir(A);
    make_dir(B);
#ifdef _WIN32
    RemoveDirectoryW(READY);
    wchar_t self[2048], cmd[2100];
    GetModuleFileNameW(NULL, self, 2048);
    _snwprintf(cmd, 2100, L"\"%ls\" hold", self);
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof si);
    si.cb = sizeof si;
    CHECK(CreateProcessW(self, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi), "the first process starts");
#else
    rmdir(READY);
    pid_t pid = fork();
    if (!pid) {
        execl("/proc/self/exe", argv[0], "hold", (char *)NULL);
        _exit(4);
    }
#endif
    for (int i = 0; i < 200 && !is_there(READY); i++) msleep(50);
    CHECK(is_there(READY), "the first process takes the profile");
    intptr_t a = 0, b = 0;
    CHECK(profile_lock_take(A, &a) == PROFILE_LOCK_BUSY, "a second process is refused");
    CHECK(profile_lock_take(B, &b) == PROFILE_LOCK_HELD, "another profile is free");
#ifdef _WIN32
    if (!GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version"))   // Wine renames folders in use
        CHECK(!MoveFileW(A, L"lock-check-moved"), "the folder of a profile in use cannot be renamed");
    CHECK(CopyFileW(L"lock-check-профиль-a\\lumen.lock", L"lock-check-b\\copy", FALSE), "its lock file can be copied");
    TerminateProcess(pi.hProcess, 9);
    WaitForSingleObject(pi.hProcess, INFINITE);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
#else
    kill(pid, SIGKILL);
    waitpid(pid, NULL, 0);
#endif
    int r = PROFILE_LOCK_BUSY;   // the game waits up to 3 s as well (main.c profile_claim)
    for (int i = 0; i < 60 && (r = profile_lock_take(A, &a)) == PROFILE_LOCK_BUSY; i++) msleep(50);
    CHECK(r == PROFILE_LOCK_HELD, "the lock of a killed process is gone");
    if (r == PROFILE_LOCK_HELD) {
        profile_lock_drop(a);
        CHECK(profile_lock_take(A, &a) == PROFILE_LOCK_HELD, "taken again after it was dropped");
        profile_lock_drop(a);
    }
    profile_lock_drop(b);
    CHECK(profile_lock_take(P("lock-check-missing"), &a) == PROFILE_LOCK_NONE, "a missing folder: no lock, not busy");
    remove_file(P("lock-check-профиль-a/lumen.lock"));
    remove_file(P("lock-check-b/lumen.lock"));
    remove_file(P("lock-check-b/copy"));
#ifdef _WIN32
    RemoveDirectoryW(A), RemoveDirectoryW(B), RemoveDirectoryW(READY);
#else
    rmdir(A), rmdir(B), rmdir(READY);
#endif
    printf(fails ? "profile_lock_check: FAILED\n" : "profile_lock_check: passed\n");
    return fails != 0;
}
