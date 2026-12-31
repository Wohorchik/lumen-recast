// PARITY old=runtime/restbl.c rename=restbl_parse,restbl_free,restbl_key,restbl_get,restbl_raise,restbl_merge,restbl_take,restbl_write,restbl_estimate,restbl_grow,restbl_sarc_each,restbl_pack_raise lib=lumen_rt
// The resource size table: the C functions against the Rust ones on tables and packs built here, whole and damaged.
//   restbl_parity [rounds] [seed]; exit 1 on the first difference.
//
// Two kinds of input are left out, because the C code's answer to them is not one to keep:
//   - sizes whose product with the type's factor does not fit 64 bits (a member that claims 2^52 bytes or more): the C
//     code wraps to a small entry, Rust gives the largest. estimate and grow are checked for that largest entry;
//   - a game pack with one name twice at different sizes: which one qsort and bsearch find is up to the C library.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "restbl.h"

Restbl *old_restbl_parse(const uint8_t *data, size_t n);
void old_restbl_free(Restbl *t);
const char *old_restbl_key(const char *path, char *buf, size_t n);
int old_restbl_get(const Restbl *t, const char *key, uint32_t *size);
int old_restbl_raise(Restbl *t, const char *key, uint32_t size);
int old_restbl_merge(Restbl *t, const Restbl *base, const Restbl *shipped);
int old_restbl_take(Restbl *t, const Restbl *from, const char *const *keys, size_t n);
uint8_t *old_restbl_write(const Restbl *t, size_t *n);
uint32_t old_restbl_estimate(const char *key, uint64_t size);
uint32_t old_restbl_grow(const char *key, uint32_t entry, uint64_t old, uint64_t new_size, int scaled);
int old_restbl_sarc_each(const uint8_t *p, size_t n, RestblMember *each, void *ctx);
int old_restbl_pack_raise(Restbl *t, const Restbl *base, const uint8_t *mod, size_t mod_n, const uint8_t *orig,
                          size_t orig_n, RestblNote *note, void *ctx);

static uint64_t seed, rs;
static long round_no;

static uint32_t rnd(void) {   // splitmix64
    uint64_t z = rs += 0x9E3779B97F4A7C15ull;
    z = (z ^ z >> 30) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ z >> 27) * 0x94D049BB133111EBull;
    return (uint32_t)(z >> 32);
}
static uint32_t below(uint32_t n) { return (uint32_t)((uint64_t)rnd() * n >> 32); }
static int one_in(uint32_t n) { return !below(n); }

static void fail(const char *what) {
    printf("restbl_parity: DIFFERENCE in %s: round %ld, seed %llu\n", what, round_no, (unsigned long long)seed);
    exit(1);
}
#define SAME(a, b, what) do { if ((a) != (b)) { \
    printf("C %lld, Rust %lld\n", (long long)(a), (long long)(b)); fail(what); } } while (0)

static void wr16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, uint32_t v) { wr16(p, v), wr16(p + 2, v >> 16); }
static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

static uint32_t crc32_of(const char *s) {
    uint32_t c = ~0u;
    for (; *s; s++) {
        c ^= (uint8_t)*s;
        for (int k = 0; k < 8; k++) c = c >> 1 ^ (0xEDB88320u & (0u - (c & 1)));
    }
    return ~c;
}

// Every type the table knows, some it does not, and names with odd dots, slashes and bytes that are not UTF-8.
static const char *const exts[] = {
    "bfres", "bkres", "bgyml", "asb", "bstar", "bphsc", "byml", "txtg", "pack", "bntx", "bphsh", "vsts", "ainb",
    "bphnm", "bars", "chunk", "bfevfl", "quad", "baev", "bcul", "crbin", "wbr", "bhtmp", "dpi", "cai", "png",
    "cutinfo", "blwp", "sarc", "tscb", "bfsha", "jpg", "beco", "bfarc", "blarc", "belnk", "genvb", "bnsh", "bslnk",
    "baatarc", "bagst", "bwav", "webm", "unknown", "", "bfre", "bfress", "BFRES", "zs", "mc", "\xff\xfe"};
#define N_EXTS (sizeof exts / sizeof *exts)

