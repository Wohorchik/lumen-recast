// Standalone CPU test. Include the actual static builders; no Vulkan device.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "vk.h"

static unsigned flushes;
static VkResult flush_test(VkDeviceSize bytes) {
    assert(bytes && bytes <= (2u << 20));
    flushes++;
    return VK_SUCCESS;
}
#define vmaCreateBuffer(v,b,a,buf,alloc,info) ((void)(b), (void)(a), abort(), VK_ERROR_OUT_OF_DEVICE_MEMORY)
#define vmaDestroyBuffer(...) abort()
#define vmaFlushAllocation(v,a,o,n) flush_test(n)
#include "../runtime/vk_usnap.c"

static _Alignas(256) uint8_t guest[2u << 20], mapped[sizeof guest], cpu_copy[sizeof guest];
static Arena arena = {.map = mapped, .size = sizeof guest};
static uint64_t generation = 1, done;
static int dlaa, side, warnings;
static uint64_t addr(unsigned off) { return (uint64_t)(uintptr_t)(guest + off); }

void rt_fatal(const char *fmt, ...) { fputs(fmt, stderr); abort(); }
void rt_log(const char *fmt, ...) { if (strstr(fmt, "mismatch ")) warnings++; }
int rt_ab(void) { return 0; }
int rt_knob(const char *key, const char *def) { (void)key; return atoi(def); }
const char *cfg_get(const char *key) { (void)key; return NULL; }
void plat_mutex_lock(PlatMutex *m) { (void)m; }
void plat_mutex_unlock(PlatMutex *m) { (void)m; }
uint64_t kern_now_ns(void) { static uint64_t t; return ++t; }
uint64_t vk_sync_fence_done(void) { return done; }
uint64_t vk_mem_gen(void) { return generation; }
int vk_dlaa_available(void) { return dlaa; }
void vk_completion_add(uint64_t f, void (*fn)(void *), void *arg) { done = f; fn(arg); }
uint64_t vk_mvprev_step(int stage, int index, uint64_t size) {
    return side && !stage && index == 5 ? (size + 255) & ~255ull : 0;
}
int vk_mem_resolve(uint64_t a, uint64_t n, VkMemSpan *sp) {
    if (a < addr(0) || a >= addr(sizeof guest) || n > addr(sizeof guest) - a) return 0;
    *sp = (VkMemSpan){.avail = addr(sizeof guest) - a, .pool = guest, .cls = VK_MCLS_HOST_CACHED};
    return 1;
}

typedef struct { op_hdr h; p_bind_buf b; } Bind;
typedef struct { op_hdr h; p_jump jump; } Jump;
static Bind bind_at(unsigned off, unsigned len) {
    return (Bind){{OP_BIND_UBO, sizeof(Bind)}, {0, 5, addr(off), len}};
}
static void compare(uint64_t handle, int expected, uint64_t bytes, int filter) {
    uint8_t *copy = malloc(sizeof guest);
    assert(copy);
    plan_mode = 0;
    Snap *a = capture_locked(&handle, 1, filter);
    assert(a && a->nreg == expected && a->total == bytes);
    Reg *r = malloc(sizeof *r * a->nreg);
    assert(r);
    memcpy(r, a->reg, sizeof *r * a->nreg);
    memcpy(copy, mapped, a->total);
    vk_usnap_discard(a);
    memset(mapped, 0xa5, sizeof mapped);
    plan_mode = 1;
    Snap *b = capture_locked(&handle, 1, filter);
    assert(b && b->nreg == expected && b->total == bytes);
    for (int i = 0; i < expected; i++) {
        Reg v = b->reg[i];
        assert(r[i].lo == v.lo && r[i].hi == v.hi && r[i].off == v.off && r[i].dropped == v.dropped);
        assert(!memcmp(copy + v.off, mapped + v.off, v.hi - v.lo));
        assert(!memcmp((void *)(uintptr_t)v.lo, mapped + v.off, v.hi - v.lo));
        if (dlaa) assert(!memcmp(cpu_copy + v.off, mapped + v.off, v.hi - v.lo));
    }
    vk_usnap_discard(b);
    free(r);
    free(copy);
    plan_mode = 2;
    uint64_t before = plan_checked;
    Snap *c = capture_locked(&handle, 1, filter);
    assert(c && plan_checked == before + 1 && !plan_bad && !warnings);
    vk_usnap_discard(c);
}

int main(void) {
    free_arenas = &arena;
    for (unsigned i = 0; i < sizeof guest; i++) guest[i] = (uint8_t)(i * 37 + i / 256);
    op_hdr end = {OP_END, sizeof(op_hdr)};
    struct { Bind a, b; op_hdr end; } child = {bind_at(256, 512), bind_at(512, 512), end};
    struct { Bind a, b; op_hdr end; } tail = {bind_at(1024, 256), bind_at(2049, 31), end};
    struct { op_hdr begin; Jump call, jump; op_hdr poison; } root = {
        {OP_BEGIN, sizeof(op_hdr)}, {{OP_CALL, sizeof(Jump)}, {(uintptr_t)&child}},
        {{OP_JUMP, sizeof(Jump)}, {(uintptr_t)&tail}}, {OP_COUNT_, 0}};
    uint64_t h = (uintptr_t)&root;
    compare(h, 2, 1280, 1); // [256,1280) and [2048,2080)
    child.b = bind_at(4096, 256); // same recording address, changed contents
    guest[4096] ^= 0xff;
    dlaa = 1;
    arena.cpu = cpu_copy;
    compare(h, 4, 1280, 1);
    U.mode = 2;
    U.fence = 7;
    vk_usnap_drop(addr(4096), 1);
    compare(h, 3, 1024, 1);
    compare(h, 4, 1280, 0);
    Snap *early = capture_locked(&h, 1, 0);
    assert(early);
    vk_usnap_preset(early);
    vk_usnap_begin(&h, 1, 8);
    assert(!vk_usnap_bytes(addr(4096), 1) && vk_usnap_bytes(addr(256), 1));
    uint64_t old = U.gen;
    vk_usnap_drop(addr(256), 1);
    assert(U.gen != old && !vk_usnap_bytes(addr(256), 1));
    vk_usnap_end(8);
    compare(h, 4, 1280, 1);
    static struct { Bind b[4096]; op_hdr end; } many;
    for (int i = 0; i < 4096; i++) many.b[i] = bind_at(i & 1 ? 0 : 1048576, i & 2 ? 512 : 256);
    many.end = end;
    compare((uintptr_t)&many, 2, 1024, 1);
    for (int i = 0; i < 4096; i++) many.b[i] = bind_at((4095 - i) * 256, 256);
    compare((uintptr_t)&many, 1, 1048576, 1);
    side = 1;
    generation++;
    struct { Bind b; op_hdr end; } one = {bind_at(512, 256), end};
    compare((uintptr_t)&one, 1, 768, 1);
    assert(flushes && !plan_bad && !warnings);
    // Exercise the third radix digit and the wide-span fallback without dereferencing synthetic addresses.
    for (int bit = 30; bit <= 42; bit += 12) {
        K.ncol = 2;
        K.col[0] = (Rng){1ull << bit, (1ull << bit) + 1};
        K.col[1] = (Rng){0, 1};
        sort_col(1);
        assert(K.col[0].lo == 0 && K.col[1].lo == (1ull << bit));
    }
    puts("usnap plan: OK");
    return 0;
}
