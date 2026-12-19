// Adapted from LAS Recomp runtime/cpu.h @ da35b83 (MIT, Copyright (c) 2026 Peiikai).
// Guest CPU state and helpers used by recompiled code.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct __attribute__((aligned(16))) Cpu {
    // x0-x30, then sp at 248 in x[31]'s slot: generated code addresses the Cpu from c + 128 (rt_cpu_rebase), so every
    // general register and sp sit within an 8-bit displacement. x[31] is sp; a copy of c->x copies sp too.
    union {
        uint64_t x[32];
        struct { uint64_t xlo_[31]; uint64_t sp; };   // 248
    };
    uint64_t _pad_sp;        // 256: sp's old slot, kept so pc and every later offset stay as they were
    uint64_t pc;             // 264: target for indirect dispatch
    uint64_t nzcv;           // 272: flags in bits 31..28
    uint64_t tpidr;          // 280
    uint64_t tpidrro;        // 288
    uint64_t excl_addr;      // 296
    uint64_t excl_val;       // 304
    void *thread;            // 312: runtime thread object
    uint64_t fpcr;           // 320: guest FPCR/FPSR (portable FP/SIMD lowering only; the asm path uses the host's)
    uint64_t fpsr;           // 328
    uint64_t excl_val_hi;    // 336: upper half of a 128-bit exclusive pair (LDXP/LDAXP of two X registers)
    uint64_t excl_snap;      // 344: the reservation counter of the exclusive's line at the load (rt_excl_ctr)
    float fp_th_s[4];        // 352: FP result check threshold, every lane (rt_fpcr_threshold, runtime/simd_fp.h FOKT)
    double fp_th_d[2];       // 368
    __uint128_t fp_arg[3];   // 384: operands of a vector FP op handed to its slow path (runtime/simd_fp.h FN(vredo))
    uint8_t _pad[512 - 432];
    __uint128_t v[32];       // 512
} Cpu;

_Static_assert(offsetof(Cpu, sp) == 248 && offsetof(Cpu, sp) == offsetof(Cpu, x[31]), "sp");
_Static_assert(offsetof(Cpu, pc) == 264, "pc");
_Static_assert(offsetof(Cpu, nzcv) == 272, "nzcv");
_Static_assert(offsetof(Cpu, fpcr) == 320, "fpcr");
_Static_assert(offsetof(Cpu, fpsr) == 328, "fpsr");
_Static_assert(offsetof(Cpu, fp_th_s) == 352 && offsetof(Cpu, fp_th_d) == 368, "fp_th");
_Static_assert(offsetof(Cpu, fp_arg) == 384, "fp_arg");
_Static_assert(offsetof(Cpu, v) == 512, "v");

typedef void (*GuestFn)(Cpu *);

// The Cpu pointer a generated function works with (recomp/gen.py fn_head: `Cpu *const c = rt_cpu_rebase(c_);`). It is
// the same address, but clang sees it only as an opaque c_ + 128 minus 128, so it keeps c_ + 128 in a register and
// reaches fields 0..255 (x0-x30, sp) with an 8-bit displacement instead of a 32-bit one: 3 bytes less per access.
// Callers still pass and receive the plain pointer.
static inline __attribute__((always_inline)) Cpu *rt_cpu_rebase(Cpu *p) {
    char *b = (char *)p + 128;
    __asm__("" : "+r"(b));
    return (Cpu *)(b - 128);
}

