// Host versions of the sdk's C library functions: memcpy, memset, memmove, memcmp, strlen, strcmp, strncmp.
//
// Adapted from astral-chain-pc-recomp runtime/ov_libc.c @ 2452404 and c0c36bb (MIT, Copyright (c) 2026 Valiantsin
// Dzerakh, fork by captainj-sparrow). Its header: behaviour described from Longshot f3aef2a6 (GPL v3; no code taken).
// The compare, length, fill and copy kernels below are astral's; the modes, the check and the report are Lumen's.
//
// host_libc (TOTK_HOST_LIBC, cfg.c; read once at start):
//   0      default. Nothing changes: memset, memmove, memcmp, strlen, strcmp and strncmp run as the sdk's lifted code,
//          memcpy stays what it was in nvn_api_core.c (guest_read, then the C runtime's memmove).
//   1      the six run here: libc_init binds them with hostfn_add_override before ldr_load, so the loader puts their
//          host-function window addresses in every GOT slot (JUMP_SLOT, GLOB_DAT, ABS64) and each bound PLT stub
//          reaches them through RT_PLT_DIRECT's window branch (pltdirect.h), without rt_dispatch. memcpy takes the
//          small-copy path below too. The lift does not change.
//   check  the six are bound to checking wrappers: each call runs the sdk's lifted function (rt_call), whose result
//          and stores the game keeps, and the host function on the same input (into a scratch buffer for memset and
//          memmove, up to CHECK_MAX bytes); a difference is logged with the arguments and the caller. memcpy compares
//          its small-copy path with the C runtime's memmove the same way. Slower than 0; for finding a bad host
//          function on real game inputs, not for play. A count of calls, checks and mismatches every 1800 presents.
//   ab     in-launch A/B with TOTK_AB=<seconds> (perf.c rt_ab): at each block change libc_frame writes into the six
//          names' JUMP_SLOTs the host functions (B blocks) or the sdk's lifted ones (A blocks), and memcpy's small
//          path follows. A slot is one aligned 64-bit word: a thread loading it during the switch sees either value,
//          and RT_PLT_DIRECT handles both. GLOB_DAT and ABS64 words (function pointers) keep the host function in
//          both blocks.
// libc_loaded (boot.c, after ldr_load) logs, for each of the seven names, the sdk's definition and the number of
// JUMP_SLOTs that name it, whatever the mode: the first run's log answers whether the Z-A sdk exports them.
//
// Results, as the sdk's (tests/probes/libc_probe.c, --probe-libc, compares every byte and register with the lifted
// functions): memcpy, memmove and memset return the destination in x0, untouched; memcmp, strcmp and strncmp return
// the difference of the first unequal bytes as unsigned bytes, a 32-bit value zero-extended in x0 (the C runtime
// promises only the sign, so its memcmp and strcmp are not used); strlen counts to the NUL. The host functions write
// x0 and nothing else. strlen, strcmp and strncmp never load past the end of a page the bytes they need lie in.
//
// Sizes (astral's notes): up to 128 bytes, copies and fills are overlapping 16-, 8-, 4-byte or byte stores, every
// load of a copy done before its first store, so an overlapping copy needs no direction; above, the C runtime's
// memmove and memset. memcmp compares 64 bytes per step, then 16, then the last 16 overlapping. On Windows copies of
// 1 to 8 MiB go in 256 KiB pieces, each followed by a preemption point: ucrtbase's memmove switches to non-temporal
// stores between 1 and 1.75 MiB, and the game then reads the destination from memory.
//
// Astral's measurements (Astral Chain, Core Ultra 9 285H, four E-cores, in-launch A/B): the render thread's guest
// time per frame -2.5% +-1.7 and -3.0% +-1.9; memcmp alone was 1.5-1.9% of that thread. Hexveil's PokeZ-ARecomp
// (runtime/hle/libc.c) puts the same functions at about 3% of Z-A's CPU time, memcmp about 1.5% of the presenting
// thread in a busy overworld scene. Not measured in Lumen.
#include <immintrin.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "gfx.h"
#include "host.h"

