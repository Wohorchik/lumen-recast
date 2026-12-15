// Private report minidumps: see minidump_privacy_win.h. Windows x64 only.
#include "minidump_privacy_win.h"

#include <dbghelp.h>

#if !defined(_WIN64)
#error "minidump_privacy_win.c reads the x64 PEB layout"
#endif

// ---- ntdll ----------------------------------------------------------------------------------------------------------
// NtQueryInformationProcess and PROCESS_BASIC_INFORMATION may change (Microsoft says so): the function is looked up
// at run time, and only the two documented fields of the x64 structure are used.
typedef LONG(NTAPI *NtQipFn)(HANDLE, int, PVOID, ULONG, PULONG);
typedef struct {
    LONG ExitStatus;
    void *PebBaseAddress;
    ULONG_PTR AffinityMask;
    LONG BasePriority;
    ULONG_PTR UniqueProcessId;
    ULONG_PTR InheritedFromUniqueProcessId;
} MdpBasicInfo;

static NtQipFn nt_qip;

int mdp_init(void) {
    if (!nt_qip) {
        HMODULE nt = GetModuleHandleW(L"ntdll.dll");
        if (nt) nt_qip = (NtQipFn)(void *)GetProcAddress(nt, "NtQueryInformationProcess");
    }
    return nt_qip != NULL;
}

// ---- x64 layout -----------------------------------------------------------------------------------------------------
// PEB: ProcessParameters at 0x20 (public winternl.h: BYTE Reserved1[2], BYTE BeingDebugged, BYTE Reserved2[1],
// PVOID Reserved3[2], PPEB_LDR_DATA Ldr, PRTL_USER_PROCESS_PARAMETERS ProcessParameters).
// RTL_USER_PROCESS_PARAMETERS: public winternl.h places ImagePathName at 0x60 and CommandLine at 0x70 (BYTE
// Reserved1[16], PVOID Reserved2[10]). The rest is the layout every x64 Windows since XP x64 has used (MaximumLength 0x0,
// Length 0x4, Flags 0x8, CurrentDirectory.DosPath 0x38, DllPath 0x50, Environment 0x80, WindowTitle 0xB0,
// DesktopInfo 0xC0, ShellInfo 0xD0, RuntimeData 0xE0, EnvironmentSize 0x3F0 from Vista on). It is not a public ABI, so
// every value read here is checked (lengths, a normalised block, readable committed memory, a plausible environment)
// and a mismatch fails the dump instead of guessing.
#define PEB_PROCESS_PARAMETERS 0x20
#define PP_MAXIMUM_LENGTH 0x00
#define PP_LENGTH 0x04
#define PP_FLAGS 0x08
#define PP_ENVIRONMENT 0x80
#define PP_ENVIRONMENT_SIZE 0x3F0
#define PP_NORMALIZED 0x1          // RTL_USER_PROC_PARAMS_NORMALIZED: string buffers are addresses, not offsets
#define PP_MIN_LENGTH 0xF0         // the block holds at least everything up to RuntimeData
#define PP_MAX_LENGTH (1u << 20)
#define ENV_MAX (16u << 20)
#define PEB_SIZE_MAX 0x1000

static const unsigned pp_strings[] = {0x38, 0x50, 0x60, 0x70, 0xB0, 0xC0, 0xD0, 0xE0};

static int read_mem(HANDLE p, unsigned long long addr, void *out, SIZE_T n) {
    SIZE_T got = 0;
    return addr && ReadProcessMemory(p, (LPCVOID)(ULONG_PTR)addr, out, n, &got) && got == n;
}

// Bytes from addr to the end of its committed, readable region (0 when it is not such memory).
static unsigned long long readable_from(HANDLE p, unsigned long long addr) {
    MEMORY_BASIC_INFORMATION mbi;
    if (!addr || !VirtualQueryEx(p, (LPCVOID)(ULONG_PTR)addr, &mbi, sizeof mbi)) return 0;
    if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) || !mbi.Protect) return 0;
    unsigned long long end = (unsigned long long)(ULONG_PTR)mbi.BaseAddress + mbi.RegionSize;
    return end > addr ? end - addr : 0;
}

// Adds [base, base+size) clipped to its readable region. Returns 0 when the range is not readable memory or there is
// no room (both fail the dump: a range we know of and cannot exclude must not be guessed away).
static int add_range(HANDLE p, MdpContext *c, unsigned long long base, unsigned long long size) {
    if (!base || !size || base + size < base) return 0;
    unsigned long long room = readable_from(p, base);
    if (!room) return 0;
    if (size > room) size = room;
    while (size) {
        unsigned long part = size > 0x40000000ull ? 0x40000000ul : (unsigned long)size;
        if (c->count >= MDP_MAX_RANGES) return 0;
        c->ranges[c->count].base = base;
        c->ranges[c->count].size = part;
        c->count++;
        base += part;
        size -= part;
    }
    return 1;
}

