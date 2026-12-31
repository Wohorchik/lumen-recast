// Real crash and hang dumps through the private report writer (runtime/platform/minidump_privacy_win.c), checked with
// dbghelp's MiniDumpReadDumpStream and a byte scan for markers. Windows only; CI runs it in the launcher job:
//   test_minidump_privacy.exe <minidump_crash_child.exe> <work dir>
// The work dir keeps the dumps (private-crash.dmp, full-control.dmp, legacy-crash.dmp, private-hang.dmp) so CI can
// open them in cdb.
//
// 1. private:  a real access violation in the child; its filter writes crash.dmp the way the game does. The dump
//              must parse, hold ThreadList, ModuleList and an Exception stream with 0xC0000005, and none of the
//              markers (environment, command line, executable folder, stack) in ASCII or UTF-16LE, either case.
// 2. full:     positive control, MiniDumpWithFullMemory with no filter: the environment, command line and folder
//              markers must be found (the scan works, the markers are really in the process). Never in a report.
// 3. legacy:   the report type before this change (0x21000, no callback), reported for comparison only.
// 4. hang:     the child waits inside a job; report::dump_process writes the launcher's dump from outside. Same checks
//              as 1 without the exception stream.
// 5. fail closed: no usable dbghelp, a handle without PROCESS_VM_READ, or every MiniDumpWriteDump attempt failing
//              leaves no dump, and every attempt had the private type and the callback.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dbghelp.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "../report.hpp"
#include "../../runtime/platform/minidump_privacy_win.h"

static int fails;
#define CHECK(c, what)                                                                                                 \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            printf("FAIL: %s\n", what);                                                                                \
            fails++;                                                                                                   \
        } else printf("ok:   %s\n", what);                                                                             \
    } while (0)

static std::string narrow(const std::wstring &w) {
    std::string s;
    for (wchar_t c : w) s += (c < 128 ? (char)c : '?');
    return s;
}

static std::vector<unsigned char> read_file(const std::wstring &p) {
    std::vector<unsigned char> out;
    HANDLE f = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return out;
    LARGE_INTEGER sz;
    if (GetFileSizeEx(f, &sz) && sz.QuadPart > 0) {
        out.resize((size_t)sz.QuadPart);
        DWORD got = 0;
        if (!ReadFile(f, out.data(), (DWORD)out.size(), &got, nullptr) || got != out.size()) out.clear();
    }
    CloseHandle(f);
    return out;
}