static inline uint64_t ld64(const void *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static inline uint32_t ld32(const void *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline void st64(void *p, uint64_t v) { memcpy(p, &v, 8); }
static inline void st32(void *p, uint32_t v) { memcpy(p, &v, 4); }

// The difference of the first unequal bytes, unsigned, as the sdk returns it: a 32-bit value zero-extended in x0.
static inline uint64_t byte_diff(const uint8_t *a, const uint8_t *b, size_t i) { return (uint32_t)((uint32_t)a[i] - (uint32_t)b[i]); }

// ---- memcmp
static uint64_t libc_memcmp(const uint8_t *a, const uint8_t *b, size_t n) {
    if (n >= 16) {
        size_t i = 0;
        for (; i + 64 <= n; i += 64) {
            __m128i e0 = _mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)(a + i)), _mm_loadu_si128((const __m128i *)(b + i)));
            __m128i e1 = _mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)(a + i + 16)), _mm_loadu_si128((const __m128i *)(b + i + 16)));
            __m128i e2 = _mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)(a + i + 32)), _mm_loadu_si128((const __m128i *)(b + i + 32)));
            __m128i e3 = _mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)(a + i + 48)), _mm_loadu_si128((const __m128i *)(b + i + 48)));
            __m128i all = _mm_and_si128(_mm_and_si128(e0, e1), _mm_and_si128(e2, e3));
            if (_mm_movemask_epi8(all) != 0xffff) {
                uint64_t m = (uint64_t)(uint16_t)~_mm_movemask_epi8(e0) | (uint64_t)(uint16_t)~_mm_movemask_epi8(e1) << 16 |
                             (uint64_t)(uint16_t)~_mm_movemask_epi8(e2) << 32 | (uint64_t)(uint16_t)~_mm_movemask_epi8(e3) << 48;
                return byte_diff(a, b, i + (size_t)__builtin_ctzll(m));
            }
        }
        for (; i + 16 <= n; i += 16) {
            unsigned m = (uint16_t)~_mm_movemask_epi8(_mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)(a + i)),
                                                                   _mm_loadu_si128((const __m128i *)(b + i))));
            if (m) return byte_diff(a, b, i + (size_t)__builtin_ctz(m));
        }
        if (i < n) {   // the last 16 bytes, overlapping what was compared
            i = n - 16;
            unsigned m = (uint16_t)~_mm_movemask_epi8(_mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)(a + i)),
                                                                   _mm_loadu_si128((const __m128i *)(b + i))));
            if (m) return byte_diff(a, b, i + (size_t)__builtin_ctz(m));
        }
        return 0;
    }
    if (n >= 8) {
        uint64_t x = ld64(a) ^ ld64(b);
        if (x) return byte_diff(a, b, (size_t)__builtin_ctzll(x) >> 3);
        x = ld64(a + n - 8) ^ ld64(b + n - 8);
        return x ? byte_diff(a, b, n - 8 + ((size_t)__builtin_ctzll(x) >> 3)) : 0;
    }
    if (n >= 4) {
        uint32_t x = ld32(a) ^ ld32(b);
        if (x) return byte_diff(a, b, (size_t)__builtin_ctz(x) >> 3);
        x = ld32(a + n - 4) ^ ld32(b + n - 4);
        return x ? byte_diff(a, b, n - 4 + ((size_t)__builtin_ctz(x) >> 3)) : 0;
    }
    for (size_t i = 0; i < n; i++)
        if (a[i] != b[i]) return byte_diff(a, b, i);
    return 0;
}

// ---- strcmp / strncmp / strlen
// 16 bytes at a time while neither string is within 16 bytes of the end of its page, so a load never touches the next
// page, which may be unmapped; a byte at a time across the boundary.
#define NEAR_PAGE_END(p) (((uintptr_t)(p) & 4095) > 4096 - 16)
static uint64_t libc_strcmp(const uint8_t *a, const uint8_t *b) {
    if (a[0] != b[0] || !a[0]) return byte_diff(a, b, 0);
    size_t i = 1;
    for (;;) {
        if (NEAR_PAGE_END(a + i) || NEAR_PAGE_END(b + i)) {
            uint8_t x = a[i], y = b[i];
            if (x != y || !x) return byte_diff(a, b, i);
            i++;
            continue;
        }
        __m128i x = _mm_loadu_si128((const __m128i *)(a + i)), y = _mm_loadu_si128((const __m128i *)(b + i));
        // a byte that differs or is the end of a
        unsigned m = (uint16_t)~_mm_movemask_epi8(_mm_cmpeq_epi8(x, y)) | (unsigned)_mm_movemask_epi8(_mm_cmpeq_epi8(x, _mm_setzero_si128()));
        if (m) return byte_diff(a, b, i + (size_t)__builtin_ctz(m));
        i += 16;
    }
}

