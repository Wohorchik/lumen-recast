// The frozen regions of runtime/memory.c over a fake page table: a region that was one read-write run is thawed and
// frozen again without asking the OS, and every mapping change makes the next freeze ask again.
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>

#include "../runtime/memory.c"

#define BASE 0x200000000ull
#define PAGES 2048   // four regions
static int state[PAGES];   // PLAT_MEM_RESERVED or PLAT_PROT_*
static int queries, protects, fails;
static uint32_t now_ms = 100000;

#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); fails++; } } while (0)

static int *page(uint64_t a) {
    if (a < BASE || a >= BASE + PAGES * PAGE) { printf("FAIL: address %#llx\n", (unsigned long long)a); exit(1); }
    return &state[(a - BASE) / PAGE];
}
static int set(uint64_t a, uint64_t n, int v) {
    for (uint64_t x = a; x < a + n; x += PAGE) *page(x) = v;
    return 1;
}
int plat_mem_state(uint64_t a, uint64_t limit, uint64_t *end) {
    int v = *page(a);
    uint64_t x = a + PAGE;
    while (x < limit && *page(x) == v) x += PAGE;
    *end = x < limit ? x : limit;
    queries++;
    return v;
}
// What mem_guest_readable says while a mapping change is half done: probe_at is asked from inside the OS call.
static uint64_t probe_at;
static int probe_said = -1, held;   // held: the lock is taken for a change
static uint64_t thaw_at;          // a region being thawed: what a reader is told when its pages turn writable
static int thaw_said = -1;
static void probe(void) {
    if (!probe_at) return;
    uint64_t at = probe_at;
    probe_at = 0;
    probe_said = mem_guest_readable(at, 8);
}
int plat_mem_protect(uint64_t a, uint64_t n, int prot) {
    for (uint64_t x = a; x < a + n; x += PAGE)
        if (*page(x) == PLAT_MEM_RESERVED) return 0;   // VirtualProtect refuses a range with a hole
    protects++;
    set(a, n, prot);
    if (prot == PLAT_PROT_NONE) probe();
    if (prot == PLAT_PROT_RW && thaw_at >= a && thaw_at < a + n) thaw_said = mem_frozen(thaw_at), thaw_at = 0;
    return 1;
}
int plat_mem_commit(uint64_t a, size_t n) { return set(a, n, PLAT_PROT_RW); }
int plat_mem_decommit(uint64_t a, uint64_t n) { set(a, n, PLAT_MEM_RESERVED); probe(); return 1; }
int plat_mem_readable(uint64_t a, uint64_t n) { (void)n; return *page(a) != PLAT_MEM_RESERVED && *page(a) != PLAT_PROT_NONE; }
uint64_t plat_now_ns(void) { return (uint64_t)now_ms * 1000000; }
void plat_mutex_lock(PlatMutex *m) { if (m == &lock) held++; }
void plat_mutex_unlock(PlatMutex *m) { if (m == &lock) held--; }
int plat_mutex_trylock_shared(PlatMutex *m) { (void)m; return !held; }
void plat_mutex_unlock_shared(PlatMutex *m) { (void)m; }
int ldr_count(void) { return 0; }
const RtLoaded *ldr_module(int i) { (void)i; return 0; }
void rt_log(const char *fmt, ...) { (void)fmt; }
void rt_fatal(const char *fmt, ...) { printf("FAIL: fatal: %s\n", fmt); exit(1); }

static int all(uint64_t a, uint64_t n, int v) {
    for (uint64_t x = a; x < a + n; x += PAGE)
        if (*page(x) != v) return 0;
    return 1;
}

