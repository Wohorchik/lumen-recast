// The process test_minidump_privacy.cpp crashes and dumps. Never shipped.
//   minidump_crash_child.exe <mode> <dump path> <event name> --private-marker=CMD_PRIVATE_MARKER_<id>
// mode private: a real access violation; the unhandled exception filter writes the report dump with the same code as
//               the game's crash handler (runtime/platform/win32.c -> mdp_write_report_dump).
// mode full:    the same crash, but the filter writes MiniDumpWithFullMemory with no filter: the positive control that
//               shows the markers are in the process and the scanner finds them. Test only.
// mode legacy:  the same crash with the report type before this change (0x21000, no callback), for comparison.
// mode 0x<hex>: the same crash with this dump type and no callback (experiments, reported only).
// mode hang:    sets the event and waits, for the launcher's dump from outside (report::dump_process).
// The parent puts ENV_PRIVATE_MARKER_<id> in the environment and the executable in a PATH_PRIVATE_MARKER_<id> folder;
// the crashing (or waiting) frame holds STACK_PRIVATE_MARKER_<id> in ASCII and UTF-16 on its stack, as the game's
// stack can hold a path.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <cwchar>

#include "../../runtime/platform/minidump_privacy_win.h"

static wchar_t g_mode[16], g_dump[1024];
static HMODULE g_dbghelp;
static MdpWriteDumpFn g_write;

static LONG WINAPI crash_filter(EXCEPTION_POINTERS *ep) {
    HANDLE f = CreateFileW(g_dump, GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                           nullptr);
    if (f == INVALID_HANDLE_VALUE) ExitProcess(3);
    BOOL ok = FALSE;
    if (!wcscmp(g_mode, L"private")) {
        static MdpContext ctx;   // prepared at the crash, as the game does
        ok = mdp_write_report_dump(g_dbghelp, g_write, GetCurrentProcess(), GetCurrentProcessId(), f, ep,
                                   GetCurrentThreadId(), &ctx);
        if (!ok) fprintf(stderr, "child: private dump failed: %s\n", ctx.error ? ctx.error : "?");
    } else {
#pragma pack(push, 4)
        struct { DWORD tid; EXCEPTION_POINTERS *ep; BOOL client; } ei = {GetCurrentThreadId(), ep, FALSE};
#pragma pack(pop)
        int type = !wcscmp(g_mode, L"full") ? 0x2 /* MiniDumpWithFullMemory */ | 0x1000 : 0x21000;
        if (!wcsncmp(g_mode, L"0x", 2)) type = (int)wcstoul(g_mode, nullptr, 16);   // experiment: this type, no callback
        ok = g_write(GetCurrentProcess(), GetCurrentProcessId(), f, type, &ei, nullptr, nullptr);
    }
    CloseHandle(f);
    fflush(stderr);
    if (!ok) ExitProcess(4);
    return EXCEPTION_EXECUTE_HANDLER;   // the process ends with the exception code (0xC0000005)
}

// Keeps the marker on this frame's stack until the fault (or the wait).
__attribute__((noinline)) static void marker_frame(const char *id, bool hang, HANDLE ready) {
    volatile char a[96];
    volatile wchar_t w[96];
    char tmp[96];
    snprintf(tmp, sizeof tmp, "STACK_PRIVATE_MARKER_%s", id);
    for (size_t i = 0; i < sizeof tmp; i++) {
        a[i] = tmp[i];
        w[i] = (wchar_t)(unsigned char)tmp[i];
        if (!tmp[i]) break;
    }
    if (hang) {
        SetEvent(ready);
        for (;;) Sleep(1000);
    }
    volatile int *p = nullptr;
    *p = (int)a[0] + (int)w[0];   // a real access violation
}

int wmain(int argc, wchar_t **argv) {
    if (argc < 5) return 2;
    wcsncpy(g_mode, argv[1], 15);
    wcsncpy(g_dump, argv[2], 1023);
    const wchar_t *mark = wcsstr(argv[4], L"CMD_PRIVATE_MARKER_");
    if (!mark) return 2;
    char id[64] = {};
    for (int i = 0; i < 63 && mark[19 + i]; i++) id[i] = (char)mark[19 + i];
    // loaded before the crash, as plat_crash_hook does
    g_dbghelp = LoadLibraryW(L"dbghelp.dll");
    g_write = g_dbghelp ? reinterpret_cast<MdpWriteDumpFn>(GetProcAddress(g_dbghelp, "MiniDumpWriteDump")) : nullptr;
    if (!g_write) return 5;
    mdp_init();
    HANDLE ready = nullptr;
    bool hang = !wcscmp(g_mode, L"hang");
    if (hang && !(ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, argv[3]))) return 6;
    SetUnhandledExceptionFilter(crash_filter);
    marker_frame(id, hang, ready);
    return 0;
}
