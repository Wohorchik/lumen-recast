// Crash and hang reports, launcher side. See report.hpp.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dbghelp.h>

#include "../runtime/platform/minidump_privacy_win.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "report.hpp"

namespace report {

namespace {

// The value after "key": in a flat JSON object written by runtime/report.c: a string, a number or a literal.
bool field(const std::string &json, const char *key, std::string *out) {
    std::string pat = std::string("\"") + key + "\"";
    size_t at = json.find(pat);
    if (at == std::string::npos) return false;
    size_t i = at + pat.size();
    while (i < json.size() && (json[i] == ' ' || json[i] == ':' || json[i] == '\t')) i++;
    if (i >= json.size()) return false;
    if (json[i] == '"') {
        std::string v;
        for (i++; i < json.size() && json[i] != '"'; i++) {
            if (json[i] == '\\' && i + 1 < json.size()) i++;
            v += json[i];
        }
        *out = v;
        return true;
    }
    size_t end = i;
    while (end < json.size() && json[end] != ',' && json[end] != '}' && json[end] != '\n') end++;
    *out = json.substr(i, end - i);
    while (!out->empty() && (out->back() == ' ' || out->back() == '\r')) out->pop_back();
    return true;
}

std::wstring join(const std::wstring &dir, const wchar_t *rel) { return dir + L"\\" + rel; }

bool make_dirs(const std::wstring &path) {
    // Creates each level of path; existing levels are fine.
    for (size_t i = 3; i <= path.size(); i++) {
        if (i == path.size() || path[i] == L'\\') {
            CreateDirectoryW(path.substr(0, i).c_str(), nullptr);
        }
    }
    DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
}

}  // namespace

Status parse_status(const std::string &json) {
    Status s;
    std::string v;
    if (field(json, "state", &v) && !v.empty()) {
        s.ok = true;
        s.state = v;
    }
    if (field(json, "category", &v)) s.category = v;
    if (field(json, "module", &v)) s.module = v;
    if (field(json, "pid", &v)) s.pid = std::atoll(v.c_str());
    if (field(json, "hang_ms", &v)) s.hang_ms = std::atoll(v.c_str());
    return s;
}

bool take_hang_dump(const Status &s, bool consent) {
    return consent && s.ok && s.state == "hang" && s.hang_ms >= kHangDumpMs;
}

bool take_stack_dump(const Status &s, bool consent) {
    return consent && s.ok && s.state == "crash" && s.category == "STACK_OVERFLOW";
}

bool dump_consent(const std::wstring &root) {
    HANDLE f = CreateFileW(join(root, L"reports\\dump-consent.txt").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    char c = 0;
    DWORD got = 0;
    ReadFile(f, &c, 1, &got, nullptr);
    CloseHandle(f);
    return got == 1 && c == '1';
}

std::wstring new_session_dir(const std::wstring &root, unsigned long pid) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t name[96];
    swprintf(name, 96, L"%04u%02u%02u-%02u%02u%02u-%lu", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, pid);
    std::wstring dir = join(root, L"reports\\sessions\\") + name;
    if (!make_dirs(dir)) return L"";
    return dir;
}

bool dump_process(void *process_handle, void *job, const std::wstring &path, std::string *error) {
    auto fail = [error](const char *why) {
        if (error) *error = why;
        return false;
    };
    HANDLE proc = static_cast<HANDLE>(process_handle);
    HANDLE jb = static_cast<HANDLE>(job);
    if (!proc) return fail("no process handle");
    if (jb) {
        BOOL in = FALSE;
        if (!IsProcessInJob(proc, jb, &in) || !in) return fail("process is not in the launcher's job");   // only our own game
    }
    // The ranges to remove (PEB, process parameters, environment) are read before the file is created: a process we
    // cannot read gets no dump at all (fail closed, minidump_privacy_win.h).
    MdpContext ctx = {};
    if (!mdp_prepare(proc, &ctx)) return fail(ctx.error ? ctx.error : "private dump not possible");
    HMODULE dbg = LoadLibraryW(L"dbghelp.dll");
    if (!dbg) return fail("dbghelp.dll not loaded");
    auto write_dump = reinterpret_cast<MdpWriteDumpFn>(GetProcAddress(dbg, "MiniDumpWriteDump"));
    bool ok = false;
    const char *why = "MiniDumpWriteDump missing";
    if (write_dump) {
        const std::wstring tmp = path + L".tmp";   // a failed dump keeps the one of an earlier stall
        HANDLE file = CreateFileW(tmp.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            DWORD pid = GetProcessId(proc);
            // The private report dump: thread stacks filtered (MiniDumpFilterTriage), module paths filtered, no
            // data segments, no full memory, PEB, process parameters and environment removed.
            ok = mdp_write_report_dump(dbg, write_dump, proc, pid, file, nullptr, 0, &ctx) != 0;
            if (!ok) why = ctx.error ? ctx.error : "MiniDumpWriteDump failed";
            CloseHandle(file);
            if (ok && !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) ok = false, why = "dump file not replaced";
            if (!ok) DeleteFileW(tmp.c_str());
        } else {
            why = "dump file not created";
        }
    }
    FreeLibrary(dbg);
    return ok ? true : fail(why);
}

void log_line(const std::wstring &root, const std::string &line) {
    std::wstring dir = join(root, L"logs");
    make_dirs(dir);
    std::wstring base = dir + L"\\launcher.log";
    WIN32_FILE_ATTRIBUTE_DATA info = {};
    if (GetFileAttributesExW(base.c_str(), GetFileExInfoStandard, &info) &&
        (static_cast<unsigned long long>(info.nFileSizeHigh) << 32 | info.nFileSizeLow) >= 1024ull * 1024) {
        DeleteFileW((dir + L"\\launcher.2.log").c_str());
        MoveFileExW((dir + L"\\launcher.1.log").c_str(), (dir + L"\\launcher.2.log").c_str(), MOVEFILE_REPLACE_EXISTING);
        MoveFileExW(base.c_str(), (dir + L"\\launcher.1.log").c_str(), MOVEFILE_REPLACE_EXISTING);
    }
    HANDLE f = CreateFileW(base.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    SetFilePointer(f, 0, nullptr, FILE_END);
    std::string text = line + "\r\n";
    DWORD wrote = 0;
    WriteFile(f, text.data(), (DWORD)text.size(), &wrote, nullptr);
    CloseHandle(f);
}

void *single_instance_lock() {
    HANDLE m = CreateMutexW(nullptr, FALSE, L"Local\\LumenRecastLauncher");
    if (!m) return nullptr;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(m);
        return nullptr;
    }
    return m;
}

}  // namespace report
