// PARITY old=runtime/trpfd_merge.c,runtime/sha256.c rename=trpfd_hash,trpfd_merge,sha256_init,sha256_update,sha256_final,sha256 lib=lumen_rt
// The game's file table and SHA-256: the C functions against the Rust ones on tables built here, whole and damaged.
// Usage: tables_parity [rounds] [seed]
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sha256.h"
#include "trpfd_merge.h"

uint64_t old_trpfd_hash(const char *path);
const char *old_trpfd_merge(const uint8_t *in, size_t n, const uint64_t *hashes, size_t nh, uint8_t **out,
                            size_t *removed, size_t *absent);
void old_sha256_init(Sha256 *s);
void old_sha256_update(Sha256 *s, const void *data, size_t n);
void old_sha256_final(Sha256 *s, uint8_t out[32]);
void old_sha256(const void *data, size_t n, uint8_t out[32]);

static uint64_t state;
static uint32_t rnd(uint32_t n) {   // 0 .. n - 1
    state ^= state << 13, state ^= state >> 7, state ^= state << 17;
    return n ? (uint32_t)((state * 0x2545F4914F6CDD1Dull) >> 33) % n : 0;
}
static uint64_t rnd64(void) { return (uint64_t)rnd(1u << 30) << 34 ^ (uint64_t)rnd(1u << 30) << 12 ^ rnd(1u << 30); }

static void fail(const char *what, long round) {
    printf("FAIL %s in round %ld\n", what, round);
    exit(1);
}

static void w16(uint8_t *p, unsigned v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8); }
static void w32(uint8_t *p, uint32_t v) { w16(p, v & 0xffff), w16(p + 2, v >> 16); }
static int by_value(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

enum { MAX_N = 300, SIZE = 64 + MAX_N * 12 + 64 };

// Root table at 16, its vtable at 4, list 0 (hashes) and list 2 (offsets) behind it, in either order.
static size_t table(uint8_t *b, uint64_t *listed, size_t *count) {
    size_t n = *count = rnd(8) ? rnd(40) : rnd(MAX_N);
    memset(b, 0, SIZE);
    w32(b, 16), w16(b + 4, 10), w16(b + 6, 12), w16(b + 8, 4), w16(b + 12, 8), w32(b + 16, 12);
    size_t first = 28 + 4 * rnd(4), h, f;
    if (rnd(2)) h = first, f = h + 4 + 8 * n;
    else f = first, h = f + 4 + 4 * n;
    size_t end = 8 + (h > f ? h + 8 * n : f + 4 * n) + rnd(20);
    w32(b + 20, (uint32_t)(h - 20)), w32(b + 24, (uint32_t)(f - 24));
    w32(b + h, (uint32_t)n), w32(b + f, (uint32_t)n);
    for (size_t i = 0; i < n; i++) {
        listed[i] = rnd(20) || !i ? rnd64() : listed[i - 1];   // now and then a hash twice
        memcpy(b + h + 4 + 8 * i, &listed[i], 8);
        w32(b + f + 4 + 4 * i, rnd(100) ? rnd(100000) : 0xFFFFFFF0u + rnd(16));
    }
    return end;
}

int main(int argc, char **argv) {
    long rounds = argc > 1 ? atol(argv[1]) : 400000;
    state = (argc > 2 ? strtoull(argv[2], NULL, 0) : 1) * 0x9E3779B97F4A7C15ull + 1;
    long edited = 0, unchanged = 0, refused = 0, hashed = 0;
    static uint8_t b[SIZE], data[8192];
    uint64_t listed[MAX_N], take[80];
    for (size_t i = 0; i < sizeof data; i++) data[i] = (uint8_t)rnd(256);
    for (long r = 0; r < rounds; r++) {
        size_t count, n = table(b, listed, &count), nh = 0;
        for (uint32_t k = rnd(60); k; k--) take[nh++] = count && rnd(4) ? listed[rnd((uint32_t)count)] : rnd64();
        qsort(take, nh, 8, by_value);
        size_t u = 0;
        for (size_t k = 0; k < nh; k++)
            if (!u || take[u - 1] != take[k]) take[u++] = take[k];
        nh = u;
        if (rnd(3) == 0) {   // damage: the head decides whether it is a table, so most of it goes there
            for (uint32_t k = 1 + rnd(3); k; k--) {
                size_t at = rnd(3) ? rnd(40) : rnd((uint32_t)n);
                if (rnd(2)) b[at] = (uint8_t)rnd(256);
                else w32(b + at, rnd(2) ? 0xFFFFFFFFu - rnd(64) : rnd((uint32_t)n + 8));
            }
            if (!rnd(4)) n = rnd((uint32_t)n + 1);
        }
        uint8_t *exact = malloc(n ? n : 1);   // its own allocation, so that a sanitizer sees a read past the end
        memcpy(exact, b, n);
        uint8_t *oa, *ob;
        size_t ra, rb, aa, ab;
        const char *ea = old_trpfd_merge(exact, n, take, nh, &oa, &ra, &aa), *eb = trpfd_merge(exact, n, take, nh, &ob, &rb, &ab);
        if (!ea != !eb || (ea && strcmp(ea, eb)) || ra != rb || aa != ab || !oa != !ob) fail("trpfd_merge", r);
        if (oa && memcmp(oa, ob, n)) fail("trpfd_merge: the tables differ", r);
        ea ? refused++ : oa ? edited++ : unchanged++;
        free(oa), free(ob), free(exact);

        char path[64];
        size_t len = rnd(63);
        for (size_t i = 0; i < len; i++) path[i] = (char)(1 + rnd(255));
        path[len] = 0;
        if (old_trpfd_hash(path) != trpfd_hash(path)) fail("trpfd_hash", r);

        if (r % 8) continue;
        // the struct is shared: a hash begun by one side can be continued by the other
        uint8_t da[32], db[32], dc[32];
        size_t total = rnd(sizeof data), at = 0;
        Sha256 sa, sb;
        old_sha256_init(&sa), sha256_init(&sb);
        while (at < total) {
            size_t step = rnd(3) ? rnd(140) : rnd(3000);
            if (step > total - at) step = total - at;
            old_sha256_update(&sa, data + at, step), sha256_update(&sb, data + at, step);
            at += step;
            if (sa.bytes != sb.bytes || sa.used != sb.used || memcmp(sa.h, sb.h, sizeof sa.h) || memcmp(sa.buf, sb.buf, sa.used))
                fail("sha256 state", r);
            if (!rnd(4)) { Sha256 t = sa; sa = sb, sb = t; }
        }
        old_sha256_final(&sa, da), sha256_final(&sb, db), sha256(data, total, dc);
        if (memcmp(da, db, 32) || memcmp(da, dc, 32)) fail("sha256", r);
        hashed++;
    }
    printf("tables_parity: same; %ld tables edited, %ld without a listed hash, %ld refused; %ld messages hashed\n", edited,
           unchanged, refused, hashed);
    return edited && unchanged && refused ? 0 : 1;
}