// Below 16 bytes to go the 16-byte load still runs (the page test allows it) and the bytes past n are masked off.
static uint64_t libc_strncmp(const uint8_t *a, const uint8_t *b, size_t n) {
    size_t i = 0;
    while (i < n) {
        if (NEAR_PAGE_END(a + i) || NEAR_PAGE_END(b + i)) {
            uint8_t x = a[i], y = b[i];
            if (x != y || !x) return byte_diff(a, b, i);
            i++;
            continue;
        }
        __m128i x = _mm_loadu_si128((const __m128i *)(a + i)), y = _mm_loadu_si128((const __m128i *)(b + i));
        unsigned m = (uint16_t)~_mm_movemask_epi8(_mm_cmpeq_epi8(x, y)) | (unsigned)_mm_movemask_epi8(_mm_cmpeq_epi8(x, _mm_setzero_si128()));
        if (n - i < 16) m &= (1u << (n - i)) - 1;
        if (m) return byte_diff(a, b, i + (size_t)__builtin_ctz(m));
        i += 16;
    }
    return 0;
}

// Aligned 16-byte loads never cross a page.
static uint64_t libc_strlen(const uint8_t *s) {
    const uint8_t *p = (const uint8_t *)((uintptr_t)s & ~(uintptr_t)15);
    unsigned m = (unsigned)_mm_movemask_epi8(_mm_cmpeq_epi8(_mm_load_si128((const __m128i *)p), _mm_setzero_si128()));
    m >>= (uintptr_t)s & 15;
    if (m) return (uint64_t)__builtin_ctz(m);
    for (;;) {
        p += 16;
        m = (unsigned)_mm_movemask_epi8(_mm_cmpeq_epi8(_mm_load_si128((const __m128i *)p), _mm_setzero_si128()));
        if (m) return (uint64_t)(p - s) + (uint64_t)__builtin_ctz(m);
    }
}

// ---- memset / memmove
// Up to 128 bytes: overlapping stores (and, for a copy, every load before the first store, so overlap is safe).
static inline void set_small(uint8_t *d, uint8_t v, size_t n) {
    if (n >= 16) {
        __m128i x = _mm_set1_epi8((char)v);
        if (n > 64) {
            _mm_storeu_si128((__m128i *)d, x), _mm_storeu_si128((__m128i *)(d + 16), x);
            _mm_storeu_si128((__m128i *)(d + 32), x), _mm_storeu_si128((__m128i *)(d + 48), x);
            d += n - 64, n = 64;
        }
        if (n > 32) {
            _mm_storeu_si128((__m128i *)d, x), _mm_storeu_si128((__m128i *)(d + 16), x);
            _mm_storeu_si128((__m128i *)(d + n - 32), x), _mm_storeu_si128((__m128i *)(d + n - 16), x);
        } else {
            _mm_storeu_si128((__m128i *)d, x), _mm_storeu_si128((__m128i *)(d + n - 16), x);
        }
    } else if (n >= 8) {
        uint64_t x = 0x0101010101010101ull * v;
        st64(d, x), st64(d + n - 8, x);
    } else if (n >= 4) {
        uint32_t x = 0x01010101u * v;
        st32(d, x), st32(d + n - 4, x);
    } else if (n) {
        d[0] = v, d[n - 1] = v, d[n >> 1] = v;
    }
}