// ---- runtime services (runtime/*.c)
void rt_dispatch(Cpu *c);                 // call function at c->pc
void rt_spin_gate(Cpu *c, uint64_t head);  // a pass of a spin wait loop (kernel.c, recomp/patches.py `spin`)
void rt_svc(Cpu *c, uint32_t imm, uint64_t pc);
void rt_brk(Cpu *c, uint32_t imm, uint64_t pc) __attribute__((noreturn));
void rt_udf(Cpu *c, uint64_t pc) __attribute__((noreturn));
uint64_t rt_ticks(void);
// setjmp call sites (recomp/gen.py, runtime/sjlj.c): rt_sj_enter registers the site and returns its host save;
// rt_sj_save is plat_jmp_save under another name, so it returns twice in the lifted function that calls it.
void *rt_sj_enter(Cpu *c, void *frame);
// Drops every setjmp entry of c: called before a guest thread's or fiber's Cpu is freed, so a later Cpu at the same
// address does not inherit them (runtime/kernel.c thr_free, kern_fiber_finalize).
void rt_sj_forget(const Cpu *c);
#ifdef _WIN32
int rt_sj_save(void *j) __attribute__((returns_twice, nothrow));
#else
#include <setjmp.h>
#define rt_sj_save(j) setjmp(*(jmp_buf *)(j))   // PlatJmp is {jmp_buf b} there (platform.h)
#endif

// The FP fast paths of runtime/simd_fp.h test FPCR.RMode and the result in one compare: a result is good when its
// magnitude differs from c->fp_th_*. In round-to-nearest the threshold is the smallest normal, so NaN and +-smallest
// normal fail as before; under a directed RMode it is NaN, both compares are unordered and every result goes through
// the redo path, which rounds in the FPCR mode. It must follow every change of c->fpcr: rt_fpcr_sync sets it, and so
// does code that creates a Cpu or copies fpcr into one. A zeroed threshold is wrong, not merely slow: it passes
// +-smallest normal.
static inline void rt_fpcr_threshold(Cpu *c) {
    int directed = (c->fpcr & (3u << 22)) != 0;
    for (int i = 0; i < 4; i++) c->fp_th_s[i] = directed ? __builtin_nanf("") : 0x1p-126f;
    for (int i = 0; i < 2; i++) c->fp_th_d[i] = directed ? __builtin_nan("") : 0x1p-1022;
}

#if defined(__aarch64__)
static inline uint64_t rt_get_fpcr(void) { uint64_t v; __asm__ volatile("mrs %0, fpcr" : "=r"(v)); return v; }
static inline uint64_t rt_get_fpsr(void) { uint64_t v; __asm__ volatile("mrs %0, fpsr" : "=r"(v)); return v; }
static inline void rt_set_fpcr(uint64_t v) { __asm__ volatile("msr fpcr, %0" :: "r"(v)); }
static inline void rt_set_fpsr(uint64_t v) { __asm__ volatile("msr fpsr, %0" :: "r"(v)); }
static inline void rt_fpcr_sync(Cpu *c) { rt_fpcr_threshold(c); }
#else
// Host FP state is not the guest's here: code lifted with --simd=c keeps FPCR/FPSR in Cpu (c->fpcr, zeroed
// with the Cpu), so the host-side reset in thread start-up has nothing to do.
static inline uint64_t rt_get_fpcr(void) { return 0; }
static inline uint64_t rt_get_fpsr(void) { return 0; }
static inline void rt_set_fpcr(uint64_t v) { (void)v; }
static inline void rt_set_fpsr(uint64_t v) { (void)v; }
// The MXCSR of a host thread running guest code mirrors c->fpcr: FTZ|DAZ = FPCR.FZ, RC = nearest (FPCR.RMode takes
// the slow paths of runtime/simd.h, which switch RC around one operation). The FP helpers rely on it without checking,
// so it is set wherever FPCR or the host FP context changes: MSR FPCR (recomp/lifter.py), rt_call (thread and fiber
// entry, host code calling guest code), fiber resume (runtime/kernel.c fiber_resumed; fibers keep their own MXCSR).
// It also sets the FP result check threshold (rt_fpcr_threshold).
static inline void rt_fpcr_sync(Cpu *c) {
    rt_fpcr_threshold(c);
    unsigned cur = __builtin_ia32_stmxcsr();
    unsigned want = (cur & ~0xE040u) | (c->fpcr & (1u << 24) ? 0x8040u : 0);   // FTZ 0x8000, DAZ 0x40, RC 0x6000
    if (cur != want) __builtin_ia32_ldmxcsr(want);
}
#endif
// MSR FPCR (recomp/lifter.py): the first guest write of a directed rounding mode (FPCR.RMode, bits 22-23) is logged
// once with the caller (main.c rt_fpcr_rmode), to learn whether the game ever leaves round-to-nearest. A test of the
// value just stored, at the MSR sites only.
void rt_fpcr_rmode(uint64_t fpcr, uint64_t lr);
#define RT_FPCR_NOTE(c, lr) \
    do { if (__builtin_expect((c)->fpcr & (3ull << 22), 0)) rt_fpcr_rmode((c)->fpcr, lr); } while (0)

