// Memory report (TOTK_MEMDIAG=1): every 15 s one line per category with the process's private commit and working set,
// and a size histogram of the live blocks of every process heap (malloc), so a growing or large owner shows up by size.
// Diagnostic only: HeapWalk locks a heap while it walks, so a walk costs tens of milliseconds. Off by default.
#include <stdio.h>
#include <stdlib.h>

#include "host.h"
#include "platform/platform.h"
#include "cfg.h"
#include "vk.h"

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>

static void memdiag_main(void *arg) {
    (void)arg;
    for (;;) {
        plat_sleep_ms(15000);
        PROCESS_MEMORY_COUNTERS_EX pm = {.cb = sizeof pm};
        GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&pm, sizeof pm);
        rt_log("memdiag: private %.0f MiB, working set %.0f MiB (peak %.0f)", pm.PrivateUsage / 1048576.0,
               pm.WorkingSetSize / 1048576.0, pm.PeakWorkingSetSize / 1048576.0);
        HANDLE heaps[64];
        DWORD nh = GetProcessHeaps(64, heaps);
        for (DWORD h = 0; h < nh && h < 64; h++) {
            uint64_t cnt[40] = {0}, bytes[40] = {0}, total = 0, n = 0, over = 0;
            PROCESS_HEAP_ENTRY e = {0};
            if (!HeapLock(heaps[h])) continue;
            while (HeapWalk(heaps[h], &e)) {
                if (!(e.wFlags & PROCESS_HEAP_ENTRY_BUSY)) continue;
                int b = 0;
                while (b < 39 && ((uint64_t)1 << b) < e.cbData) b++;
                cnt[b]++, bytes[b] += e.cbData, total += e.cbData, n++;
                over += e.cbOverhead;
            }
            HeapUnlock(heaps[h]);
            if (total < (1u << 20)) continue;
            rt_log("memdiag: heap %u: %llu blocks, %.1f MiB live, %.1f MiB overhead", (unsigned)h, (unsigned long long)n,
                   total / 1048576.0, over / 1048576.0);
            for (int b = 0; b < 40; b++)
                if (bytes[b] >= (1u << 20))
                    rt_log("memdiag:   blocks up to %llu B: %llu, %.1f MiB", (unsigned long long)1 << b,
                           (unsigned long long)cnt[b], bytes[b] / 1048576.0);
        }
    }
}

// One snapshot of this copy's memory: the whole process tree (the game and its translators), then where it sits.
static void snapshot(void) {
    PlatProcessMemory p[16];
    uint32_t n = plat_process_tree_memory(p, 16);
    uint64_t priv = 0, ws = 0;
    for (uint32_t i = 0; i < n; i++) priv += p[i].private_bytes, ws += p[i].resident_bytes;
    double self, used, limit;
    plat_commit_info(&self, &used, &limit);
    rt_log("MEMORY SNAPSHOT: tree %u processes, private %.1f MiB, working set %.1f MiB; system commit %.0f / %.0f MiB", n,
           priv / 1048576.0, ws / 1048576.0, used, limit);
    for (uint32_t i = 0; i < n; i++)
        rt_log("memsnap: process %s pid %u parent %u: private %.1f MiB, working set %.1f MiB", p[i].image, p[i].pid,
               p[i].parent_pid, p[i].private_bytes / 1048576.0, p[i].resident_bytes / 1048576.0);
    mem_log_guest_usage();
    vk_mem_log_usage();
}

static unsigned snapshot_ms;

static void snapshot_main(void *arg) {
    (void)arg;
    for (;;) {
        snapshot();
        plat_sleep_ms(snapshot_ms);
    }
}

void memdiag_start(void) {
    const char *s = cfg_get("TOTK_MEMORY_SNAPSHOT_MS");
    int ms = s ? atoi(s) : 0;
    if (ms > 0) {
        snapshot_ms = ms < 1000 ? 1000 : ms > 3600000 ? 3600000 : (unsigned)ms;
        plat_thread_spawn(snapshot_main, NULL, "memsnap", 0);
    }
    const char *v = getenv("TOTK_MEMDIAG");
    if (!v || !*v || *v == '0') return;
    plat_thread_spawn(memdiag_main, NULL, "memdiag", 0);
}
#else
void memdiag_start(void) {}
#endif
