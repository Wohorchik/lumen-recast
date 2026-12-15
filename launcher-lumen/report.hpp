// Crash and hang reports, launcher side: one session folder per start (reports\sessions\<id>), reading the state the
// runtime writes to status.json, an external minidump of a hung game, the question after a bad exit, the launcher's own
// log, and the single-instance lock. Packing the ZIP is installer\report_collect.py's job; this file never builds an
// archive and never sends anything. Pure helpers here are unit-tested by tests/test_report.cpp.
#pragma once

#include <string>

namespace report {

// What the runtime wrote to status.json (runtime/report.c). Missing fields stay empty or zero.
struct Status {
    bool ok = false;          // the file was read and has a "state"
    std::string state;        // running, exited, crash, fatal, hang, device_lost
    std::string category;     // ACCESS_VIOLATION, OUT_OF_MEMORY, ...
    long long pid = 0;
    long long hang_ms = 0;    // how long the game has stalled, when state is hang
};

// Reads the few fields the launcher needs. Works on the runtime's fixed layout, not on general JSON.
Status parse_status(const std::string &json);

// The runtime writes this many milliseconds of stall before the launcher takes a dump from outside.
constexpr long long kHangDumpMs = 20000;

// True when the launcher should offer a report after the game ended with this status.
// A game that ended with state "running" did not write its own end (killed, power off, Job closed).
bool offer_after_exit(const Status &s);

// True when the launcher should write hang.dmp now: state hang for kHangDumpMs and the player agreed to dumps.
bool take_hang_dump(const Status &s, bool dump_consent);

// A stack overflow leaves the game no room for a dump: the runtime waits 5 s in state crash, and the launcher takes
// crash.dmp from outside then (only with the player's consent).
bool take_stack_dump(const Status &s, bool dump_consent);

// reports\dump-consent.txt holds "1" when the player chose the extended level (with dumps). Missing means no dumps.
bool dump_consent(const std::wstring &root);

// Creates reports\sessions\<stamp>-<pid> under root and returns its path ("" on failure). Stamp is local time.
std::wstring new_session_dir(const std::wstring &root, unsigned long pid);

// Writes a private report minidump (runtime/platform/minidump_privacy_win.h) of another process of this launcher's
// job into path. Refuses a process that is not in job (job may be null when the game was not put into one). The
// process handle needs PROCESS_QUERY_INFORMATION and PROCESS_VM_READ. Loads dbghelp.dll at call time, so a missing DLL
// only skips the dump and the game is unaffected. Fails closed: when the private dump cannot be written there is no
// file (never an unfiltered fallback); error, when given, says why.
bool dump_process(void *process_handle, void *job, const std::wstring &path, std::string *error = nullptr);

// logs\launcher.log, rotated at 1 MiB into launcher.1.log and launcher.2.log (three files at most).
void log_line(const std::wstring &root, const std::string &line);

// The single-instance lock: a named mutex. Returns null when another launcher holds it.
void *single_instance_lock();

}  // namespace report