static inline void move_small(uint8_t *d, const uint8_t *s, size_t n) {
    if (n > 64) {   // 65..128
        __m128i a = _mm_loadu_si128((const __m128i *)s), b = _mm_loadu_si128((const __m128i *)(s + 16));
        __m128i e = _mm_loadu_si128((const __m128i *)(s + 32)), f = _mm_loadu_si128((const __m128i *)(s + 48));
        __m128i g = _mm_loadu_si128((const __m128i *)(s + n - 64)), h = _mm_loadu_si128((const __m128i *)(s + n - 48));
        __m128i i = _mm_loadu_si128((const __m128i *)(s + n - 32)), j = _mm_loadu_si128((const __m128i *)(s + n - 16));
        _mm_storeu_si128((__m128i *)d, a), _mm_storeu_si128((__m128i *)(d + 16), b);
        _mm_storeu_si128((__m128i *)(d + 32), e), _mm_storeu_si128((__m128i *)(d + 48), f);
        _mm_storeu_si128((__m128i *)(d + n - 64), g), _mm_storeu_si128((__m128i *)(d + n - 48), h);
        _mm_storeu_si128((__m128i *)(d + n - 32), i), _mm_storeu_si128((__m128i *)(d + n - 16), j);
    } else if (n > 32) {
        __m128i a = _mm_loadu_si128((const __m128i *)s), b = _mm_loadu_si128((const __m128i *)(s + 16));
        __m128i i = _mm_loadu_si128((const __m128i *)(s + n - 32)), j = _mm_loadu_si128((const __m128i *)(s + n - 16));
        _mm_storeu_si128((__m128i *)d, a), _mm_storeu_si128((__m128i *)(d + 16), b);
        _mm_storeu_si128((__m128i *)(d + n - 32), i), _mm_storeu_si128((__m128i *)(d + n - 16), j);
    } else if (n >= 16) {
        __m128i a = _mm_loadu_si128((const __m128i *)s), j = _mm_loadu_si128((const __m128i *)(s + n - 16));
        _mm_storeu_si128((__m128i *)d, a), _mm_storeu_si128((__m128i *)(d + n - 16), j);
    } else if (n >= 8) {
        uint64_t a = ld64(s), b = ld64(s + n - 8);
        st64(d, a), st64(d + n - 8, b);
    } else if (n >= 4) {
        uint32_t a = ld32(s), b = ld32(s + n - 4);
        st32(d, a), st32(d + n - 4, b);
    } else if (n) {
        uint8_t a = s[0], b = s[n >> 1], c = s[n - 1];
        d[0] = a, d[n >> 1] = b, d[n - 1] = c;
    }
}

// ---- large blocks
#ifdef _WIN32   // pieces, against ucrtbase's early switch to non-temporal stores ("Large blocks" above)
#define PIECE (256u << 10)
#define PIECES_FROM (1u << 20)
#define PIECES_TO (8u << 20)

static inline void preempt_point(Cpu *c) {
    if (c->thread && kern_preempt_pending(c->thread)) kern_checkpoint();
}

static void move_large(Cpu *c, uint8_t *d, const uint8_t *s, size_t n) {
    if (n <= PIECES_FROM || n > PIECES_TO) {
        memmove(d, s, n);
        return;
    }
    if (d <= s || d >= s + n) {   // forward: a piece never overwrites source bytes a later piece reads
        for (size_t o = 0; o < n; o += PIECE) {
            memmove(d + o, s + o, n - o < PIECE ? n - o : PIECE);
            preempt_point(c);
        }
    } else {                      // the destination overlaps the end of the source: from the end
        for (size_t e = n; e;) {
            size_t k = e < PIECE ? e : PIECE;
            e -= k;
            memmove(d + e, s + e, k);
            preempt_point(c);
        }
    }
}
#else
static inline void move_large(Cpu *c, uint8_t *d, const uint8_t *s, size_t n) {
    (void)c;
    memmove(d, s, n);
}
#endif


// ---- modes
enum { M_OFF, M_ON, M_CHECK, M_AB };
static int mode;   // host_libc, set once by libc_init before guest threads start
static int fast;   // memcpy's small-copy path and pieces: M_ON, M_CHECK's scratch side, M_AB's B blocks

enum { F_MEMCPY, F_MEMSET, F_MEMMOVE, F_MEMCMP, F_STRLEN, F_STRCMP, F_STRNCMP, F_N };
static const char *const names[F_N] = {"memcpy", "memset", "memmove", "memcmp", "strlen", "strcmp", "strncmp"};
static uint64_t guest[F_N];   // the sdk's definition (ldr_symbol), set by libc_loaded

// ---- the host functions (AAPCS64: x0-x2 in, x0 out; nothing else written: x0 already holds the destination for the
// copies and the fill)
static void copy_host(Cpu *c, uint8_t *d, const uint8_t *s, uint64_t n) {
    if (n <= 128) move_small(d, s, n);
    else move_large(c, d, s, n);
}

static void check_copy(Cpu *c, int f, uint64_t dst, uint64_t src, uint64_t n);
static void check_copy_end(int f, uint64_t lr, uint64_t dst, uint64_t src, uint64_t n);