// ---- memory: guest addresses are host addresses
typedef uint16_t __attribute__((aligned(1), may_alias)) u16u;
typedef uint32_t __attribute__((aligned(1), may_alias)) u32u;
typedef uint64_t __attribute__((aligned(1), may_alias)) u64u;
typedef uint8_t __attribute__((may_alias)) u8a;

// Function-entry hook: one predictable branch per call while g_fnprof is 0. The generator emits it only in the
// functions of the patch table's `hook` lines (recomp/patches.py), or in every function for a table without any and
// with gen.py --fn-enter-all.
extern volatile int g_fnprof;
void fnprof_hit(uint64_t addr, uint64_t lr, uint64_t x0);
// Function hooks (runtime/fnhook.c): rt_fnhook may handle the call (returns 1: the guest function returns at once,
// with the registers the hook left). Asked only where a hook may be: g_fnhook_bits has one bit per instruction
// address (bit (a >> 2) & 7 of byte (a >> 5)), set for each hooked address.
extern uint8_t g_fnhook_bits[1 << 17];
int rt_fnhook(Cpu *c, uint64_t addr);
#define FN_HOOKBIT(a) ((g_fnhook_bits[((a) >> 5) & 0x1ffff] >> (((a) >> 2) & 7)) & 1)
#define FN_ENTER(a) do {                                                            \
        if (__builtin_expect(g_fnprof, 0)) fnprof_hit(a, c->x[30], c->x[0]);        \
        if (__builtin_expect(FN_HOOKBIT(a), 0) && rt_fnhook(c, a)) return;          \
    } while (0)

#define LD8(a)  (*(const u8a *)(uintptr_t)(a))
#define LD16(a) (*(const u16u *)(uintptr_t)(a))
#define LD32(a) (*(const u32u *)(uintptr_t)(a))
#define LD64(a) (*(const u64u *)(uintptr_t)(a))
#define ST8(a, v)  (*(u8a *)(uintptr_t)(a) = (uint8_t)(v))
#define ST16(a, v) (*(u16u *)(uintptr_t)(a) = (uint16_t)(v))
#define ST32(a, v) (*(u32u *)(uintptr_t)(a) = (uint32_t)(v))
#define ST64(a, v) (*(u64u *)(uintptr_t)(a) = (uint64_t)(v))