int main(void) {
    L.aslr.base = BASE, low_size = PAGES * PAGE;
    for (int i = 0; i < PAGES; i++) state[i] = PLAT_MEM_RESERVED;
    uint64_t r0 = BASE, r1 = BASE + FRZ_SIZE, mid = r0 + 16 * PAGE;
    commit(r0, FRZ_SIZE, "r0");
    commit(r1, FRZ_SIZE / 2, "r1");   // half a region: the rest is a hole

    // The first freeze asks; a write thaws and the next freeze goes without a query.
    CHECK(mem_freeze(r0) == 1 && queries > 0 && all(r0, FRZ_SIZE, PLAT_PROT_READ));
    queries = 0, protects = 0;
    thaw_at = mid;
    CHECK(thaw_fault(mid) == 1 && !mem_frozen(r0) && all(r0, FRZ_SIZE, PLAT_PROT_RW));
    // Another thread may write as soon as the pages are writable, without a fault: the region must not count as frozen
    // (unchanged) by then, or a snapshot taken after that write skips it for one submission.
    CHECK(thaw_said == 0);
    CHECK(mem_freeze(r0) == 1 && mem_frozen(r0) && all(r0, FRZ_SIZE, PLAT_PROT_READ));
    CHECK(queries == 0 && protects == 2);
    // A second fault of the same write, after another thread thawed: retried, still without a query.
    CHECK(thaw_fault(mid) == 1 && thaw_fault(mid) == 1 && queries == 0);

    // A file read thaws and holds; after the hold the freeze is still query-free.
    CHECK(mem_freeze(r0) == 1);
    queries = 0;
    mem_thaw(mid, PAGE);
    CHECK(!mem_frozen(r0) && mem_freeze(r0) == 0);
    now_ms += FRZ_HOLD_MS + 2;
    CHECK(mem_freeze(r0) == 1 && queries == 0);

    // A region with a hole is never taken as one run.
    CHECK(mem_freeze(r1) == 1);
    queries = 0;
    CHECK(thaw_fault(r1) == 1 && queries > 0 && all(r1, FRZ_SIZE / 2, PLAT_PROT_RW));
    CHECK(all(r1 + FRZ_SIZE / 2, FRZ_SIZE / 2, PLAT_MEM_RESERVED));

    // Mapping changes over a frozen solid region: thawed first, and the next freeze asks again.
    queries = 0;
    decommit(mid, PAGE, "hole");
    CHECK(!mem_frozen(r0) && *page(mid) == PLAT_MEM_RESERVED && all(r0, 16 * PAGE, PLAT_PROT_RW));
    CHECK(mem_freeze(r0) == 1 && queries > 0 && *page(mid) == PLAT_MEM_RESERVED);
    CHECK(thaw_fault(r0) == 1 && *page(mid) == PLAT_MEM_RESERVED && all(r0, 16 * PAGE, PLAT_PROT_RW));
    commit(mid, PAGE, "back");
    CHECK(mem_freeze(r0) == 1);
    // A guest permission change, on a region that is solid and not frozen: the freeze must see it and refuse.
    CHECK(thaw_fault(r0) == 1);
    protect(mid, PAGE, PLAT_PROT_NONE, "none");
    CHECK(mem_freeze(r0) == 0 && !mem_frozen(r0) && *page(mid) == PLAT_PROT_NONE && all(r0, 16 * PAGE, PLAT_PROT_RW));
    protect(mid, PAGE, PLAT_PROT_RW, "rw");
    CHECK(mem_freeze(r0) == 1);

    // mem_guest_readable never says yes from its own tables while the pages are already gone (TZ 41, F04).
    // a moved stack's contents are copied for real
    CHECK(mmap((void *)BASE, PAGES * PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) ==
          (void *)BASE);
    alias_pages = calloc(ALIAS_PAGES, 1);
    L.heap = (RtRange){BASE + PAGES * PAGE, FRZ_SIZE};
    L.alias = (RtRange){BASE + 2 * FRZ_SIZE, 2 * FRZ_SIZE};
    L.stack = (RtRange){BASE + FRZ_SIZE + FRZ_SIZE / 2, 16 * PAGE};
    L.pool = 1ull << 30;
    uint64_t al = L.alias.base, st = L.stack.base;
    CHECK(mem_map_physical(al, 4 * PAGE) == 0 && mem_guest_readable(al, 8));
    // a stack moved out: its source is inaccessible before the table of moved stacks names it
    probe_at = al, probe_said = -1;
    CHECK(mem_map(st, al, PAGE) == 0 && probe_said == 0);
    CHECK(!mem_guest_readable(al, 8) && mem_guest_readable(al + PAGE, 8));
    CHECK(mem_unmap(st, al, PAGE) == 0 && mem_guest_readable(al, 8));
    // unmapped: the pages are decommitted before the page map says so
    probe_at = al, probe_said = -1;
    CHECK(mem_unmap_physical(al, 4 * PAGE) == 0 && probe_said == 0 && !mem_guest_readable(al, 8));

    printf(fails ? "freeze_check: %d FAILED\n" : "freeze_check: ok\n", fails);
    return fails != 0;
}
