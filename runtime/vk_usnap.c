// Uniform blocks as of the submit call. NVN starts the GPU when nvnQueueSubmitCommands returns and the GPU reads the
// constants soon after; here the replay records for several milliseconds, and the GPU reads a pool's bytes when it
// runs the part that uses them (the VRAM mirror's sync copies run then, vk_memory.c "VRAM mirror"). Meanwhile the game,
// having handed the frame over, rewrites per-object uniform blocks on other threads with no fence: late draws read
// another object's matrix (phantom rocks, a flat far field; TotK 1.2.1's producer f_70008c6460, 14-24 ms after the
// submit). So at the start of a submission's recording every uniform range it binds is copied into an arena of its own,
// and the uniform bindings of the replay use the copy.
// - Only ranges of imported pools (memory the CPU writes) are copied, aligned out to 256 bytes (the largest
//   minUniformBufferOffsetAlignment) and at most 64 KiB from the bound address, overlapping ones merged.
// - A range the GPU wrote in a submission that has not completed is left out: its bytes reach guest memory only with
//   that submission's write-back, the mirror holds them until then.
// - A GPU write within the submission (UpdateUniformBuffer, a storage buffer a shader writes, a buffer copy or fill,
//   an image-to-buffer copy: vk_usnap_drop) drops the copies it touches from then on, so later draws read the result.
// - The arena goes back to a free list once the submission's fence is done (completion thread).
// The design follows MacNativeGames' TOTK_UBO_SNAPSHOT (games/totk/third_party/d2r_gfx/gfx/nvn/nvn_mtl.m usnap_take,
// usnap_drop; MIT, Copyright (c) 2026 jhaizhou); the code is ours.
// The copy is taken where vk_exec_record starts: at the submit call when the replay runs on the submitting thread, later
// with TOTK_REPLAY_ASYNC. TOTK_UBO_SNAPSHOT=0 binds live memory as before; =ab alternates (TOTK_AB).
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "host.h"
#include "nvn_api.h"
#include "vk.h"
#include "vk_dlaa.h"
#include "platform/platform.h"

#define ALIGN 256u
#define MAX_RANGE (64u << 10)
#define ARENA_MIN (4u << 20)
#define CALL_DEPTH 16

typedef struct Arena {
    struct Arena *next;
    VkBuffer buf;
    VmaAllocation alloc;
    uint8_t *map;
    uint8_t *cpu;    // with DLSS (vk_dlaa_available), the same bytes in host memory for the CPU's reads (vk_usnap_bytes):
                     // map is often device memory through the BAR, written fast but read back at about a microsecond a
                     // cache line. Without DLSS nothing reads them back, and the bytes go into map in one copy.
    uint64_t size;
} Arena;

typedef struct { uint64_t lo, hi; } Rng;
typedef struct { uint64_t lo, hi, off; int dropped; } Reg;
typedef struct { uint64_t lo, hi, fence; } Wrote;

static struct {
    int mode;                   // rt_knob: 0 off, 1 on, 2 ab
    int on;                     // this submission has a snapshot
    uint64_t fence, gen;
    Arena *arena;
    Reg *reg;                   // the installed snapshot's regions: merged, sorted by lo, disjoint (owned by snap)
    int nreg;
    struct Snap *snap;
    Wrote *wr;                  // GPU writes of submissions not known to be complete
    int nwr, cwr;
    // since the last summary
    uint64_t subs, regions, bytes, copy_ns, hits, drops, inflight, refused, off_subs;
    uint64_t early, v_regions, v_bytes, v_subs;   // TOTK_USNAP_VERIFY: installed early copies, regions and bytes the game rewrote after the submit
} U;