// memcpy, a linked override in every mode (it was nvn_api_core.c's): a copy of pool storage the GPU rendered into
// must copy what the GPU wrote (TotK moves its generated grass maps between pools with memcpy), so copies of 1 KiB
// or more first ask the back end for those bytes (gfx guest_read). With host_libc = 0 the copy is memmove, as before.
// memmove is the same function: the sdk's memmove hands its non-overlapping copies to memcpy through its PLT, so it
// keeps the guest_read too.
static void ov_memcpy(Cpu *c) {
    uint64_t dst = c->x[0], src = c->x[1], n = c->x[2];
    if (n >= 1024) gfx_backend()->guest_read(src, n);
    if (__builtin_expect(mode == M_CHECK, 0)) {
        check_copy(c, F_MEMCPY, dst, src, n);
        memmove((void *)(uintptr_t)dst, (const void *)(uintptr_t)src, n);
        check_copy_end(F_MEMCPY, c->x[30], dst, src, n);
    } else if (__atomic_load_n(&fast, __ATOMIC_RELAXED)) {
        copy_host(c, (uint8_t *)(uintptr_t)dst, (const uint8_t *)(uintptr_t)src, n);
    } else {
        memmove((void *)(uintptr_t)dst, (const void *)(uintptr_t)src, n);
    }
}
HOST_OVERRIDE("memcpy", ov_memcpy);

static void host_memset(Cpu *c) {
    uint8_t *d = (uint8_t *)(uintptr_t)c->x[0];
    uint8_t v = (uint8_t)c->x[1];
    size_t n = c->x[2];
    if (n <= 128) set_small(d, v, n);
    else memset(d, v, n);
}

static void ov_memmove(Cpu *c) {
    uint64_t src = c->x[1], n = c->x[2];
    if (n >= 1024) gfx_backend()->guest_read(src, n);
    copy_host(c, (uint8_t *)(uintptr_t)c->x[0], (const uint8_t *)(uintptr_t)src, n);
}

static void ov_memcmp(Cpu *c) { c->x[0] = libc_memcmp((const uint8_t *)(uintptr_t)c->x[0], (const uint8_t *)(uintptr_t)c->x[1], c->x[2]); }
static void ov_strlen(Cpu *c) { c->x[0] = libc_strlen((const uint8_t *)(uintptr_t)c->x[0]); }
static void ov_strcmp(Cpu *c) { c->x[0] = libc_strcmp((const uint8_t *)(uintptr_t)c->x[0], (const uint8_t *)(uintptr_t)c->x[1]); }
static void ov_strncmp(Cpu *c) { c->x[0] = libc_strncmp((const uint8_t *)(uintptr_t)c->x[0], (const uint8_t *)(uintptr_t)c->x[1], c->x[2]); }

// ---- check mode
// The sdk's function does the call (its result and stores are what the game sees, as with host_libc = 0); the host
// function runs on the same input first, a copy or fill into a per-thread scratch buffer. rt_call clobbers what the
// lifted function clobbers, as the lifted call would. A string or block another thread changes between the two runs
// shows as a false mismatch; the log line then names a caller that shares the memory.
#define CHECK_MAX 4096u
#define LOG_MAX 8   // mismatch lines per function
static uint64_t n_calls[F_N], n_checked[F_N], n_bad[F_N];
static int n_logged[F_N];
// One buffer per function: the sdk's memmove calls memcpy, whose check runs inside memmove's.
static __thread uint8_t scratch[F_N][CHECK_MAX];

__attribute__((noinline, cold)) static void mismatch(int f, uint64_t lr, uint64_t a, uint64_t b, uint64_t n,
                                                     uint64_t lifted, uint64_t host, const char *what) {
    __atomic_fetch_add(&n_bad[f], 1, __ATOMIC_RELAXED);
    if (__atomic_fetch_add(&n_logged[f], 1, __ATOMIC_RELAXED) >= LOG_MAX) return;
    char from[96];
    rt_log("libc check: %s(%#llx, %#llx, %llu) from %s: %s (lifted %#llx, host %#llx)", names[f], (unsigned long long)a,
           (unsigned long long)b, (unsigned long long)n, ldr_describe(lr - 4, from, sizeof from), what,
           (unsigned long long)lifted, (unsigned long long)host);
}

static void count(int f, int checked) {
    __atomic_fetch_add(&n_calls[f], 1, __ATOMIC_RELAXED);
    if (checked) __atomic_fetch_add(&n_checked[f], 1, __ATOMIC_RELAXED);
}