// A key or member name from a small world, so that tables and packs share many.
static void name_of(uint32_t id, char *out, size_t n) {
    static const char *const dirs[] = {"", "AI/", "Pack/Actor.v2/", "Component/\xc3\xa9/", "/", "a/b/c/d/"};
    static const char *const tails[] = {"", "", "", ".zs", ".mc", ".mc.zs"};
    snprintf(out, n, "%sN%u%s%s%s", dirs[id % 6], id / 7, id % 11 ? "." : "", exts[id * 31 % N_EXTS],
             tails[id / 5 % 6]);
    if (id == 3) out[0] = 0;
    if (id == 4) snprintf(out, n, ".zs");
    if (id == 5 && n > 1500) memset(out, 'x', 1200), snprintf(out + 1200, n - 1200, ".bfres.zs");
}

// ---- tables

typedef struct { uint8_t *p; size_t n; } Buf;

// By the size too: a round is then the same input whatever the C library's qsort does with equal hashes.
static int by_hash(const void *a, const void *b) {
    uint32_t x = rd32(a), y = rd32(b), xs = rd32((const uint8_t *)a + 4), ys = rd32((const uint8_t *)b + 4);
    return x != y ? (x < y ? -1 : 1) : xs != ys ? (xs < ys ? -1 : 1) : 0;
}

// Damages p in place or cuts it short; 0 when it left it whole.
static int damage(Buf *b, size_t head) {
    switch (below(8)) {
    case 0:
        for (uint32_t k = 1 + below(4); k && b->n; k--) b->p[below((uint32_t)b->n)] ^= (uint8_t)(1u << below(8));
        return 1;
    case 1:
        if (b->n) b->p[below((uint32_t)(b->n < head ? b->n : head))] = (uint8_t)rnd();
        return 1;
    case 2:   // the memory cut too, so that a sanitizer sees a read past the end
        b->n = below((uint32_t)b->n + 1);
        b->p = realloc(b->p, b->n ? b->n : 1);
        return 1;
    case 3: {
        static const uint32_t odd[] = {0, 1, 0x7fffffff, 0x80000000, 0xffffffff, 0x10000, 0x1ffffff};
        if (b->n >= 8) wr32(b->p + below((uint32_t)(b->n < head ? b->n : head) - 3), odd[below(7)]);
        return 1;
    }
    default: return 0;
    }
}

// Often one of a few, so that tables agree on some.
static uint32_t some_entry(void) { return one_in(10) ? rnd() : one_in(2) ? 1000 * below(5) : below(100000); }

static Buf table_file(uint32_t name_len) {
    uint32_t nh = one_in(4) ? below(3) : below(60), nn = one_in(3) ? 0 : below(12);
    Buf b = {0, 22 + (size_t)nh * 8 + (size_t)nn * (name_len + 4)};
    b.p = calloc(1, b.n);
    memcpy(b.p, "RESTBL", 6);
    wr32(b.p + 6, 1 + below(2)), wr32(b.p + 10, name_len), wr32(b.p + 14, nh), wr32(b.p + 18, nn);
    char name[2048];
    for (uint32_t i = 0; i < nh; i++) {
        name_of(below(120), name, sizeof name);
        char key[2048];
        old_restbl_key(name, key, sizeof key);
        wr32(b.p + 22 + i * 8, one_in(8) ? rnd() : crc32_of(key));
        wr32(b.p + 26 + i * 8, some_entry());
    }
    if (!one_in(6)) qsort(b.p + 22, nh, 8, by_hash);   // else unsorted: both probe it the same way
    for (uint32_t i = 0; i < nn; i++) {
        uint8_t *e = b.p + 22 + (size_t)nh * 8 + (size_t)i * (name_len + 4);
        name_of(below(120), name, sizeof name);
        char key[2048];
        old_restbl_key(name, key, sizeof key);
        size_t len = strlen(key);
        memcpy(e, key, len < name_len ? len : name_len);   // a long one fills the field without a NUL
        if (len + 2 < name_len && one_in(8)) e[len + 1] = 'z';   // bytes after the NUL are kept as they are
        wr32(e + name_len, some_entry());
    }
    return b;
}

typedef struct { Restbl *c, *r; } Pair;
static long tables_ok, tables_bad, packs_ok, packs_bad, packs_left, raised_n, sarc_ok, sarc_bad;

static void same_table(Pair t, const char *what) {
    size_t cn = 0, rn = 0;
    uint8_t *c = old_restbl_write(t.c, &cn), *r = restbl_write(t.r, &rn);
    SAME(cn, rn, what);
    if (!c || !r || memcmp(c, r, cn)) fail(what);
    free(c), free(r);
}

static Pair parse(Buf b) {
    Pair t = {old_restbl_parse(b.p, b.n), restbl_parse(b.p, b.n)};
    SAME(!t.c, !t.r, "restbl_parse");
    if (t.c) tables_ok++, same_table(t, "restbl_parse's table");
    else tables_bad++;
    return t;
}