// Capture (vk_usnap_capture) and install (vk_usnap_begin) are split so that TOTK_REPLAY_ASYNC can take the copy where the
// game submits and bind it on the replay thread. Capture touches K (under cap_lock) and, for counters, U.
static struct {
    Rng *col;   // collected ranges
    int ncol, ccol;
    Reg *reg;   // merged scratch
    int nreg, creg;
} K;
typedef struct Snap {
    Arena *arena;
    Reg *reg;
    uint8_t *host;        // TOTK_USNAP_VERIFY: a second read of the copied ranges, in host memory (the arena may be device memory)
    int nreg, early, filtered;   // filtered: capture already left out the ranges a GPU write in flight touches
    int upload;           // TOTK_USNAP_UPLOAD: the device copy is still to be made, by vk_usnap_begin
    uint64_t total, copy_ns, refused, inflight, done0;   // done0: the newest completed fence when the copy began
} Snap;
static int verify_on(void) {
    static int v = -1;
    if (v < 0) v = rt_knob("USNAP_VERIFY", "0") == 1;
    return v;
}
// TOTK_USNAP_UPLOAD (default 0): with a host copy (DLSS), 1 leaves the write of the device copy to the recorder thread.
// It reads the host copy, which nothing writes after the capture, so the bytes are those of the capture. The arena is
// free again only when the submission's fence is done, after the recorder made the copy. check: 1, and a submission that
// would overtake its copy, or a device copy that differs from the host copy in a sampled block, is logged.
static int upload_mode(void) {
    static int m = -1;
    if (m < 0) {
        const char *v = cfg_get("TOTK_USNAP_UPLOAD");
        m = v && !strcmp(v, "check") ? 2 : v && !strcmp(v, "1");
        if (m) rt_log("vk_usnap: UPLOAD=%s: the recorder writes the device copy", v);
        if (m == 2) rec_host_copy_check();
    }
    return m;
}
static uint64_t up_subs, up_rec, up_checked, up_bad;

static Snap *preset;      // the replay thread: the snapshot taken at submit time for the next vk_usnap_begin
static int preset_set;

static Arena *free_arenas;
static PlatMutex free_lock = PLAT_MUTEX_INIT;

static void *grow(void *p, int *cap, size_t elem) {
    int n = *cap ? *cap * 2 : 1024;
    void *q = realloc(p, (size_t)n * elem);
    if (!q) rt_fatal("vk_usnap: out of memory");
    *cap = n;
    return q;
}

static Arena *arena_get(uint64_t need) {
    plat_mutex_lock(&free_lock);
    Arena **pp = &free_arenas, *a = NULL;
    for (; *pp; pp = &(*pp)->next)
        if ((*pp)->size >= need) {
            a = *pp, *pp = a->next;
            break;
        }
    plat_mutex_unlock(&free_lock);
    if (a) return a;
    a = calloc(1, sizeof *a);
    if (!a) rt_fatal("vk_usnap: out of memory");
    a->size = need < ARENA_MIN ? ARENA_MIN : (need + (1u << 20) - 1) & ~(uint64_t)((1u << 20) - 1);
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = a->size,
                             // transfer source: DLAA copies the camera block out (vk_dlaa.c mv_pass)
                             .usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT};
    // Device-local through the BAR when the device has it (the GPU reads constants on every draw), else host memory.
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
                                  .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                                           VMA_ALLOCATION_CREATE_MAPPED_BIT};
    VmaAllocationInfo info;
    VkResult res = vmaCreateBuffer(vk_ctx()->vma, &bi, &ai, &a->buf, &a->alloc, &info);
    if (res != VK_SUCCESS) {
        rt_log("vk_usnap: arena of %llu bytes failed (%d): this submission binds live memory",
               (unsigned long long)a->size, (int)res);
        free(a);
        return NULL;
    }
    a->map = info.pMappedData;
    rt_log("vk_usnap: new arena of %.1f MiB", a->size / 1048576.0);
    return a;
}

static void arena_done(void *arg) {   // completion thread: the GPU has read it
    Arena *a = arg;
    plat_mutex_lock(&free_lock);
    a->next = free_arenas, free_arenas = a;
    plat_mutex_unlock(&free_lock);
}