// memcpy and memmove: the host copy of src into scratch, before the real copy can overwrite an overlapping src; the
// caller then makes the real copy, and check_copy_end compares.
static void check_copy(Cpu *c, int f, uint64_t dst, uint64_t src, uint64_t n) {
    (void)dst;
    count(f, n <= CHECK_MAX);
    if (n > CHECK_MAX) return;
    copy_host(c, scratch[f], (const uint8_t *)(uintptr_t)src, n);
}
static void check_copy_end(int f, uint64_t lr, uint64_t dst, uint64_t src, uint64_t n) {
    if (n <= CHECK_MAX && memcmp(scratch[f], (const void *)(uintptr_t)dst, n))
        mismatch(f, lr, dst, src, n, 0, 0, "the copied bytes differ");
}

static void chk_memmove(Cpu *c) {
    uint64_t lr = c->x[30], dst = c->x[0], src = c->x[1], n = c->x[2];
    check_copy(c, F_MEMMOVE, dst, src, n);
    uint64_t r = guest[F_MEMMOVE] ? rt_call(c, guest[F_MEMMOVE], 3, dst, src, n) : (ov_memmove(c), dst);
    if (r != dst) mismatch(F_MEMMOVE, lr, dst, src, n, r, dst, "x0 is not the destination");
    check_copy_end(F_MEMMOVE, lr, dst, src, n);
}

static void chk_memset(Cpu *c) {
    uint64_t lr = c->x[30], dst = c->x[0], v = c->x[1], n = c->x[2];
    count(F_MEMSET, n <= CHECK_MAX);
    if (n <= CHECK_MAX) {
        Cpu h = *c;
        h.x[0] = (uint64_t)(uintptr_t)scratch[F_MEMSET];
        host_memset(&h);
    }
    uint64_t r = guest[F_MEMSET] ? rt_call(c, guest[F_MEMSET], 3, dst, v, n) : (host_memset(c), dst);
    if (r != dst) mismatch(F_MEMSET, lr, dst, v, n, r, dst, "x0 is not the destination");
    if (n <= CHECK_MAX && memcmp(scratch[F_MEMSET], (const void *)(uintptr_t)dst, n))
        mismatch(F_MEMSET, lr, dst, v, n, 0, 0, "the filled bytes differ");
}

// memcmp, strlen, strcmp, strncmp: only loads, so both run on the game's own memory.
static void chk_pure(Cpu *c, int f, GuestFn host) {
    uint64_t lr = c->x[30], a = c->x[0], b = c->x[1], n = c->x[2];
    Cpu h = *c;
    host(&h);
    count(f, 1);
    uint64_t r = guest[f] ? rt_call(c, guest[f], 3, a, b, n) : h.x[0];
    if (r != h.x[0]) mismatch(f, lr, a, b, n, r, h.x[0], "results differ");
}
static void chk_memcmp(Cpu *c) { chk_pure(c, F_MEMCMP, ov_memcmp); }
static void chk_strlen(Cpu *c) { chk_pure(c, F_STRLEN, ov_strlen); }
static void chk_strcmp(Cpu *c) { chk_pure(c, F_STRCMP, ov_strcmp); }
static void chk_strncmp(Cpu *c) { chk_pure(c, F_STRNCMP, ov_strncmp); }

// ---- binding
// The six names bound by libc_init (memcpy is a linked HOST_OVERRIDE in every mode).
static const struct { int f; GuestFn host, check; } bound[] = {
    {F_MEMSET, host_memset, chk_memset}, {F_MEMMOVE, ov_memmove, chk_memmove}, {F_MEMCMP, ov_memcmp, chk_memcmp},
    {F_STRLEN, ov_strlen, chk_strlen},    {F_STRCMP, ov_strcmp, chk_strcmp},    {F_STRNCMP, ov_strncmp, chk_strncmp},
};
#define NBOUND (sizeof bound / sizeof *bound)

void libc_bind_all(void) {
    for (size_t i = 0; i < NBOUND; i++) hostfn_add_override(names[bound[i].f], bound[i].host);
    __atomic_store_n(&fast, 1, __ATOMIC_RELAXED);
}

void libc_init(void) {
    const char *v = cfg_value("TOTK_HOST_LIBC");
    mode = !strcmp(v, "1") ? M_ON : !strcmp(v, "check") ? M_CHECK : !strcmp(v, "ab") ? M_AB : M_OFF;
    if (strcmp(v, "0") && mode == M_OFF) rt_log("libc: host_libc = %s is not 0, 1, check or ab; taken as 0", v);
    if (mode == M_OFF) return;
    for (size_t i = 0; i < NBOUND; i++)
        hostfn_add_override(names[bound[i].f], mode == M_CHECK ? bound[i].check : bound[i].host);
    if (mode == M_ON) __atomic_store_n(&fast, 1, __ATOMIC_RELAXED);
}

