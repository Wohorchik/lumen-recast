// Private minidumps for crash and hang reports (Windows x64). One implementation for both writers of a report dump:
// the game's own crash.dmp (runtime/platform/win32.c crash_self_dump) and the launcher's dump of a hung or
// stack-overflowed game (launcher-lumen/report.cpp dump_process). C, callable from C++.
//
// A report dump is written with
//   MiniDumpWithThreadInfo | MiniDumpFilterMemory | MiniDumpFilterModulePaths | MiniDumpWithoutOptionalData |
//   MiniDumpIgnoreInaccessibleMemory | MiniDumpFilterTriage  (0x121488)
// Measured on windows-2025 (launcher-lumen/tests/test_minidump_privacy.cpp): MiniDumpFilterMemory alone leaves a
// string on the crashing thread's stack in the dump; MiniDumpFilterTriage removes it. MiniDumpFilterModulePaths turns
// the module's full path into its file name.
// and a RemoveMemoryCallback that takes out the PEB, the RTL_USER_PROCESS_PARAMETERS block, the strings it points to
// (current directory, DLL path, image path, command line, window title, desktop, shell info, runtime data) and the
// environment block. The ranges are read before MiniDumpWriteDump runs: the callback only hands them out.
//
// Fail closed: when the ranges cannot be read, dbghelp is too old for RemoveMemoryCallback or every private attempt
// fails, no dump is written (the file is truncated to zero bytes; the caller deletes it). There is never a fallback
// to an unfiltered type. The development dump (TOTK_CRASH_SELF_DUMP without reports, 0x1001) does not use this file.
//
// Nothing here makes a dump free of personal data: a copy of a path that the game left in a register-referenced
// heap block is not in a filtered dump, but nothing proves every copy is gone. installer/report_collect.py still
// scans every dump and drops one that holds the user name.
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

// MINIDUMP_TYPE of a report dump (see above); MDP_REPORT_TYPE_NO_THREADINFO is the last private attempt.
#define MDP_REPORT_TYPE 0x121488u
#define MDP_REPORT_TYPE_NO_THREADINFO (MDP_REPORT_TYPE & ~0x1000u)

#define MDP_MAX_RANGES 16

typedef struct MdpRange {
    unsigned long long base;
    unsigned long size;
} MdpRange;

// Filled by mdp_prepare; read by the dbghelp callback. No pointers into the target process are kept.
typedef struct MdpContext {
    MdpRange ranges[MDP_MAX_RANGES];
    unsigned count;
    unsigned next;     // the callback's cursor; mdp_write_report_dump resets it before every attempt
    int ready;         // 1 after a successful mdp_prepare
    int have_env;      // 1 when the environment block was found and is among the ranges
    const char *error; // why mdp_prepare or mdp_write_report_dump failed (static text), for the log
} MdpContext;

// Resolves NtQueryInformationProcess (ntdll) once. Call it early (plat_crash_hook, launcher start); mdp_prepare
// calls it too. Returns 0 when the function is missing.
int mdp_init(void);

// Reads the PEB, process parameters and environment of process (needs PROCESS_QUERY_INFORMATION or
// PROCESS_QUERY_LIMITED_INFORMATION and PROCESS_VM_READ; GetCurrentProcess() works) and fills ctx. No heap use, so
// the game's crash handler can call it. Returns 1 on success; on failure ctx->ready is 0 and ctx->error says why.
int mdp_prepare(HANDLE process, MdpContext *ctx);

// MiniDumpWriteDump as loaded from dbghelp.dll (the caller owns the module).
typedef BOOL(WINAPI *MdpWriteDumpFn)(HANDLE, DWORD, HANDLE, int, void *, void *, void *);

// Writes a private report dump of process into file (opened for read and write, at offset 0). ep may be null
// (a dump from outside); with ep, tid is the faulting thread and the exception record goes in. Tries
//   1. MDP_REPORT_TYPE with the exception record,  2. MDP_REPORT_TYPE without it,
//   3. MDP_REPORT_TYPE_NO_THREADINFO without it
// and every attempt uses the same callback and ranges. Prepares ctx first when it is not ready. Returns 1 when a
// dump was written; 0 leaves file empty. dbghelp_module: the loaded dbghelp.dll (checked for RemoveMemoryCallback
// support, DbgHelp 6.4+).
int mdp_write_report_dump(HMODULE dbghelp_module, MdpWriteDumpFn write, HANDLE process, DWORD pid, HANDLE file,
                          EXCEPTION_POINTERS *ep, DWORD tid, MdpContext *ctx);

#ifdef __cplusplus
}
#endif