static void collect(const op_hdr *h, int depth) {
    for (;;) {
        if (h->size < sizeof *h || (h->size & 7) || h->op >= OP_COUNT_)
            rt_fatal("vk_usnap: corrupt command record at %p: op %u size %u", (const void *)h, h->op, h->size);
        const void *a = nvn_op_payload(h);
        if (h->op == OP_END) return;
        if (h->op == OP_JUMP) {
            h = (const op_hdr *)(uintptr_t)((const p_jump *)a)->target;
            continue;
        }
        if (h->op == OP_CALL && depth < CALL_DEPTH) collect(nvn_op_first(((const p_jump *)a)->target), depth + 1);
        if (h->op == OP_BIND_UBO) {
            const p_bind_buf *b = a;
            if (b->addr && b->size) {
                uint64_t n = b->size < MAX_RANGE ? b->size : MAX_RANGE;
                // the vertex stage's object and bone blocks: also the game's other copy on either side, which still
                // holds last frame's (vk_mvprev.c)
                uint64_t step = vk_mvprev_step(b->stage, b->index, b->size);
                // which neighbours lie in an imported pool, per block and vk_mem_gen: the same blocks are bound by
                // many draws, and two resolves for each binding were a quarter of the snapshot's time
                static struct { uint64_t addr, size, gen; int ok; } nc[1024];
                uint32_t ci = (uint32_t)((b->addr ^ n << 48) * 0x9E3779B97F4A7C15ull >> 54);
                uint64_t gen = vk_mem_gen();
                int known = step && nc[ci].addr == b->addr && nc[ci].size == n && nc[ci].gen == gen, ok = 0;
                for (int k = step ? -1 : 0; k <= (step ? 1 : 0); k++) {
                    uint64_t at = b->addr + (uint64_t)((int64_t)k * (int64_t)step);
                    if (k < 0 && b->addr < step) continue;
                    // a neighbour past its pool would make the whole merged region fail the pool check below, and
                    // the bindings in it read live memory again
                    VkMemSpan sp;
                    uint64_t lo = at & ~(uint64_t)(ALIGN - 1);
                    if (k && known) {
                        if (!(nc[ci].ok >> (k + 1) & 1)) continue;
                    } else if (k) {
                        if (!vk_mem_resolve(lo, at + n - lo, &sp) || sp.alloc || !sp.pool || sp.avail < at + n - lo ||
                            (sp.cls != VK_MCLS_HOST_CACHED && sp.cls != VK_MCLS_HOST_UNC))
                            continue;
                        ok |= 1 << (k + 1);
                    }
                    if (K.ncol == K.ccol) K.col = grow(K.col, &K.ccol, sizeof *K.col);
                    K.col[K.ncol++] = (Rng){at & ~(uint64_t)(ALIGN - 1), at + n};
                }
                if (step && !known) nc[ci].addr = b->addr, nc[ci].size = n, nc[ci].gen = gen, nc[ci].ok = ok;
            }
        }
        h = nvn_op_next(h);
    }
}

static int by_lo(const void *a, const void *b) {
    uint64_t x = ((const Rng *)a)->lo, y = ((const Rng *)b)->lo;
    return x < y ? -1 : x > y;
}
static int wr_by_lo(const void *a, const void *b) {
    uint64_t x = ((const Wrote *)a)->lo, y = ((const Wrote *)b)->lo;
    return x < y ? -1 : x > y;
}

// Sorts the collected ranges by lo. A town frame binds about 10,000 uniform ranges and qsort took half a millisecond
// of the copy's 0.96 ms on the game thread, so they go through an LSD radix sort on (lo - lowest) / ALIGN, three
// passes of 11 bits; qsort is left for a span that does not fit in 33 bits (2 TiB).
#define RADIX_BITS 11
// cap_lock serializes both builders. Keep the full endpoints: a hash collision
// must never drop a distinct interval. Repeated starts have the same union
// when only their largest end survives. A collision merely misses that saving.
static int plan_mode = -1, plan_stats;
static uint64_t plan_checked, plan_bad, plan_unstable, plan_guest;

static void compact_col(void) {
    enum { SLOTS = 4096 };
    int slot[SLOTS] = {0}, n = 0;
    for (int i = 0; i < K.ncol; i++) {
        Rng r = K.col[i];
        unsigned h = (unsigned)((r.lo >> 8) * 0x9e3779b97f4a7c15ull >> 52);
        int j = slot[h] - 1;
        if (j >= 0 && K.col[j].lo == r.lo) {
            if (K.col[j].hi < r.hi) K.col[j].hi = r.hi;
        } else {
            slot[h] = n + 1;
            K.col[n++] = r;
        }
    }
    K.ncol = n;
}