static bool exists(const std::wstring &p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

static bool has_bytes(const std::vector<unsigned char> &d, const std::string &needle) {
    if (needle.empty() || d.size() < needle.size()) return false;
    for (size_t i = 0; i + needle.size() <= d.size(); i++)
        if (!memcmp(d.data() + i, needle.data(), needle.size())) return true;
    return false;
}

static std::string utf16(const std::string &s) {
    std::string out;
    for (char c : s) { out += c; out += '\0'; }
    return out;
}

static std::string lower(std::string s) {
    for (char &c : s) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return s;
}

// The marker in ASCII/ANSI and UTF-16LE, as written and in lower case.
static bool has_marker(const std::vector<unsigned char> &d, const std::string &m) {
    for (const std::string &v : {m, lower(m)})
        if (has_bytes(d, v) || has_bytes(d, utf16(v))) return true;
    return false;
}

using ReadStreamFn = BOOL(WINAPI *)(PVOID, ULONG, PMINIDUMP_DIRECTORY *, PVOID *, ULONG *);
static ReadStreamFn read_stream;

struct DumpInfo {
    bool header_ok = false, bounds_ok = false, threads = false, modules = false, exception = false;
    DWORD exception_code = 0;
    std::vector<std::wstring> module_names;
};

// Checks the header and that every stream and module name lies inside the file, then reads the streams through
// dbghelp's own parser.
static DumpInfo inspect(std::vector<unsigned char> &d) {
    DumpInfo r;
    if (d.size() < sizeof(MINIDUMP_HEADER)) return r;
    auto *h = reinterpret_cast<MINIDUMP_HEADER *>(d.data());
    r.header_ok = h->Signature == 0x504d444du /* "MDMP" */ && (h->Version & 0xffff) == MINIDUMP_VERSION;
    r.bounds_ok = (unsigned long long)h->StreamDirectoryRva + (unsigned long long)h->NumberOfStreams * sizeof(MINIDUMP_DIRECTORY) <= d.size();
    if (!r.header_ok || !r.bounds_ok) return r;
    auto *dir = reinterpret_cast<MINIDUMP_DIRECTORY *>(d.data() + h->StreamDirectoryRva);
    for (ULONG i = 0; i < h->NumberOfStreams; i++)
        if ((unsigned long long)dir[i].Location.Rva + dir[i].Location.DataSize > d.size()) r.bounds_ok = false;
    PMINIDUMP_DIRECTORY de;
    PVOID p;
    ULONG size;
    if (read_stream(d.data(), ThreadListStream, &de, &p, &size) && size >= sizeof(ULONG)) {
        auto *tl = static_cast<MINIDUMP_THREAD_LIST *>(p);
        r.threads = tl->NumberOfThreads > 0 && sizeof(ULONG) + tl->NumberOfThreads * sizeof(MINIDUMP_THREAD) <= size;
        for (ULONG i = 0; r.threads && i < tl->NumberOfThreads; i++) {
            const MINIDUMP_THREAD &t = tl->Threads[i];
            if ((unsigned long long)t.Stack.Memory.Rva + t.Stack.Memory.DataSize > d.size() ||
                (unsigned long long)t.ThreadContext.Rva + t.ThreadContext.DataSize > d.size())
                r.bounds_ok = false;
        }
    }
    if (read_stream(d.data(), ModuleListStream, &de, &p, &size) && size >= sizeof(ULONG)) {
        auto *ml = static_cast<MINIDUMP_MODULE_LIST *>(p);
        r.modules = ml->NumberOfModules > 0 && sizeof(ULONG) + ml->NumberOfModules * sizeof(MINIDUMP_MODULE) <= size;
        for (ULONG i = 0; r.modules && i < ml->NumberOfModules; i++) {
            RVA at = ml->Modules[i].ModuleNameRva;
            if ((unsigned long long)at + sizeof(ULONG) > d.size()) { r.bounds_ok = false; continue; }
            auto *s = reinterpret_cast<MINIDUMP_STRING *>(d.data() + at);
            if ((unsigned long long)at + sizeof(ULONG) + s->Length > d.size()) { r.bounds_ok = false; continue; }
            r.module_names.emplace_back(s->Buffer, s->Length / sizeof(WCHAR));
        }
    }
    if (read_stream(d.data(), ExceptionStream, &de, &p, &size) && size >= sizeof(MINIDUMP_EXCEPTION_STREAM)) {
        auto *ex = static_cast<MINIDUMP_EXCEPTION_STREAM *>(p);
        r.exception = true;
        r.exception_code = ex->ExceptionRecord.ExceptionCode;
    }
    return r;
}

struct Markers {
    std::string env, cmd, path, stack;
};

// Where a marker sits: the file offset, and the thread stack or memory list range that holds it (with its address).
static void locate(const std::vector<unsigned char> &d, const std::string &m) {
    for (const std::string &needle : {m, utf16(m)}) {
        for (size_t i = 0; i + needle.size() <= d.size(); i++) {
            if (memcmp(d.data() + i, needle.data(), needle.size())) continue;
            const char *where = "outside memory";
            unsigned long long va = 0, lo = 0, hi = 0;
            PMINIDUMP_DIRECTORY de;
            PVOID p;
            ULONG size;
            auto *base = const_cast<unsigned char *>(d.data());
            if (read_stream(base, ThreadListStream, &de, &p, &size)) {
                auto *tl = static_cast<MINIDUMP_THREAD_LIST *>(p);
                for (ULONG t = 0; t < tl->NumberOfThreads; t++) {
                    const auto &st = tl->Threads[t].Stack;
                    if (i >= st.Memory.Rva && i < (size_t)st.Memory.Rva + st.Memory.DataSize) {
                        where = "thread stack";
                        lo = st.StartOfMemoryRange;
                        hi = lo + st.Memory.DataSize;
                        va = lo + (i - st.Memory.Rva);
                    }
                }
            }
            if (read_stream(base, MemoryListStream, &de, &p, &size)) {
                auto *ml = static_cast<MINIDUMP_MEMORY_LIST *>(p);
                for (ULONG r = 0; r < ml->NumberOfMemoryRanges; r++) {
                    const auto &md = ml->MemoryRanges[r];
                    if (i >= md.Memory.Rva && i < (size_t)md.Memory.Rva + md.Memory.DataSize && !va) {
                        where = "memory list";
                        lo = md.StartOfMemoryRange;
                        hi = lo + md.Memory.DataSize;
                        va = lo + (i - md.Memory.Rva);
                    }
                }
            }
            printf("        %s at file 0x%zx: %s, va %016llx in [%016llx, %016llx)\n",
                   needle.size() == m.size() ? "ascii" : "utf16", i, where, va, lo, hi);
        }
    }
}

static void report_markers(const char *label, const std::vector<unsigned char> &d, const Markers &m, bool expect_none) {
    struct { const char *what; const std::string *m; } all[] = {
        {"environment", &m.env}, {"command line", &m.cmd}, {"executable folder", &m.path}, {"stack", &m.stack}};
    for (auto &a : all) {
        bool found = has_marker(d, *a.m);
        printf("      %-14s %-18s %s\n", label, a.what, found ? "FOUND" : "absent");
        if (found) locate(d, *a.m);
        if (expect_none) {
            std::string what = std::string(label) + ": no " + a.what + " marker";
            CHECK(!found, what.c_str());
        }
    }
}

static void print_modules(const DumpInfo &info, const char *label) {
    for (const auto &n : info.module_names)
        if (n.find(L"minidump_crash_child") != std::wstring::npos || n.find(L"MARKER") != std::wstring::npos)
            printf("      %s module name: \"%s\"\n", label, narrow(n).c_str());
}

static bool module_names_clean(const DumpInfo &info, const Markers &m) {
    std::string mk = lower(m.path);
    for (const auto &n : info.module_names)
        if (lower(narrow(n)).find(mk) != std::string::npos) return false;
    return true;
}

static std::wstring g_child;   // the copy inside the marker folder

static DWORD run_child(const wchar_t *mode, const std::wstring &dump, const std::wstring &event, const Markers &m,
                       HANDLE job = nullptr, PROCESS_INFORMATION *keep = nullptr) {
    std::wstring cmd = L"\"" + g_child + L"\" " + mode + L" \"" + dump + L"\" " + event + L" --private-marker=" +
                       std::wstring(m.cmd.begin(), m.cmd.end());
    STARTUPINFOW si = {sizeof si};
    PROCESS_INFORMATION pi = {};
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(0);
    DWORD flags = CREATE_SUSPENDED;
    if (!CreateProcessW(g_child.c_str(), buf.data(), nullptr, nullptr, FALSE, flags, nullptr, nullptr, &si, &pi)) {
        printf("      CreateProcess failed: %lu\n", GetLastError());
        return 0xffffffff;
    }
    if (job) AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
    if (keep) { *keep = pi; return 0; }
    DWORD code = 0xffffffff;
    if (WaitForSingleObject(pi.hProcess, 60000) == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &code);
    else TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return code;
}

// A MiniDumpWriteDump stand-in for the fail-closed checks: records what it was asked and fails.
static int stub_calls, stub_bad;
static BOOL WINAPI stub_write(HANDLE, DWORD, HANDLE, int type, void *, void *, void *cb) {
    stub_calls++;
    if ((type & 0x100488) != 0x100488 || (type & (0x1 | 0x2 | 0x4 | 0x10 | 0x20 | 0x40 | 0x100 | 0x200 | 0x800 | 0x4000 | 0x10000 | 0x40000)) || !cb ||
        !static_cast<MINIDUMP_CALLBACK_INFORMATION *>(cb)->CallbackRoutine)
        stub_bad++;
    return FALSE;
}

int wmain(int argc, wchar_t **argv) {
    if (argc < 3) {
        printf("usage: test_minidump_privacy <minidump_crash_child.exe> <work dir>\n");
        return 2;
    }
    HMODULE dbg = LoadLibraryW(L"dbghelp.dll");
    read_stream = dbg ? reinterpret_cast<ReadStreamFn>(GetProcAddress(dbg, "MiniDumpReadDumpStream")) : nullptr;
    auto real_write = dbg ? reinterpret_cast<MdpWriteDumpFn>(GetProcAddress(dbg, "MiniDumpWriteDump")) : nullptr;
    if (!read_stream || !real_write) {
        printf("FAIL: dbghelp.dll\n");
        return 1;
    }
    std::wstring work = argv[2];
    CreateDirectoryW(work.c_str(), nullptr);

    char id[32];
    snprintf(id, sizeof id, "%08lX%08lX", GetCurrentProcessId(), (unsigned long)(GetTickCount64() & 0xffffffff));
    Markers m{std::string("ENV_PRIVATE_MARKER_") + id, std::string("CMD_PRIVATE_MARKER_") + id,
              std::string("PATH_PRIVATE_MARKER_") + id, std::string("STACK_PRIVATE_MARKER_") + id};
    std::wstring folder = work + L"\\" + std::wstring(m.path.begin(), m.path.end());
    CreateDirectoryW(folder.c_str(), nullptr);
    g_child = folder + L"\\minidump_crash_child.exe";
    CHECK(CopyFileW(argv[1], g_child.c_str(), FALSE), "child copied into the marker folder");
    SetEnvironmentVariableW(L"LUMEN_TEST_ENV", std::wstring(m.env.begin(), m.env.end()).c_str());   // inherited

    printf("markers: %s %s %s %s\n", m.env.c_str(), m.cmd.c_str(), m.path.c_str(), m.stack.c_str());
    printf("report dump type 0x%x\n", MDP_REPORT_TYPE);

    // 1. the game's own crash dump
    std::wstring priv = work + L"\\private-crash.dmp";
    DeleteFileW(priv.c_str());
    DWORD code = run_child(L"private", priv, L"-", m);
    printf("      child exit 0x%08lX\n", code);
    CHECK(code == EXCEPTION_ACCESS_VIOLATION, "private: the child ended by the access violation");
    auto d = read_file(priv);
    DumpInfo info = inspect(d);
    printf("      private-crash.dmp %zu bytes\n", d.size());
    CHECK(info.header_ok, "private: MINIDUMP header");
    CHECK(info.bounds_ok, "private: every stream, stack, context and module name inside the file");
    CHECK(info.threads, "private: ThreadListStream");
    CHECK(info.modules, "private: ModuleListStream");
    CHECK(info.exception && info.exception_code == EXCEPTION_ACCESS_VIOLATION, "private: ExceptionStream 0xC0000005");
    print_modules(info, "private");
    CHECK(module_names_clean(info, m), "private: no module name holds the executable folder");
    report_markers("private", d, m, true);

    // 2. positive control
    std::wstring full = work + L"\\full-control.dmp";
    DeleteFileW(full.c_str());
    code = run_child(L"full", full, L"-", m);
    auto fd = read_file(full);
    DumpInfo finfo = inspect(fd);
    printf("      full-control.dmp %zu bytes, child exit 0x%08lX\n", fd.size(), code);
    CHECK(finfo.header_ok && finfo.exception, "control: full-memory dump written with the exception");
    print_modules(finfo, "control");
    report_markers("control", fd, m, false);
    CHECK(has_marker(fd, m.env), "control: environment marker found (scanner and setup work)");
    CHECK(has_marker(fd, m.cmd), "control: command line marker found");
    CHECK(has_marker(fd, m.path), "control: executable folder marker found");
    CHECK(has_marker(fd, m.stack), "control: stack marker found");

    // 3. the report type before this change, for comparison
    std::wstring legacy = work + L"\\legacy-crash.dmp";
    DeleteFileW(legacy.c_str());
    code = run_child(L"legacy", legacy, L"-", m);
    auto ld = read_file(legacy);
    DumpInfo linfo = inspect(ld);
    printf("      legacy-crash.dmp (0x21000, no callback) %zu bytes, child exit 0x%08lX\n", ld.size(), code);
    print_modules(linfo, "legacy");
    report_markers("legacy", ld, m, false);

    // 3b. which dump types filter the stack string (reported only)
    for (const wchar_t *t : {L"0x21000", L"0x21488", L"0x121488", L"0x100000"}) {
        std::wstring x = work + L"\\type-" + t + L".dmp";
        DeleteFileW(x.c_str());
        code = run_child(t, x, L"-", m);
        auto xd = read_file(x);
        printf("      type %s: %zu bytes, child exit 0x%08lX, stack marker %s\n", narrow(t).c_str(), xd.size(), code,
               xd.empty() ? "-" : has_marker(xd, m.stack) ? "FOUND" : "absent");
    }

    // 4. the launcher's dump of a hung game from outside
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim = {};
    lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &lim, sizeof lim);
    std::wstring ev = std::wstring(L"Local\\LumenMdpReady") + std::wstring(id, id + strlen(id));
    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, ev.c_str());
    PROCESS_INFORMATION pi = {};
    std::wstring hang = work + L"\\private-hang.dmp";
    DeleteFileW(hang.c_str());
    run_child(L"hang", hang, ev, m, job, &pi);
    bool up = pi.hProcess && WaitForSingleObject(ready, 30000) == WAIT_OBJECT_0;
    CHECK(up, "hang: child waiting with the marker on its stack");
    if (up) {
        HANDLE limited = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pi.dwProcessId);
        std::wstring nodump = work + L"\\no-vm-read.dmp";
        DeleteFileW(nodump.c_str());
        std::string why;
        bool ok = report::dump_process(limited, job, nodump, &why);
        printf("      without PROCESS_VM_READ: %s\n", why.c_str());
        CHECK(!ok && !exists(nodump), "fail closed: a handle without PROCESS_VM_READ gives no dump file");
        if (limited) CloseHandle(limited);

        HANDLE other = CreateJobObjectW(nullptr, nullptr);
        HANDLE proc = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pi.dwProcessId);
        CHECK(!report::dump_process(proc, other, hang) && !exists(hang), "hang: a process outside the job is refused");
        CloseHandle(other);
        why.clear();
        ok = report::dump_process(proc, job, hang, &why);
        if (!ok) printf("      dump_process: %s\n", why.c_str());
        CHECK(ok, "hang: report::dump_process wrote the dump");
        CHECK(report::dump_process(proc, job, hang, &why) && !exists(hang + L".tmp"), "hang: the next stall's dump replaces it");
        if (proc) CloseHandle(proc);
        auto hd = read_file(hang);
        DumpInfo hinfo = inspect(hd);
        printf("      private-hang.dmp %zu bytes\n", hd.size());
        CHECK(hinfo.header_ok && hinfo.bounds_ok, "hang: header and bounds");
        CHECK(hinfo.threads && hinfo.modules, "hang: ThreadListStream and ModuleListStream");
        print_modules(hinfo, "hang");
        CHECK(module_names_clean(hinfo, m), "hang: no module name holds the executable folder");
        report_markers("hang", hd, m, true);
    }
    if (pi.hProcess) {
        TerminateProcess(pi.hProcess, 0);
        WaitForSingleObject(pi.hProcess, 10000);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
    CloseHandle(ready);
    CloseHandle(job);

    // 5. fail closed inside the shared writer
    std::wstring fc = work + L"\\fail-closed.dmp";
    HANDLE f = CreateFileW(fc.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    MdpContext ctx = {};
    stub_calls = stub_bad = 0;
    int r = mdp_write_report_dump(nullptr, stub_write, GetCurrentProcess(), GetCurrentProcessId(), f, nullptr, 0, &ctx);
    CHECK(!r && stub_calls == 0, "fail closed: no dbghelp module (no version) means no MiniDumpWriteDump call");
    ctx = MdpContext{};
    EXCEPTION_RECORD er = {};
    CONTEXT cx = {};
    EXCEPTION_POINTERS ep = {&er, &cx};
    r = mdp_write_report_dump(dbg, stub_write, GetCurrentProcess(), GetCurrentProcessId(), f, &ep,
                              GetCurrentThreadId(), &ctx);
    printf("      stub attempts %d, without the private type or callback %d (%s)\n", stub_calls, stub_bad,
           ctx.error ? ctx.error : "");
    CHECK(!r && stub_calls == 3 && stub_bad == 0,
          "fail closed: three attempts, all private with the callback, then no dump");
    LARGE_INTEGER sz = {};
    GetFileSizeEx(f, &sz);
    CHECK(sz.QuadPart == 0, "fail closed: the file is left empty");
    CloseHandle(f);
    DeleteFileW(fc.c_str());

    // the ranges of this process: the environment must be among them
    ctx = MdpContext{};
    CHECK(mdp_prepare(GetCurrentProcess(), &ctx) && ctx.have_env, "prepare: own PEB, parameters and environment found");
    for (unsigned i = 0; i < ctx.count; i++)
        printf("      range %u: %016llx +%lx\n", i, ctx.ranges[i].base, ctx.ranges[i].size);

    printf(fails ? "%d failure(s)\n" : "all minidump privacy checks passed\n", fails);
    return fails ? 1 : 0;
}