static void drop(Pair t) { old_restbl_free(t.c), restbl_free(t.r); }

static uint32_t some_name_len(void) {
    static const uint32_t lens[] = {160, 160, 160, 160, 1, 4, 12, 20, 1300, 4096};
    return lens[below(10)];
}

static Pair table(uint32_t name_len, int whole) {
    Buf b = table_file(name_len);
    if (!whole) damage(&b, 22);
    Pair t = parse(b);
    free(b.p);
    return t;
}

static void tables(void) {
    uint32_t len = some_name_len();
    Pair t = table(len, 0), base = table(one_in(4) ? some_name_len() : len, 1);
    Pair shipped = table(one_in(4) ? some_name_len() : len, one_in(2));
    char names[4][2048];
    const char *keys[4];
    if (t.c && shipped.c) {
        SAME(old_restbl_merge(t.c, base.c, shipped.c), restbl_merge(t.r, base.r, shipped.r), "restbl_merge");
        same_table(t, "restbl_merge's table");
        for (int i = 0; i < 4; i++) {
            name_of(below(120), names[i], sizeof names[i]);
            keys[i] = names[i];
            char *end = strrchr(names[i], '.');
            if (end && one_in(2)) *end = 0;
        }
        SAME(old_restbl_take(t.c, shipped.c, keys, 4), restbl_take(t.r, shipped.r, keys, 4), "restbl_take");
        same_table(t, "restbl_take's table");
    }
    for (int i = 0; t.c && i < 24; i++) {
        char name[2048], ck[2048], rk[2048];
        name_of(below(140), name, sizeof name);
        size_t room = one_in(4) ? 1 + below(20) : sizeof ck;
        old_restbl_key(name, ck, room);
        if (restbl_key(name, rk, room) != rk || strcmp(ck, rk)) fail("restbl_key");
        uint32_t cv = 7, rv = 7, size = one_in(8) ? rnd() : below(200000);
        SAME(old_restbl_get(t.c, ck, &cv), restbl_get(t.r, ck, &rv), "restbl_get");
        SAME(cv, rv, "restbl_get's size");
        SAME(old_restbl_raise(t.c, ck, size), restbl_raise(t.r, ck, size), "restbl_raise");
    }
    if (t.c) same_table(t, "restbl_raise's table");
    drop(t), drop(base), drop(shipped);
}

// ---- estimates

static uint64_t some_size(void) {
    static const uint64_t edge[] = {0, 1, 4095, 4096, 0xfffff000, 0xffffffff, 0x100000000ull, 1ull << 52, 1ull << 61,
                                    ~0ull, ~0ull / 1000, ~0ull / 3850, ~0ull / 1500};
    uint64_t v = (uint64_t)rnd() << 32 | rnd();
    if (one_in(3)) return edge[below(13)] + below(3) - 1;
    return v >> below(64);
}

static void estimates(void) {
    for (int i = 0; i < 16; i++) {
        char key[2048];
        name_of(below(400), key, sizeof key);
        uint64_t size = some_size(), old = some_size(), prod, sum;
        uint32_t entry = one_in(4) ? rnd() : below(1 << 20);
        uint32_t f = 0;   // the type's factor, from an estimate that is exact: (4096000 f / 1000 + 8192) / 4096 = f + 2
        f = old_restbl_estimate(key, 4096000);
        f = f ? f / 4096 - 2 : 0;
        int wraps = __builtin_mul_overflow(size, (uint64_t)f, &prod) || __builtin_add_overflow(prod, 999ull, &sum);
        SAME(wraps ? 0xFFFFFFF0u : old_restbl_estimate(key, size), restbl_estimate(key, size), "restbl_estimate");
        for (int scaled = 0; scaled < 2; scaled++) {
            uint64_t by = !scaled ? size - old : old ? size : size * 8, times = scaled && old ? entry : f;
            wraps = size > old && (__builtin_mul_overflow(by, times, &prod) ||
                                   __builtin_add_overflow(prod, scaled && old ? old - 1 : 999, &sum) ||
                                   (scaled && !old && size > ~0ull / 8));
            uint32_t want = old_restbl_grow(key, entry, old, size, scaled);
            uint32_t got = restbl_grow(key, entry, old, size, scaled);
            if (wraps && scaled && old) {
                unsigned __int128 e = ((unsigned __int128)entry * size + old - 1) / old;
                want = e > 0xFFFFFFF0u ? 0xFFFFFFF0u : (uint32_t)e;
            } else if (wraps) {
                want = f ? 0xFFFFFFF0u : 0;
            }
            if (want != got)
                printf("key %s entry %u old %llu new %llu scaled %d: ", key, entry, (unsigned long long)old,
                       (unsigned long long)size, scaled);
            SAME(want, got, "restbl_grow");
        }
    }
}