static void sort_col(int fast) {
    static Rng *tmp;
    static int ctmp;
    if (fast && K.ncol >= (1 << RADIX_BITS)) compact_col();
    int n = K.ncol;
    if (n < 2) return;
    uint64_t lo = UINT64_MAX, hi = 0;
    for (int i = 0; i < n; i++) {
        if (K.col[i].lo < lo) lo = K.col[i].lo;
        if (K.col[i].lo > hi) hi = K.col[i].lo;
    }
    if ((hi - lo) / ALIGN >> (3 * RADIX_BITS)) {
        qsort(K.col, (size_t)n, sizeof *K.col, by_lo);
        return;
    }
    if (ctmp < n) {
        free(tmp);
        ctmp = K.ccol;
        if (!(tmp = malloc((size_t)ctmp * sizeof *tmp))) rt_fatal("vk_usnap: out of memory");
    }
    Rng *src = K.col, *dst = tmp;
    uint64_t span = (hi - lo) / ALIGN;
    for (int pass = 0; pass < 3; pass++) {
        if (fast && !(span >> (pass * RADIX_BITS))) break;
        int shift = pass * RADIX_BITS, count[1 << RADIX_BITS] = {0};
        for (int i = 0; i < n; i++) count[(src[i].lo - lo) / ALIGN >> shift & ((1 << RADIX_BITS) - 1)]++;
        for (int k = 0, sum = 0; k < 1 << RADIX_BITS; k++) {
            int c = count[k];
            count[k] = sum, sum += c;
        }
        for (int i = 0; i < n; i++) dst[count[(src[i].lo - lo) / ALIGN >> shift & ((1 << RADIX_BITS) - 1)]++] = src[i];
        Rng *t = src;
        src = dst, dst = t;
    }
    if (src != K.col) {
        if (fast) {
            tmp = K.col, K.col = src;
            int cap = K.ccol;
            K.ccol = ctmp, ctmp = cap;
        } else memcpy(K.col, src, (size_t)n * sizeof *src);
    }
}

// Keeps the GPU writes of submissions that are not done, merged into disjoint ranges sorted by lo (the terrain rewrites
// one block before every draw: hundreds of equal entries), each with the newest fence among its parts.
static void wr_prune(uint64_t done) {
    int n = 0;
    for (int i = 0; i < U.nwr; i++)
        if (U.wr[i].fence > done) U.wr[n++] = U.wr[i];
    qsort(U.wr, (size_t)n, sizeof *U.wr, wr_by_lo);
    int m = 0;
    for (int i = 0; i < n; i++) {
        if (m && U.wr[i].lo <= U.wr[m - 1].hi) {
            if (U.wr[i].hi > U.wr[m - 1].hi) U.wr[m - 1].hi = U.wr[i].hi;
            if (U.wr[i].fence > U.wr[m - 1].fence) U.wr[m - 1].fence = U.wr[i].fence;
        } else {
            U.wr[m++] = U.wr[i];
        }
    }
    U.nwr = m;
}
static int wr_hits(uint64_t lo, uint64_t hi) {   // wr_prune ran: disjoint, sorted
    int a = 0, b = U.nwr;
    while (a < b) {
        int k = (a + b) / 2;
        if (U.wr[k].hi <= lo) a = k + 1;
        else b = k;
    }
    return a < U.nwr && U.wr[a].lo < hi;
}

static void summary(void) {
    if (U.subs + U.off_subs < 3600) return;
    double s = U.subs ? (double)U.subs : 1.0;
    rt_log("vk_usnap: %llu submissions with a snapshot, %llu without; per submission %.0f ranges, %.1f KiB copied in "
           "%.3f ms, %.0f uniform bindings from the copy, %.1f dropped by GPU writes, %.1f left out (GPU writes in "
           "flight), %.1f refused (not an imported pool)",
           (unsigned long long)U.subs, (unsigned long long)U.off_subs, U.regions / s, U.bytes / s / 1024.0,
           U.copy_ns / s / 1e6, U.hits / s, U.drops / s, U.inflight / s, U.refused / s);
    if (U.early)
        rt_log("vk_usnap: %llu of them copied at the submit call%s", (unsigned long long)U.early,
               U.v_subs ? "" : "");
    if (U.v_subs)
        rt_log("vk_usnap: verify: %.2f regions (%.1f KiB) per submission rewritten after the submit call",
               (double)U.v_regions / (double)U.v_subs, (double)U.v_bytes / (double)U.v_subs / 1024.0);
    U.early = U.v_regions = U.v_bytes = U.v_subs = 0;
    U.subs = U.off_subs = U.regions = U.bytes = U.copy_ns = U.hits = U.drops = U.inflight = U.refused = 0;
}