// ---- exclusive monitor (emulated with compare-and-swap and reservation counters)
// A store exclusive must fail when another core wrote the location since the load exclusive, even if the value came
// back (A -> B -> A): lock-free lists pop and push their heads with exclusive pairs, and a compare-and-swap of the old
// value alone then puts a node that is in use back on the list (Pokémon Legends: Z-A's job queues lost jobs and every
// worker waited). Each 64-byte line hashes to a counter in rt_excl_ctr (runtime/kernel.c) that every successful store
// exclusive bumps; the load exclusive takes the counter before the value, and the store exclusive fails when it has
// moved. The lifter emits no LSE atomics for Z-A or TotK, so exclusive pairs are the only writers that count; plain
// stores do not (as the guest's lists change their heads with exclusive pairs only). A residual window remains between
// the counter check and the compare-and-swap of one store exclusive, two orders of magnitude shorter than the old one,
// which spanned the whole load-to-store sequence.
#define RT_EXCL_BUCKETS 4096
extern uint64_t rt_excl_ctr[RT_EXCL_BUCKETS];
static inline uint64_t *excl_ctr(uint64_t a) { return &rt_excl_ctr[(a >> 6) & (RT_EXCL_BUCKETS - 1)]; }
static inline void excl_reserve(Cpu *c, uint64_t a) {
    c->excl_addr = a;
    c->excl_snap = __atomic_load_n(excl_ctr(a), __ATOMIC_SEQ_CST);
}
static inline int excl_still(const Cpu *c, uint64_t a) {
    return __atomic_load_n(excl_ctr(a), __ATOMIC_SEQ_CST) == c->excl_snap;
}
static inline void excl_bump(uint64_t a) { __atomic_fetch_add(excl_ctr(a), 1, __ATOMIC_SEQ_CST); }
// The check of the reservation counter and the compare-and-swap of a store exclusive must not be split by an
// asynchronous preemption (runtime/kernel.c ap_try): the interrupted core goes to a better thread for milliseconds, which
// can run X -> Y -> X on the location, and the resumed compare-and-swap then succeeds although the monitor was lost (the
// A-B-A that lost jobs). The window counts as a host call (the thread's second int, see host.h kern_host_depth; only
// while kern_host_track is set), which ap_try never interrupts.
extern int kern_host_track;
static inline int *excl_nopreempt_begin(Cpu *c) {
    if (!kern_host_track || !c->thread) return 0;
    int *d = (int *)c->thread + 1;
    __atomic_store_n(d, *d + 1, __ATOMIC_RELAXED);
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
    return d;
}
static inline void excl_nopreempt_end(int *d) {
    if (!d) return;
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
    __atomic_store_n(d, *d - 1, __ATOMIC_RELAXED);
}
#define EXCL(N, T)                                                                         \
    static inline uint64_t ldx##N(Cpu *c, uint64_t a) {                                    \
        excl_reserve(c, a);                                                                \
        T v = __atomic_load_n((T *)(uintptr_t)a, __ATOMIC_ACQUIRE);                        \
        c->excl_val = v;                                                                   \
        return v;                                                                          \
    }                                                                                      \
    static inline uint32_t stx##N(Cpu *c, uint64_t a, uint64_t v) {                        \
        if (c->excl_addr != a) return 1;                                                   \
        c->excl_addr = ~0ull;                                                              \
        int *nd = excl_nopreempt_begin(c);                                                 \
        uint32_t st = 1;                                                                   \
        if (excl_still(c, a)) {                                                            \
            T expected = (T)c->excl_val;                                                   \
            if (__atomic_compare_exchange_n((T *)(uintptr_t)a, &expected, (T)v, 0,        \
                                            __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {         \
                excl_bump(a);                                                              \
                st = 0;                                                                    \
            }                                                                              \
        }                                                                                  \
        excl_nopreempt_end(nd);                                                            \
        return st;                                                                         \
    }                                                                                      \
    static inline uint64_t lda##N(uint64_t a) {                                            \
        return __atomic_load_n((T *)(uintptr_t)a, __ATOMIC_ACQUIRE);                       \
    }                                                                                      \
    static inline void stl##N(uint64_t a, uint64_t v) {                                    \
        /* STLR followed by LDAR is ordered on ARM64 (RCsc), and Chase-Lev deques rely on it: the owner's pop stores  \
           bottom with STLR and then loads top with LDAR. A plain x86 release store is a mov that may sit in the    \
           store buffer past that load, so pop and steal both took the last job. SEQ_CST is an xchg here. */       \
        __atomic_store_n((T *)(uintptr_t)a, (T)v, __ATOMIC_SEQ_CST);                       \
    }
EXCL(8, uint8_t)
EXCL(16, uint16_t)
EXCL(32, uint32_t)
EXCL(64, uint64_t)