// Sorts by base and joins overlapping or touching ranges.
static void merge_ranges(MdpContext *c) {
    for (unsigned i = 1; i < c->count; i++) {
        MdpRange r = c->ranges[i];
        unsigned j = i;
        while (j && c->ranges[j - 1].base > r.base) { c->ranges[j] = c->ranges[j - 1]; j--; }
        c->ranges[j] = r;
    }
    unsigned out = 0;
    for (unsigned i = 0; i < c->count; i++) {
        MdpRange r = c->ranges[i];
        if (out) {
            MdpRange *last = &c->ranges[out - 1];
            unsigned long long end = last->base + last->size, rend = r.base + r.size;
            if (r.base <= end && (rend <= end || rend - last->base <= 0x40000000ull)) {
                if (rend > end) last->size = (unsigned long)(rend - last->base);
                continue;
            }
        }
        c->ranges[out++] = r;
    }
    c->count = out;
}

// The environment block: UTF-16 "NAME=value\0...\0\0". Its size comes from EnvironmentSize when the block has the
// field, and is confirmed by finding the terminator; the first string must hold a '='.
static int env_range(HANDLE p, MdpContext *c, unsigned long long env, unsigned long long declared) {
    unsigned long long room = readable_from(p, env);
    if (!room) return 0;
    if (room > ENV_MAX) room = ENV_MAX;
    WCHAR buf[1024];
    unsigned long long off = 0, end = 0;
    WCHAR prev = 1;
    int seen_eq = 0, first_done = 0;
    while (off < room && !end) {
        SIZE_T n = sizeof buf;
        if (room - off < n) n = (SIZE_T)(room - off) & ~(SIZE_T)1;
        if (!n || !read_mem(p, env + off, buf, n)) return 0;
        for (SIZE_T i = 0; i < n / 2; i++) {
            WCHAR ch = buf[i];
            if (!first_done) {
                if (ch == L'=' && (off || i)) seen_eq = 1;   // "=C:=C:\x" starts with '=' and has another later
                if (!ch) first_done = 1;
            }
            if (!ch && !prev) { end = off + (i + 1) * 2; break; }
            prev = ch;
        }
        off += n;
    }
    if (!end || !seen_eq) return 0;
    if (declared && declared >= end && declared <= room) end = declared;   // the allocation, past the terminator
    c->have_env = 1;
    return add_range(p, c, env, end);
}

int mdp_prepare(HANDLE process, MdpContext *c) {
    c->count = c->next = 0;
    c->ready = c->have_env = 0;
    c->error = NULL;
    if (!process) { c->error = "no process handle"; return 0; }
    if (!mdp_init()) { c->error = "NtQueryInformationProcess missing"; return 0; }
    MdpBasicInfo bi;
    ULONG got = 0;
    if (nt_qip(process, 0 /* ProcessBasicInformation */, &bi, sizeof bi, &got) < 0 || !bi.PebBaseAddress) {
        c->error = "no PEB address";
        return 0;
    }
    unsigned long long peb = (unsigned long long)(ULONG_PTR)bi.PebBaseAddress, pp = 0;
    if (!read_mem(process, peb + PEB_PROCESS_PARAMETERS, &pp, sizeof pp) || !pp) { c->error = "PEB unreadable"; return 0; }
    // the PEB up to the end of its page
    if (!add_range(process, c, peb, PEB_SIZE_MAX - (peb & (PEB_SIZE_MAX - 1)))) { c->error = "PEB range"; return 0; }

    ULONG hdr[3];   // MaximumLength, Length, Flags
    if (!read_mem(process, pp, hdr, sizeof hdr)) { c->error = "process parameters unreadable"; return 0; }
    ULONG maxlen = hdr[PP_MAXIMUM_LENGTH / 4], len = hdr[PP_LENGTH / 4], flags = hdr[PP_FLAGS / 4];
    if (len < PP_MIN_LENGTH || len > PP_MAX_LENGTH || maxlen < len || maxlen > PP_MAX_LENGTH) {
        c->error = "process parameters: unexpected length";
        return 0;
    }
    if (!add_range(process, c, pp, maxlen)) { c->error = "process parameters range"; return 0; }
    unsigned long long rel = (flags & PP_NORMALIZED) ? 0 : pp;

    for (unsigned i = 0; i < sizeof pp_strings / sizeof pp_strings[0]; i++) {
        struct { USHORT Length, MaximumLength; ULONG pad; unsigned long long Buffer; } us;
        if (!read_mem(process, pp + pp_strings[i], &us, sizeof us)) { c->error = "process parameter string"; return 0; }
        if (!us.Buffer || (!us.Length && !us.MaximumLength)) continue;
        if (us.Length > us.MaximumLength && us.MaximumLength) { c->error = "process parameter string: bad length"; return 0; }
        unsigned long long at = us.Buffer + rel;
        unsigned long long size = us.MaximumLength > us.Length ? us.MaximumLength : (unsigned long long)us.Length + 2;
        if (at >= pp && at + size <= pp + maxlen) continue;   // inside the block, already excluded
        if (!add_range(process, c, at, size)) { c->error = "process parameter string range"; return 0; }
    }

    unsigned long long env = 0, env_size = 0;
    if (!read_mem(process, pp + PP_ENVIRONMENT, &env, sizeof env)) { c->error = "environment pointer"; return 0; }
    if (len >= PP_ENVIRONMENT_SIZE + 8 && !read_mem(process, pp + PP_ENVIRONMENT_SIZE, &env_size, sizeof env_size)) {
        c->error = "environment size";
        return 0;
    }
    if (env && !env_range(process, c, env + rel, env_size)) { c->error = "environment block not recognised"; return 0; }
    merge_ranges(c);
    c->ready = 1;
    return 1;
}