static int usnap_mode(void) {
    if (!U.mode) U.mode = rt_knob("UBO_SNAPSHOT", "1") + 1;   // stored +1: 0 is "not read yet"
    return RT_KNOB_ON(U.mode - 1);
}

// Copies the uniform ranges the handles bind into an arena of their own. filter: leave out the ranges a GPU write in
// flight touches (needs U.wr, so the recording thread only); without it install marks them dropped.
static Snap *capture_locked(const uint64_t *handles, int n, int filter);
Snap *vk_usnap_capture(const uint64_t *handles, int n, int filter) {
    if (!usnap_mode()) return NULL;
    static PlatMutex cap_lock = PLAT_MUTEX_INIT;   // the game thread (early) and the replay thread (late, USNAP_EARLY=ab) share K
    plat_mutex_lock(&cap_lock);
    Snap *r = capture_locked(handles, n, filter);
    plat_mutex_unlock(&cap_lock);
    return r;
}

typedef struct { uint64_t total, refused, inflight; } Plan;

static Plan merge_col(int filter, int fast) {
    // merge, keeping only what lies wholly in one imported pool (and, filtered, no GPU write in flight touches)
    int w = 0;
    K.nreg = 0;
    uint64_t total = 0, refused = 0, inflight = 0;
    for (int i = 0; i < K.ncol;) {
        uint64_t lo = K.col[i].lo, hi = K.col[i].hi;
        for (i++; i < K.ncol && K.col[i].lo <= hi; i++)
            if (K.col[i].hi > hi) hi = K.col[i].hi;
        VkMemSpan sp;
        if (!vk_mem_resolve(lo, hi - lo, &sp) || sp.alloc || !sp.pool || sp.avail < hi - lo ||
            (sp.cls != VK_MCLS_HOST_CACHED && sp.cls != VK_MCLS_HOST_UNC)) {
            refused++;
            continue;
        }
        // Both lists are sorted and disjoint after wr_prune and merging.
        if (filter && fast)
            while (w < U.nwr && U.wr[w].hi <= lo) w++;
        if (filter && (fast ? w < U.nwr && U.wr[w].lo < hi : wr_hits(lo, hi))) {
            inflight++;
            continue;
        }
        if (K.nreg == K.creg) K.reg = grow(K.reg, &K.creg, sizeof *K.reg);
        K.reg[K.nreg++] = (Reg){lo, hi, total, 0};
        total += (hi - lo + ALIGN - 1) & ~(uint64_t)(ALIGN - 1);
    }
    return (Plan){total, refused, inflight};
}

// Rebuild only what changed: collect and the completed-fence cutoff are shared.
// The original plan and its first read always go to the game in check mode. Equal plans read the same guest ranges, so
// different bytes then mean the game wrote between the two reads: that is counted apart (guest), not as a mismatch.
static typeof(K) shadow;
static void check_plan(Plan ref, int filter, const uint8_t *bytes, uint64_t gen) {
    typeof(K) saved = K;
    K = shadow;
    sort_col(1);
    Plan alt = merge_col(filter, 1);
    shadow = K;
    K = saved;
    int bad = alt.total != ref.total || alt.refused != ref.refused ||
              alt.inflight != ref.inflight || K.nreg != shadow.nreg;
    int i = 0;
    for (; !bad && i < K.nreg; i++) {
        const Reg *a = &K.reg[i], *b = &shadow.reg[i];
        if (a->lo != b->lo || a->hi != b->hi || a->off != b->off || a->dropped != b->dropped) {
            bad = 1;
            break;
        }
    }
    if (!bad && gen != vk_mem_gen()) {
        if (!plan_unstable++) rt_log("vk_usnap: PLAN check skipped: memory generation changed");
        return;   // even an unrelated pool change can bump the global generation
    }
    int guest = 0;
    if (!bad && ref.total) {
        uint8_t *other = malloc(ref.total);
        if (!other) rt_fatal("vk_usnap: check allocation failed");
        for (i = 0; i < shadow.nreg; i++) {
            const Reg *b = &shadow.reg[i];
            memcpy(other + b->off, (const void *)(uintptr_t)b->lo, b->hi - b->lo);
        }
        for (int j = 0; j < K.nreg && !guest; j++)
            guest = memcmp(bytes + K.reg[j].off, other + K.reg[j].off, K.reg[j].hi - K.reg[j].lo) != 0;
        free(other);
    }
    plan_checked++, plan_guest += (uint64_t)guest;
    if (bad && plan_bad++ < 20)
        rt_log("vk_usnap: PLAN mismatch region=%d old=%d new=%d filter=%d", i, K.nreg, shadow.nreg, filter);
    if (!(plan_checked % 3600))
        rt_log("vk_usnap: PLAN checked=%llu mismatches_total=%llu unstable=%llu guest_changed=%llu",
               (unsigned long long)plan_checked, (unsigned long long)plan_bad, (unsigned long long)plan_unstable,
               (unsigned long long)plan_guest);
}