// Exclusive pair of two X registers: one 16-byte-aligned 128-bit access (cmpxchg16b; x86-64-v2 has CX16).
// A pair of two W registers is a 64-bit exclusive and uses ldx64/stx64.
static inline __uint128_t ldxp128(Cpu *c, uint64_t a) {
    excl_reserve(c, a);
    __uint128_t v = __atomic_load_n((__uint128_t *)(uintptr_t)a, __ATOMIC_ACQUIRE);
    c->excl_val = (uint64_t)v;
    c->excl_val_hi = (uint64_t)(v >> 64);
    return v;
}
static inline uint32_t stxp128(Cpu *c, uint64_t a, uint64_t lo, uint64_t hi) {
    if (c->excl_addr != a) return 1;
    c->excl_addr = ~0ull;
    int *nd = excl_nopreempt_begin(c);
    uint32_t st = 1;
    if (excl_still(c, a)) {
        __uint128_t expected = ((__uint128_t)c->excl_val_hi << 64) | c->excl_val;
        __uint128_t v = ((__uint128_t)hi << 64) | lo;
        if (__atomic_compare_exchange_n((__uint128_t *)(uintptr_t)a, &expected, v, 0, __ATOMIC_SEQ_CST,
                                        __ATOMIC_SEQ_CST)) {
            excl_bump(a);
            st = 0;
        }
    }
    excl_nopreempt_end(nd);
    return st;
}

