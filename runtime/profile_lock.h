// One user of a game profile at a time. The game holds the lock for as long as it runs (main.c); the launcher takes it
// around every change of a profile's saves (launcher-lumen/slots/slots.cpp, launcher.cpp) and lets go before it starts
// the game. Two games on one profile would otherwise recover, copy and swap the same save-tx folders under each other.
//
// The lock is a byte range of <profile>/lumen.lock held by the system (flock on Linux), so it goes away with the
// process that holds it, also after a crash; the file itself stays, is empty and means nothing. Other profiles have a
// file of their own. Same idea as updater/folder_lock.py. C and C++; the path is UTF-16 on Windows.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <wchar.h>
#ifdef _WIN32
#include <windows.h>
typedef wchar_t ProfileLockChar;
#else
#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
typedef char ProfileLockChar;
#endif

// NONE: no lock could be made (the folder is missing or read-only, or its file system has no locks); nobody is known
// to use the profile, so the caller goes on without one.
enum { PROFILE_LOCK_NONE = -1, PROFILE_LOCK_BUSY, PROFILE_LOCK_HELD };

// Tries once, without waiting. *handle is set only with PROFILE_LOCK_HELD.
static inline int profile_lock_take(const ProfileLockChar *profile, intptr_t *handle) {
#ifdef _WIN32
    wchar_t path[2048];
    int n = _snwprintf(path, 2048, L"%ls\\lumen.lock", profile);
    if (n <= 0 || n >= 2048) return PROFILE_LOCK_NONE;
    // Read access is enough to lock and lets everyone copy the file. Without FILE_SHARE_DELETE nobody can delete it, or
    // rename the profile folder, while it is held.
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return PROFILE_LOCK_NONE;
    OVERLAPPED at;   // a byte far past the end: a lock on it does not stop anyone from reading the file
    ZeroMemory(&at, sizeof at);
    at.OffsetHigh = 0x40000000;
    if (!LockFileEx(f, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &at)) {
        DWORD e = GetLastError();
        CloseHandle(f);
        return e == ERROR_LOCK_VIOLATION || e == ERROR_IO_PENDING ? PROFILE_LOCK_BUSY : PROFILE_LOCK_NONE;
    }
    *handle = (intptr_t)f;
#else
    char path[4096];
    int n = snprintf(path, sizeof path, "%s/lumen.lock", profile);
    if (n <= 0 || n >= (int)sizeof path) return PROFILE_LOCK_NONE;
    int f = open(path, O_RDONLY | O_CREAT | O_CLOEXEC, 0666);
    if (f < 0) return PROFILE_LOCK_NONE;
    if (flock(f, LOCK_EX | LOCK_NB)) {
        int e = errno;
        close(f);
        return e == EWOULDBLOCK ? PROFILE_LOCK_BUSY : PROFILE_LOCK_NONE;
    }
    *handle = f;
#endif
    return PROFILE_LOCK_HELD;
}

static inline void profile_lock_drop(intptr_t handle) {   // closing the file releases its lock
#ifdef _WIN32
    CloseHandle((HANDLE)handle);
#else
    close((int)handle);
#endif
}