static void plan_report(const uint64_t *t, int raw, int kept, int filter) {
    static struct { uint64_t ns[7], n, raw, kept; } stats[2];
    typeof(stats[0]) *p = &stats[!!filter];
    for (int i = 0; i < 7; i++) p->ns[i] += t[i + 1] - t[i];
    p->raw += raw, p->kept += kept;
    if (++p->n < 3600) return;
    double d = p->n * 1e6;
    rt_log("vk_usnap: PLAN mode=%d filter=%d n=%llu raw=%.1f kept=%.1f ms collect=%.3f sort=%.3f prune=%.3f "
           "merge=%.3f arena=%.3f copy=%.3f upload=%.3f", plan_mode, filter, (unsigned long long)p->n,
           (double)p->raw / p->n, (double)p->kept / p->n, p->ns[0]/d, p->ns[1]/d, p->ns[2]/d,
           p->ns[3]/d, p->ns[4]/d, p->ns[5]/d, p->ns[6]/d);
    memset(p, 0, sizeof *p);
}

static Snap *capture_locked(const uint64_t *handles, int n, int filter) {
    if (plan_mode < 0) {
        const char *v = cfg_get("TOTK_USNAP_PLAN");
        plan_mode = v && !strcmp(v, "check") ? 2 : v && !strcmp(v, "1");
        plan_stats = rt_knob("USNAP_PHASES", "0") == 1;
        if (plan_mode || plan_stats) rt_log("vk_usnap: PLAN mode=%d phases=%d", plan_mode, plan_stats);
    }
    int fast = plan_mode == 1, check = plan_mode == 2;
    uint64_t t0 = kern_now_ns(), done0 = vk_sync_fence_done();
    uint64_t t[8], gen = check ? vk_mem_gen() : 0;
    t[0] = t0;
    K.ncol = 0;
    for (int i = 0; i < n; i++)
        if (handles[i]) collect(nvn_op_first(handles[i]), 0);
    int raw = K.ncol;
    if (check) {
        while (shadow.ccol < raw) shadow.col = grow(shadow.col, &shadow.ccol, sizeof *shadow.col);
        if (raw) memcpy(shadow.col, K.col, (size_t)raw * sizeof *K.col);
        shadow.ncol = raw;
    }
    if (plan_stats) t[1] = kern_now_ns();
    sort_col(fast);
    if (plan_stats) t[2] = kern_now_ns();
    if (filter) wr_prune(vk_sync_fence_done());
    if (plan_stats) t[3] = kern_now_ns();
    Plan plan = merge_col(filter, fast);
    uint64_t total = plan.total, refused = plan.refused, inflight = plan.inflight;
    if (plan_stats) t[4] = kern_now_ns();
    if (!K.nreg) {
        if (check) check_plan(plan, filter, NULL, gen);
        U.refused += refused, U.inflight += inflight;   // counters only: a racy tally is fine
        return NULL;
    }
    Arena *arena = arena_get(total);
    if (!arena) return NULL;
    uint8_t *dst = arena->map;
    if (vk_dlaa_available()) {
        if (!arena->cpu && !(arena->cpu = malloc(arena->size))) rt_fatal("vk_usnap: out of memory");
        dst = arena->cpu;
    }
    if (plan_stats) t[5] = kern_now_ns();
    for (int i = 0; i < K.nreg; i++)
        memcpy(dst + K.reg[i].off, (const void *)(uintptr_t)K.reg[i].lo, K.reg[i].hi - K.reg[i].lo);
    if (plan_stats) t[6] = kern_now_ns();
    uint8_t *host = NULL;
    if (!filter && verify_on() && (host = malloc(total)))   // from guest memory again: the arena may be device memory, slow to read
        for (int i = 0; i < K.nreg; i++)
            memcpy(host + K.reg[i].off, (const void *)(uintptr_t)K.reg[i].lo, K.reg[i].hi - K.reg[i].lo);
    int upload = dst != arena->map && upload_mode();
    if (!upload) {
        if (dst != arena->map) memcpy(arena->map, dst, total);   // one sequential write into the device copy
        vmaFlushAllocation(vk_ctx()->vma, arena->alloc, 0, total);   // a no-op on coherent memory
    }
    if (plan_stats) t[7] = kern_now_ns();
    if (check) check_plan(plan, filter, dst, gen);
    Snap *sn = malloc(sizeof *sn);
    if (!sn) rt_fatal("vk_usnap: out of memory");
    sn->reg = malloc(sizeof *sn->reg * (size_t)K.nreg);
    if (!sn->reg) rt_fatal("vk_usnap: out of memory");
    memcpy(sn->reg, K.reg, sizeof *sn->reg * (size_t)K.nreg);
    sn->upload = upload, sn->host = host, sn->arena = arena, sn->nreg = K.nreg, sn->filtered = filter, sn->total = total, sn->early = !filter;
    sn->refused = refused, sn->inflight = inflight, sn->done0 = done0;
    sn->copy_ns = kern_now_ns() - t0;
    if (plan_stats) plan_report(t, raw, K.ncol, filter);
    return sn;
}