// ---- LSE atomics (ARMv8.1; the A57 lacks them, the SDK carries them behind a CPU feature check).
// Add, clear, xor, set and swap map to __atomic builtins in the lifter; min/max need a CAS loop. Return the old value.
#define ATOMIC_MINMAX(N, T, S)                                                             \
    static inline T atomic_smax##N(uint64_t a, T v) {                                      \
        T o = __atomic_load_n((T *)(uintptr_t)a, __ATOMIC_RELAXED);                        \
        while (!__atomic_compare_exchange_n((T *)(uintptr_t)a, &o, (S)o > (S)v ? o : v, 1, \
                                            __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {}        \
        return o;                                                                          \
    }                                                                                      \
    static inline T atomic_smin##N(uint64_t a, T v) {                                      \
        T o = __atomic_load_n((T *)(uintptr_t)a, __ATOMIC_RELAXED);                        \
        while (!__atomic_compare_exchange_n((T *)(uintptr_t)a, &o, (S)o < (S)v ? o : v, 1, \
                                            __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {}        \
        return o;                                                                          \
    }                                                                                      \
    static inline T atomic_umax##N(uint64_t a, T v) {                                      \
        T o = __atomic_load_n((T *)(uintptr_t)a, __ATOMIC_RELAXED);                        \
        while (!__atomic_compare_exchange_n((T *)(uintptr_t)a, &o, o > v ? o : v, 1,       \
                                            __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {}        \
        return o;                                                                          \
    }                                                                                      \
    static inline T atomic_umin##N(uint64_t a, T v) {                                      \
        T o = __atomic_load_n((T *)(uintptr_t)a, __ATOMIC_RELAXED);                        \
        while (!__atomic_compare_exchange_n((T *)(uintptr_t)a, &o, o < v ? o : v, 1,       \
                                            __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {}        \
        return o;                                                                          \
    }
ATOMIC_MINMAX(8, uint8_t, int8_t)
ATOMIC_MINMAX(16, uint16_t, int16_t)
ATOMIC_MINMAX(32, uint32_t, int32_t)
ATOMIC_MINMAX(64, uint64_t, int64_t)

// ---- flags (packed NZCV in bits 31..28)
#define FLAG_N(c) (((c)->nzcv >> 31) & 1)
#define FLAG_Z(c) (((c)->nzcv >> 30) & 1)
#define FLAG_C(c) (((c)->nzcv >> 29) & 1)
#define FLAG_V(c) (((c)->nzcv >> 28) & 1)
#define COND_EQ(c) (FLAG_Z(c))
#define COND_NE(c) (!FLAG_Z(c))
#define COND_CS(c) (FLAG_C(c))
#define COND_CC(c) (!FLAG_C(c))
#define COND_MI(c) (FLAG_N(c))
#define COND_PL(c) (!FLAG_N(c))
#define COND_VS(c) (FLAG_V(c))
#define COND_VC(c) (!FLAG_V(c))
#define COND_HI(c) (FLAG_C(c) && !FLAG_Z(c))
#define COND_LS(c) (!(FLAG_C(c) && !FLAG_Z(c)))
#define COND_GE(c) (FLAG_N(c) == FLAG_V(c))
#define COND_LT(c) (FLAG_N(c) != FLAG_V(c))
#define COND_GT(c) (!FLAG_Z(c) && FLAG_N(c) == FLAG_V(c))
#define COND_LE(c) (!(!FLAG_Z(c) && FLAG_N(c) == FLAG_V(c)))

#define MKFLAGS(n, z, cy, v) \
    (((uint64_t)(n) << 31) | ((uint64_t)(z) << 30) | ((uint64_t)(cy) << 29) | ((uint64_t)(v) << 28))

static inline uint64_t adds64(Cpu *c, uint64_t a, uint64_t b) {
    uint64_t r = a + b;
    c->nzcv = MKFLAGS(r >> 63, r == 0, r < a, ((a ^ r) & (b ^ r)) >> 63);
    return r;
}
static inline uint64_t subs64(Cpu *c, uint64_t a, uint64_t b) {
    uint64_t r = a - b;
    c->nzcv = MKFLAGS(r >> 63, r == 0, a >= b, ((a ^ b) & (a ^ r)) >> 63);
    return r;
}
static inline uint32_t adds32(Cpu *c, uint32_t a, uint32_t b) {
    uint32_t r = a + b;
    c->nzcv = MKFLAGS(r >> 31, r == 0, r < a, ((a ^ r) & (b ^ r)) >> 31);
    return r;
}
static inline uint32_t subs32(Cpu *c, uint32_t a, uint32_t b) {
    uint32_t r = a - b;
    c->nzcv = MKFLAGS(r >> 31, r == 0, a >= b, ((a ^ b) & (a ^ r)) >> 31);
    return r;
}
static inline uint64_t logic64(Cpu *c, uint64_t r) { c->nzcv = MKFLAGS(r >> 63, r == 0, 0, 0); return r; }
static inline uint32_t logic32(Cpu *c, uint32_t r) { c->nzcv = MKFLAGS(r >> 31, r == 0, 0, 0); return r; }

#define ADC_IMPL(N, S)                                                                     \
    static inline uint##N##_t adc##N(Cpu *c, uint##N##_t a, uint##N##_t b) {               \
        return a + b + (uint##N##_t)FLAG_C(c);                                             \
    }                                                                                      \
    static inline uint##N##_t sbc##N(Cpu *c, uint##N##_t a, uint##N##_t b) {               \
        return a - b - 1 + (uint##N##_t)FLAG_C(c);                                         \
    }                                                                                      \
    static inline uint##N##_t adcs##N(Cpu *c, uint##N##_t a, uint##N##_t b) {              \
        uint##N##_t cin = FLAG_C(c), r = a + b + cin;                                      \
        int carry = cin ? r <= a : r < a;                                                  \
        c->nzcv = MKFLAGS(r >> (N - 1), r == 0, carry, ((a ^ r) & (b ^ r)) >> (N - 1));    \
        return r;                                                                          \
    }                                                                                      \
    static inline uint##N##_t sbcs##N(Cpu *c, uint##N##_t a, uint##N##_t b) {              \
        return adcs##N(c, a, (uint##N##_t)~b);                                             \
    }
ADC_IMPL(64, )
ADC_IMPL(32, )

// ---- function-local flags (recomp/flags.py)
// Generated functions keep NZCV in a local Flags F, never in c->nzcv. A definition of a known kind stores its
// operands (a - b, a + b, or a logic result in a); fc_<kind>(&F, CC_xx) computes a condition from them, so a compare
// and its branch become one host compare. F.nz holds the packed form for definitions only known packed (CCMP, FCMP,
// MSR, ADCS) and for readers that several kinds of definition reach. Every helper is always inlined with a constant
// condition, so F stays in registers and only the condition's own arithmetic remains.
typedef struct { uint64_t a, b, nz; } Flags;
enum { CC_EQ, CC_NE, CC_CS, CC_CC, CC_MI, CC_PL, CC_VS, CC_VC, CC_HI, CC_LS, CC_GE, CC_LT, CC_GT, CC_LE };
#define CPU_FL static inline __attribute__((always_inline))

CPU_FL int fl_cond(int cc, int n, int z, int cy, int v) {
    switch (cc) {
    case CC_EQ: return z;
    case CC_NE: return !z;
    case CC_CS: return cy;
    case CC_CC: return !cy;
    case CC_MI: return n;
    case CC_PL: return !n;
    case CC_VS: return v;
    case CC_VC: return !v;
    case CC_HI: return cy && !z;
    case CC_LS: return !cy || z;
    case CC_GE: return n == v;
    case CC_LT: return n != v;
    case CC_GT: return !z && n == v;
    default: return z || n != v;
    }
}

// Subtract (SUBS, CMP): conditions as host compares of the operands.
#define FL_SUB(N, U, S)                                                                    \
    CPU_FL U fsub##N(Flags *f, U a, U b) { f->a = a; f->b = b; return (U)(a - b); }            \
    CPU_FL int fc_sub##N(const Flags *f, int cc) {                                             \
        U a = (U)f->a, b = (U)f->b, r = (U)(a - b);                                        \
        switch (cc) {                                                                      \
        case CC_EQ: return a == b;                                                         \
        case CC_NE: return a != b;                                                         \
        case CC_CS: return a >= b;                                                         \
        case CC_CC: return a < b;                                                          \
        case CC_MI: return (S)r < 0;                                                       \
        case CC_PL: return (S)r >= 0;                                                      \
        case CC_VS: return (S)((a ^ b) & (a ^ r)) < 0;                                     \
        case CC_VC: return (S)((a ^ b) & (a ^ r)) >= 0;                                    \
        case CC_HI: return a > b;                                                          \
        case CC_LS: return a <= b;                                                         \
        case CC_GE: return (S)a >= (S)b;                                                   \
        case CC_LT: return (S)a < (S)b;                                                    \
        case CC_GT: return (S)a > (S)b;                                                    \
        default: return (S)a <= (S)b;                                                      \
        }                                                                                  \
    }                                                                                      \
    CPU_FL uint64_t nz_sub##N(U a, U b) {                                                      \
        U r = (U)(a - b);                                                                  \
        return MKFLAGS((S)r < 0, r == 0, a >= b, (S)((a ^ b) & (a ^ r)) < 0);              \
    }                                                                                      \
    CPU_FL uint64_t fnz_sub##N(const Flags *f) { return nz_sub##N((U)f->a, (U)f->b); }