// ---- dbghelp --------------------------------------------------------------------------------------------------------
// The callback only hands out ranges prepared before MiniDumpWriteDump; it allocates nothing and touches no file.
static BOOL CALLBACK mdp_callback(PVOID param, PMINIDUMP_CALLBACK_INPUT in, PMINIDUMP_CALLBACK_OUTPUT out) {
    MdpContext *c = (MdpContext *)param;
    if (!c || !in || !out) return FALSE;
    switch (in->CallbackType) {
    case RemoveMemoryCallback:
        if (c->next >= c->count) {
            out->MemoryBase = 0;
            out->MemorySize = 0;
            return FALSE;   // no more ranges: dbghelp stops asking
        }
        out->MemoryBase = c->ranges[c->next].base;
        out->MemorySize = c->ranges[c->next].size;
        c->next++;
        return TRUE;
    case IncludeThreadCallback:
    case IncludeModuleCallback:
    case ThreadCallback:
    case ThreadExCallback:
    case ModuleCallback:
        return TRUE;   // keep dbghelp's own choice (and the module path filter of the dump type)
    case ReadMemoryFailureCallback:
        out->Status = S_OK;   // skip unreadable memory, as MiniDumpIgnoreInaccessibleMemory does
        return TRUE;
    case CancelCallback:
        out->Cancel = FALSE;
        out->CheckCancel = FALSE;
        return TRUE;
    default:
        return FALSE;   // MemoryCallback and anything newer: add nothing
    }
}

// The file version of the loaded dbghelp.dll from its version resource (no heap: the resource is mapped).
// RemoveMemoryCallback needs DbgHelp 6.4 or later.
static int dbghelp_new_enough(HMODULE m) {
    HRSRC r = m ? FindResourceW(m, MAKEINTRESOURCEW(1), MAKEINTRESOURCEW(16) /* RT_VERSION */) : NULL;
    HGLOBAL g = r ? LoadResource(m, r) : NULL;
    const BYTE *d = g ? (const BYTE *)LockResource(g) : NULL;
    DWORD n = r ? SizeofResource(m, r) : 0;
    if (!d) return 0;
    for (DWORD i = 0; i + sizeof(VS_FIXEDFILEINFO) <= n; i += 4) {
        const VS_FIXEDFILEINFO *fi = (const VS_FIXEDFILEINFO *)(d + i);
        if (fi->dwSignature == 0xFEEF04BD) {
            DWORD major = HIWORD(fi->dwFileVersionMS), minor = LOWORD(fi->dwFileVersionMS);
            return major > 6 || (major == 6 && minor >= 4);
        }
    }
    return 0;
}

static void truncate_file(HANDLE f) {
    SetFilePointer(f, 0, NULL, FILE_BEGIN);
    SetEndOfFile(f);
}

int mdp_write_report_dump(HMODULE dbghelp_module, MdpWriteDumpFn write, HANDLE process, DWORD pid, HANDLE file,
                          EXCEPTION_POINTERS *ep, DWORD tid, MdpContext *c) {
    if (!write || !file || file == INVALID_HANDLE_VALUE) { c->error = "no MiniDumpWriteDump"; return 0; }
    if (!dbghelp_new_enough(dbghelp_module)) { c->error = "dbghelp.dll older than 6.4"; return 0; }
    if (!c->ready && !mdp_prepare(process, c)) return 0;
#pragma pack(push, 4)   // MINIDUMP_EXCEPTION_INFORMATION is packed to 4 bytes (dbghelp.h)
    struct { DWORD tid; EXCEPTION_POINTERS *ep; BOOL client; } ei = {tid, ep, FALSE};
#pragma pack(pop)
    MINIDUMP_CALLBACK_INFORMATION cb;
    cb.CallbackRoutine = mdp_callback;
    cb.CallbackParam = c;
    static const unsigned types[3] = {MDP_REPORT_TYPE, MDP_REPORT_TYPE, MDP_REPORT_TYPE_NO_THREADINFO};
    for (int i = 0; i < 3; i++) {
        if (i == 0 && !ep) continue;
        truncate_file(file);
        c->next = 0;
        if (write(process, pid, file, (int)types[i], i == 0 ? (void *)&ei : NULL, NULL, &cb)) return 1;
    }
    truncate_file(file);
    c->error = "MiniDumpWriteDump failed";
    return 0;
}