// A snapshot nobody installed (shutdown with the queue not empty): the arena goes back at once, the GPU never read it.
void vk_usnap_discard(Snap *sn) {
    if (!sn) return;
    arena_done(sn->arena);
    free(sn->host), free(sn->reg), free(sn);
}

// TOTK_USNAP_EARLY (with TOTK_REPLAY_ASYNC): 1 (default) copies at the submit call, 0 at the replay as before, ab alternates.
int vk_usnap_early(void) {
    static int m = -1;
    if (m < 0) m = rt_knob("USNAP_EARLY", "1");
    return RT_KNOB_ON(m);
}

// The replay thread: the next vk_usnap_begin installs sn (NULL: none) instead of taking a copy now.
void vk_usnap_preset(Snap *sn) { preset = sn, preset_set = 1; }

// The replay thread, after the submission: a preset no vk_usnap_begin took (nothing recorded) is let go.
void vk_usnap_preset_clear(void) {
    if (preset_set) vk_usnap_discard(preset);
    preset = NULL, preset_set = 0;
}

void vk_usnap_begin(const uint64_t *handles, int n, uint64_t fence) {
    U.on = 0, U.fence = fence, U.gen++;
    U.arena = NULL, U.reg = NULL, U.nreg = 0;
    summary();
    Snap *sn;
    if (preset_set) sn = preset, preset = NULL, preset_set = 0;
    else sn = usnap_mode() ? vk_usnap_capture(handles, n, 1) : NULL;
    if (!sn) {
        if (!usnap_mode()) U.off_subs++;
        return;
    }
    if (!sn->filtered) {   // captured at submit time: the writes of the submissions before it are known only now
        // judged as of the copy: a write that finished since is in guest memory only after the copy was taken
        wr_prune(sn->done0);
        for (int i = 0; i < sn->nreg; i++)
            if (wr_hits(sn->reg[i].lo, sn->reg[i].hi)) sn->reg[i].dropped = 1, U.inflight++;
    }
    if (sn->host) {   // what changed in guest memory since the submit call
        const uint8_t *cp = sn->host;
        uint64_t rw = 0, by = 0;
        for (int i = 0; i < sn->nreg; i++) {
            uint64_t len = sn->reg[i].hi - sn->reg[i].lo;
            if (memcmp(cp + sn->reg[i].off, (const void *)(uintptr_t)sn->reg[i].lo, len)) rw++, by += len;
        }
        U.v_subs++, U.v_regions += rw, U.v_bytes += by;
    }
    if (sn->early) U.early++;
    U.snap = sn, U.reg = sn->reg, U.nreg = sn->nreg, U.arena = sn->arena;
    U.on = 1;
    if (sn->upload) {
        up_subs++, up_rec += (uint64_t)rec_host_copy(sn->arena->alloc, sn->arena->map, sn->arena->cpu, sn->total);
        if (up_subs % 3600 == 0)
            rt_log("vk_usnap: UPLOAD %llu submissions, %llu by the recorder, %llu blocks checked, mismatches_total=%llu",
                   (unsigned long long)up_subs, (unsigned long long)up_rec, (unsigned long long)up_checked,
                   (unsigned long long)up_bad);
    }
    U.refused += sn->refused, U.inflight += sn->inflight;
    U.subs++, U.regions += (uint64_t)sn->nreg, U.bytes += sn->total, U.copy_ns += sn->copy_ns;
}