FL_SUB(64, uint64_t, int64_t)
FL_SUB(32, uint32_t, int32_t)

// Add (ADDS, CMN) and logic results (ANDS, TST, BICS): conditions from N, Z, C, V.
#define FL_ADD(N, U, S)                                                                    \
    CPU_FL U fadd##N(Flags *f, U a, U b) { f->a = a; f->b = b; return (U)(a + b); }            \
    CPU_FL uint64_t nz_add##N(U a, U b) {                                                      \
        U r = (U)(a + b);                                                                  \
        return MKFLAGS((S)r < 0, r == 0, r < a, (S)((a ^ r) & (b ^ r)) < 0);               \
    }                                                                                      \
    CPU_FL int fc_add##N(const Flags *f, int cc) {                                             \
        U a = (U)f->a, b = (U)f->b, r = (U)(a + b);                                        \
        return fl_cond(cc, (S)r < 0, r == 0, r < a, (S)((a ^ r) & (b ^ r)) < 0);           \
    }                                                                                      \
    CPU_FL uint64_t fnz_add##N(const Flags *f) { return nz_add##N((U)f->a, (U)f->b); }         \
    CPU_FL U flogic##N(Flags *f, U r) { f->a = r; return r; }                                  \
    CPU_FL int fc_logic##N(const Flags *f, int cc) {                                           \
        U r = (U)f->a;                                                                     \
        return fl_cond(cc, (S)r < 0, r == 0, 0, 0);                                        \
    }                                                                                      \
    CPU_FL uint64_t fnz_logic##N(const Flags *f) { return MKFLAGS((S)f->a < 0, (U)f->a == 0, 0, 0); }