// ---- packs

static Buf sarc_file(void) {
    uint32_t n = one_in(5) ? below(3) : below(20), ids[20], sizes[20], hash_gap = one_in(4) ? 4 * below(4) : 0;
    char name[2048];
    size_t names = 0, data = 0;
    for (uint32_t i = 0; i < n; i++) {
        ids[i] = one_in(60) ? below(8) : i * 6 + below(6);   // mostly each name once
        sizes[i] = one_in(4) ? below(3000) : below(40);
        name_of(ids[i], name, sizeof name);
        names += (strlen(name) + 4) & ~(size_t)3, data += (sizes[i] + 7) & ~7u;
    }
    size_t sfat = 0x14, sfnt = sfat + 12 + hash_gap + 16 * (size_t)n, start = (sfnt + 8 + names + 15) & ~(size_t)15;
    Buf b = {0, start + data};
    uint8_t *p = b.p = calloc(1, b.n);
    memcpy(p, "SARC", 4), wr16(p + 4, 0x14), wr16(p + 6, 0xfeff);
    wr32(p + 8, (uint32_t)b.n), wr32(p + 12, (uint32_t)start);
    memcpy(p + sfat, "SFAT", 4), wr16(p + sfat + 4, 12 + hash_gap), wr16(p + sfat + 6, n), wr32(p + sfat + 8, 0x65);
    memcpy(p + sfnt, "SFNT", 4), wr16(p + sfnt + 4, 8);
    size_t name_at = 0, data_at = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint8_t *node = p + sfat + 12 + hash_gap + 16 * (size_t)i, *d = p + start + data_at;
        name_of(ids[i], name, sizeof name);
        wr32(node, rnd());
        wr32(node + 4, one_in(16) ? 0 : 0x01000000u | (uint32_t)(name_at / 4));
        wr32(node + 8, (uint32_t)data_at), wr32(node + 12, (uint32_t)(data_at + sizes[i]));
        memcpy(p + sfnt + 8 + name_at, name, strlen(name));
        for (uint32_t k = 0; k < sizes[i]; k++) d[k] = (uint8_t)rnd();
        if (sizes[i] >= 4 && !one_in(4)) wr32(d, 0xFD2FB528u);   // a zstd frame with any header byte
        if (sizes[i] >= 20 && !one_in(16)) memset(d + 8, 0, 11);   // an 8-byte size field of a real size
        name_at += (strlen(name) + 4) & ~(size_t)3;
        data_at += (sizes[i] + 7) & ~7u;
    }
    return b;
}

typedef struct { const char *name; const uint8_t *data; size_t size; } Seen;
typedef struct { Seen s[64]; size_t n; } Log;

static void see(const char *name, const uint8_t *data, size_t size, void *ctx) {
    Log *l = ctx;
    if (l->n < 64) l->s[l->n] = (Seen){name, data, size};
    l->n++;
}

// The members of b by both; the C code's answer.
static int each(Buf b, Log *c) {
    static Log r;
    c->n = r.n = 0;
    int ok = old_restbl_sarc_each(b.p, b.n, see, c);
    SAME(ok, restbl_sarc_each(b.p, b.n, see, &r), "restbl_sarc_each");
    SAME(c->n, r.n, "restbl_sarc_each's member count");
    for (size_t i = 0; i < c->n && i < 64; i++)
        if (c->s[i].name != r.s[i].name || c->s[i].size != r.s[i].size || (c->s[i].size && c->s[i].data != r.s[i].data))
            fail("restbl_sarc_each's members");
    ok ? sarc_ok++ : sarc_bad++;
    return ok;
}

// A member's size as restbl.c member_add takes it.
static uint64_t unpacked(const Seen *s) {
    size_t n = strlen(s->name), size = s->size;
    const uint8_t *p = s->data;
    if (n < 3 || strcmp(s->name + n - 3, ".zs") || size < 6 || rd32(p) != 0xFD2FB528u) return size;
    static const uint8_t dict[] = {0, 1, 2, 4};
    int single = p[4] >> 5 & 1, fcs = p[4] >> 6;
    size_t at = 5 + !single + dict[p[4] & 3], len = fcs ? 1u << fcs : (unsigned)single;
    uint64_t v = 0;
    if (!len || at + len > size) return (uint64_t)size * 4;
    for (size_t i = len; i--;) v = v << 8 | p[at + i];
    return len == 2 ? v + 256 : v;
}