void vk_usnap_end(uint64_t fence) {
    if (U.snap && U.snap->upload && upload_mode() == 2) {   // one 4 KiB block a submission: device memory reads slowly
        rec_drain();
        uint64_t blocks = (U.snap->total + 4095) / 4096, at = up_subs * 2654435761u % blocks * 4096;
        uint64_t n = U.snap->total - at < 4096 ? U.snap->total - at : 4096;
        up_checked++;
        if (memcmp(U.arena->map + at, U.arena->cpu + at, n) && up_bad++ < 20)
            rt_log("vk_usnap: UPLOAD mismatch at %llu fence=%llu", (unsigned long long)at, (unsigned long long)fence);
    }
    if (U.arena) vk_completion_add(fence, arena_done, U.arena), U.arena = NULL;
    if (U.snap) free(U.snap->host), free(U.snap->reg), free(U.snap), U.snap = NULL;
    U.reg = NULL, U.nreg = 0;
    U.on = 0, U.gen++;
}

// First region whose end is above a.
static int first_above(uint64_t a) {
    int lo = 0, hi = U.nreg;
    while (lo < hi) {
        int m = (lo + hi) / 2;
        if (U.reg[m].hi <= a) lo = m + 1;
        else hi = m;
    }
    return lo;
}

int vk_usnap_find(uint64_t addr, uint64_t n, uint64_t align, VkDescriptorBufferInfo *out) {
    if (!U.on || !n) return 0;
    int i = first_above(addr);
    if (i >= U.nreg) return 0;
    const Reg *r = &U.reg[i];
    if (r->dropped || addr < r->lo || addr + n > r->hi) return 0;
    uint64_t off = r->off + (addr - r->lo);
    if (off % align) return 0;
    *out = (VkDescriptorBufferInfo){U.arena->buf, off, n};
    U.hits++;
    return 1;
}

void vk_usnap_drop(uint64_t addr, uint64_t n) {
    if (!U.mode || !n) return;
    if (U.nwr == U.cwr) U.wr = grow(U.wr, &U.cwr, sizeof *U.wr);
    U.wr[U.nwr++] = (Wrote){addr, addr + n, U.fence};
    if (!U.on) return;
    for (int i = first_above(addr); i < U.nreg && U.reg[i].lo < addr + n; i++)
        if (!U.reg[i].dropped) U.reg[i].dropped = 1, U.drops++, U.gen++;
}

uint64_t vk_usnap_gen(void) { return U.gen; }

// the host copy where there is one (DLSS), else the device copy
static uint8_t *host_copy(void) { return U.arena->cpu ? U.arena->cpu : U.arena->map; }

const uint8_t *vk_usnap_map(void) { return U.arena ? host_copy() : NULL; }

const uint8_t *vk_usnap_bytes(uint64_t addr, uint64_t n) {
    VkDescriptorBufferInfo bi;
    return vk_usnap_find(addr, n, 1, &bi) ? host_copy() + bi.offset : NULL;
}

// The arenas back on the free list (vk_exec_draw_shutdown: the device is idle, every completion ran).
void vk_usnap_shutdown(void) {
    plat_mutex_lock(&free_lock);
    for (Arena *a = free_arenas, *next; a; a = next) next = a->next, vmaDestroyBuffer(vk_ctx()->vma, a->buf, a->alloc), free(a->cpu), free(a);
    free_arenas = NULL;
    plat_mutex_unlock(&free_lock);
}