FL_ADD(64, uint64_t, int64_t)
FL_ADD(32, uint32_t, int32_t)

// Packed flags.
CPU_FL int fc_nz(const Flags *f, int cc) {
    return fl_cond(cc, f->nz >> 31 & 1, f->nz >> 30 & 1, f->nz >> 29 & 1, f->nz >> 28 & 1);
}
CPU_FL uint64_t fnz_nz(const Flags *f) { return f->nz; }

// ADC, SBC, ADCS, SBCS with the carry in from F.
#define FL_ADC(N, U)                                                                       \
    CPU_FL U adc##N##f(int cin, U a, U b) { return (U)(a + b + (U)cin); }                      \
    CPU_FL U sbc##N##f(int cin, U a, U b) { return (U)(a - b - 1 + (U)cin); }                  \
    CPU_FL U adcs##N##f(Flags *f, int cin, U a, U b) {                                         \
        U r = (U)(a + b + (U)cin);                                                         \
        int carry = cin ? r <= a : r < a;                                                  \
        f->nz = MKFLAGS(r >> (N - 1), r == 0, carry, ((a ^ r) & (b ^ r)) >> (N - 1));      \
        return r;                                                                          \
    }                                                                                      \
    CPU_FL U sbcs##N##f(Flags *f, int cin, U a, U b) { return adcs##N##f(f, cin, a, (U)~b); }
FL_ADC(64, uint64_t)
FL_ADC(32, uint32_t)
#undef CPU_FL

// ---- bit ops
#define ROR64(v, r) ((uint64_t)(v) >> ((r) & 63) | (uint64_t)(v) << ((64 - ((r) & 63)) & 63))
#define ROR32(v, r) ((uint32_t)(v) >> ((r) & 31) | (uint32_t)(v) << ((32 - ((r) & 31)) & 31))
static inline uint64_t clz64(uint64_t v) { return v ? __builtin_clzll(v) : 64; }
static inline uint32_t clz32(uint32_t v) { return v ? __builtin_clz(v) : 32; }
static inline uint64_t cls64(uint64_t v) { return clz64(v ^ (uint64_t)((int64_t)v >> 1)) - 1; }
static inline uint32_t cls32(uint32_t v) { return clz32(v ^ (uint32_t)((int32_t)v >> 1)) - 1; }
static inline uint64_t rbit64(uint64_t v) { return __builtin_bitreverse64(v); }
static inline uint32_t rbit32(uint32_t v) { return __builtin_bitreverse32(v); }
static inline uint32_t rev16_32(uint32_t v) { return ((v & 0x00ff00ffu) << 8) | ((v >> 8) & 0x00ff00ffu); }
static inline uint64_t rev16_64(uint64_t v) {
    return ((v & 0x00ff00ff00ff00ffull) << 8) | ((v >> 8) & 0x00ff00ff00ff00ffull);
}
static inline uint64_t rev32_64(uint64_t v) {
    return ((uint64_t)__builtin_bswap32((uint32_t)v)) | ((uint64_t)__builtin_bswap32((uint32_t)(v >> 32)) << 32);
}
static inline uint64_t udiv64(uint64_t a, uint64_t b) { return b ? a / b : 0; }
static inline uint32_t udiv32(uint32_t a, uint32_t b) { return b ? a / b : 0; }
static inline uint64_t sdiv64(uint64_t a, uint64_t b) {
    if (!b) return 0;
    if ((int64_t)a == INT64_MIN && (int64_t)b == -1) return a;
    return (uint64_t)((int64_t)a / (int64_t)b);
}
static inline uint32_t sdiv32(uint32_t a, uint32_t b) {
    if (!b) return 0;
    if ((int32_t)a == INT32_MIN && (int32_t)b == -1) return a;
    return (uint32_t)((int32_t)a / (int32_t)b);
}

// Portable FP/SIMD helpers for code lifted with --simd=c (default off AArch64; gen.py includes simd.h itself
// in that mode, so AArch64 hosts can build it too).
#if !defined(__cplusplus) && !defined(__aarch64__)
#include "simd.h"
#endif