void libc_loaded(void) {
    char line[512];
    int o = 0;
    for (int f = 0; f < F_N; f++) {
        guest[f] = ldr_symbol(names[f]);
        char at[96];
        o += snprintf(line + o, sizeof line - (size_t)o, "%s%s %s, %d JUMP_SLOT", f ? "; " : "", names[f],
                      guest[f] ? ldr_describe(guest[f], at, sizeof at) : "not exported",
                      ldr_jump_slots(names[f], NULL, 0));
        if (o >= (int)sizeof line) o = (int)sizeof line - 1;
    }
    static const char *const what[] = {"the sdk's lifted code (host_libc = 0)", "host code (host_libc = 1)",
                                       "the sdk's lifted code, checked against host code (host_libc = check)",
                                       "host code in TOTK_AB's B blocks (host_libc = ab)"};
    rt_log("libc: memset, memmove, memcmp, strlen, strcmp and strncmp run as %s; %s", what[mode], line);
    if (mode == M_AB && !cfg_get("TOTK_AB")) rt_log("libc: host_libc = ab without TOTK_AB: the A side throughout");
}

GuestFn libc_host_fn(const char *name) {
    if (!strcmp(name, "memcpy")) return ov_memcpy;
    for (size_t i = 0; i < NBOUND; i++)
        if (!strcmp(names[bound[i].f], name)) return bound[i].host;
    return NULL;
}

// ---- every present (perf.c perf_present): host_libc = ab's switch, host_libc = check's counts
#define MAX_SLOTS 16
static int ab_side = -1, ab_n;
static struct { uint64_t slot, host, guest; } ab_slot[NBOUND * MAX_SLOTS];

static void ab_frame(void) {
    if (ab_side < 0) {   // the first present: the slots and both of their values
        for (size_t i = 0; i < NBOUND; i++) {
            int f = bound[i].f;
            uint64_t s[MAX_SLOTS];
            int n = ldr_jump_slots(names[f], s, MAX_SLOTS);
            if (n > MAX_SLOTS) rt_log("libc: %s has %d JUMP_SLOTs, A/B switches the first %d", names[f], n, MAX_SLOTS), n = MAX_SLOTS;
            for (int k = 0; k < n && guest[f]; k++) {
                uint64_t host = __atomic_load_n((uint64_t *)(uintptr_t)s[k], __ATOMIC_RELAXED);
                if (host - RT_HOSTFN_BASE >= RT_HOSTFN_SIZE) continue;   // not the override's window slot
                ab_slot[ab_n].slot = s[k], ab_slot[ab_n].host = host, ab_slot[ab_n].guest = guest[f];
                ab_n++;
            }
        }
        rt_log("libc: in-launch A/B over %d GOT slots: the sdk's functions in A blocks, the host's in B blocks", ab_n);
    }
    int side = rt_ab();
    if (side == ab_side) return;
    ab_side = side;
    for (int i = 0; i < ab_n; i++)
        __atomic_store_n((uint64_t *)(uintptr_t)ab_slot[i].slot, side ? ab_slot[i].host : ab_slot[i].guest, __ATOMIC_RELAXED);
    __atomic_store_n(&fast, side, __ATOMIC_RELAXED);
}

static void check_report(void) {
    char line[512];
    int o = 0;
    for (int f = 0; f < F_N; f++) {
        o += snprintf(line + o, sizeof line - (size_t)o, "%s%s %llu/%llu/%llu", f ? ", " : "", names[f],
                      (unsigned long long)__atomic_load_n(&n_calls[f], __ATOMIC_RELAXED),
                      (unsigned long long)__atomic_load_n(&n_checked[f], __ATOMIC_RELAXED),
                      (unsigned long long)__atomic_load_n(&n_bad[f], __ATOMIC_RELAXED));
        if (o >= (int)sizeof line) o = (int)sizeof line - 1;
    }
    rt_log("libc check: calls/checked/mismatches %s", line);
}

void libc_frame(uint64_t frame) {
    if (__builtin_expect(mode == M_AB, 0)) ab_frame();
    else if (__builtin_expect(mode == M_CHECK, 0) && frame % 1800 == 0) check_report();
}