static int claims_too_much(const Log *l) {
    for (size_t i = 0; i < l->n && i < 64; i++)
        if (unpacked(&l->s[i]) > (~0ull - 999) / 3850) return 1;   // 3850: the largest factor
    return 0;
}

static int twice(const Log *l) {
    for (size_t i = 0; i < l->n && i < 64; i++)
        for (size_t k = 0; k < i; k++)
            if (!strcmp(l->s[i].name, l->s[k].name) && unpacked(&l->s[i]) != unpacked(&l->s[k])) return 1;
    return 0;
}

typedef struct { char key[1024]; uint32_t was, now; } Noted;
typedef struct { Noted n[64]; int count; } Notes;

static void noted(const char *key, uint32_t was, uint32_t now, void *ctx) {
    Notes *l = ctx;
    if (l->count < 64) {
        Noted *n = &l->n[l->count];
        snprintf(n->key, sizeof n->key, "%s", key), n->was = was, n->now = now;
    }
    l->count++;
}

static void packs(void) {
    static Log ml, ol;
    static Notes cn, rn;
    Buf mod = sarc_file(), orig = sarc_file();
    int has_orig = !one_in(5);
    if (!one_in(3)) damage(one_in(2) ? &mod : &orig, 0x40);
    int ok = each(mod, &ml);
    ok &= each(orig, &ol) || !has_orig;
    Pair t = table(160, 1), base = table(160, 1);
    if (ok && (claims_too_much(&ml) || (has_orig && twice(&ol)))) {
        packs_left++;
    } else {
        cn.count = rn.count = 0;
        RestblNote *note = one_in(8) ? NULL : noted;
        const uint8_t *op = has_orig ? orig.p : NULL;
        int c = old_restbl_pack_raise(t.c, base.c, mod.p, mod.n, op, orig.n, note, &cn);
        int r = restbl_pack_raise(t.r, base.r, mod.p, mod.n, op, orig.n, note, &rn);
        SAME(c, r, "restbl_pack_raise");
        SAME(cn.count, rn.count, "restbl_pack_raise's note count");
        for (int i = 0; i < cn.count && i < 64; i++)
            if (strcmp(cn.n[i].key, rn.n[i].key) || cn.n[i].was != rn.n[i].was || cn.n[i].now != rn.n[i].now) {
                printf("C %s %u %u, Rust %s %u %u\n", cn.n[i].key, cn.n[i].was, cn.n[i].now, rn.n[i].key, rn.n[i].was,
                       rn.n[i].now);
                fail("restbl_pack_raise's notes");
            }
        same_table(t, "restbl_pack_raise's table");
        c < 0 ? packs_bad++ : packs_ok++;
        if (c > 0) raised_n += c;
    }
    drop(t), drop(base);
    free(mod.p), free(orig.p);
}

// Bytes that are nothing at all.
static void noise(void) {
    Buf b = {0, below(256)};
    uint8_t *p = b.p = malloc(b.n ? b.n : 1);
    for (size_t i = 0; i < b.n; i++) p[i] = (uint8_t)rnd();
    if (one_in(2) && b.n >= 6) memcpy(p, "RESTBL", 6);
    drop(parse(b));
    if (one_in(2) && b.n >= 8) memcpy(p, "SARC\x14\0\xff\xfe", 8);
    static Log l;
    each(b, &l);
    free(p);
}

int main(int argc, char **argv) {
    long rounds = argc > 1 ? atol(argv[1]) : 80000;
    seed = argc > 2 ? strtoull(argv[2], NULL, 0) : 1;
    old_restbl_free(NULL), restbl_free(NULL);
    for (round_no = 0; round_no < rounds; round_no++) {
        rs = seed * 0x100000001B3ull + (uint64_t)round_no * 0x2545F4914F6CDD1Dull;   // a round repeats by itself
        tables(), estimates(), packs(), noise();
    }
    printf("restbl_parity: same: %ld rounds, seed %llu; tables %ld accepted, %ld refused; archives %ld accepted, %ld "
           "refused; packs %ld gone through (%ld entries raised), %ld refused, %ld left out\n",
           rounds, (unsigned long long)seed, tables_ok, tables_bad, sarc_ok, sarc_bad, packs_ok, raised_n, packs_bad,
           packs_left);
    return 0;
}
