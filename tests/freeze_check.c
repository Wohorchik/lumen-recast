// The frozen regions of runtime/memory.c over a fake page table: a region that was one read-write run is thawed and
// frozen again without asking the OS, and every mapping change makes the next freeze ask again.
#include <stdio.h>
#include <stdlib.h>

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
int plat_mem_protect(uint64_t a, uint64_t n, int prot) {
    for (uint64_t x = a; x < a + n; x += PAGE)
        if (*page(x) == PLAT_MEM_RESERVED) return 0;   // VirtualProtect refuses a range with a hole
    protects++;
    return set(a, n, prot);
}
int plat_mem_commit(uint64_t a, size_t n) { return set(a, n, PLAT_PROT_RW); }
int plat_mem_decommit(uint64_t a, uint64_t n) { return set(a, n, PLAT_MEM_RESERVED); }
uint64_t plat_now_ns(void) { return (uint64_t)now_ms * 1000000; }
void plat_mutex_lock(PlatMutex *m) { (void)m; }
void plat_mutex_unlock(PlatMutex *m) { (void)m; }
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
    CHECK(thaw_fault(mid) == 1 && !mem_frozen(r0) && all(r0, FRZ_SIZE, PLAT_PROT_RW));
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

    printf(fails ? "freeze_check: %d FAILED\n" : "freeze_check: ok\n", fails);
    return fails != 0;
}
