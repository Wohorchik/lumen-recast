// arc/data.trpfd merge: the FlatBuffer {hashes:[u64], pack_names:[string], file_info:[{u64,u32}], pack_info:[{u64,u32}],
// hashes4:[u64], file_info5:[{u64,u32}]} read, edited and written again. The reader checks every offset; the writer
// lays the tables out itself (one shared vtable for the info tables), then reads its own result back and compares.
// Mirrors tools/trpfd_unlist.py, which tests/trpfd_unlist_check.py runs against the same inputs.
#include <stdlib.h>
#include <string.h>

#include "trpfd_merge.h"

uint64_t trpfd_hash(const char *path) {
    uint64_t h = 0xcbf29ce484222645ull;
    for (const unsigned char *p = (const unsigned char *)path; *p; p++) h = (h ^ *p) * 0x100000001b3ull;
    return h;
}

typedef struct { uint64_t a; uint32_t c; } Info;
typedef struct { const uint8_t *n; size_t len; } Str;

typedef struct {
    uint64_t *h, *h4;
    Info *fi, *pi, *fi5;
    Str *names;
    size_t nh, nh4, nfi, npi, nfi5, nnames;
} Table;

static void table_free(Table *t) {
    free(t->h); free(t->h4); free(t->fi); free(t->pi); free(t->fi5); free(t->names);
    memset(t, 0, sizeof *t);
}

typedef struct { const uint8_t *b; size_t n; const char *err; } Rd;

static int in_range(Rd *r, size_t off, size_t len) {
    if (off > r->n || len > r->n - off) { r->err = "offset outside the table"; return 0; }
    return 1;
}
static uint32_t u32(Rd *r, size_t o) { uint32_t v = 0; if (in_range(r, o, 4)) memcpy(&v, r->b + o, 4); return v; }
static uint16_t u16(Rd *r, size_t o) { uint16_t v = 0; if (in_range(r, o, 2)) memcpy(&v, r->b + o, 2); return v; }
static uint64_t u64(Rd *r, size_t o) { uint64_t v = 0; if (in_range(r, o, 8)) memcpy(&v, r->b + o, 8); return v; }

// Position of field i of the table at t; 0 when the field is absent.
static size_t field(Rd *r, size_t t, int i) {
    int32_t so = (int32_t)u32(r, t);
    int64_t vt = (int64_t)t - so;
    if (r->err || vt < 0 || (size_t)vt > r->n) { r->err = "bad vtable"; return 0; }
    uint16_t vl = u16(r, (size_t)vt);
    if (r->err || 4 + 2 * (size_t)i >= vl) return 0;
    uint16_t o = u16(r, (size_t)vt + 4 + 2 * (size_t)i);
    return o ? t + o : 0;
}

// A vector at the offset field p: first element position and count; the elements span esz bytes each.
static size_t vec(Rd *r, size_t p, size_t esz, size_t *count) {
    size_t v = p + u32(r, p);
    size_t c = u32(r, v), at = v + 4;
    if (r->err || at > r->n || c > (r->n - at) / esz) {
        r->err = "vector outside the table";
        return 0;
    }
    *count = c;
    return at;
}

static int read_u64s(Rd *r, size_t t, int i, uint64_t **out, size_t *n) {
    size_t p = field(r, t, i);
    *out = NULL; *n = 0;
    if (r->err) return 0;
    if (!p) return 1;
    size_t s = vec(r, p, 8, n);
    if (r->err) return 0;
    *out = malloc(*n ? *n * 8 : 1);
    if (!*out) { r->err = "out of memory"; return 0; }
    memcpy(*out, r->b + s, *n * 8);
    return 1;
}

static int read_infos(Rd *r, size_t t, int i, Info **out, size_t *n) {
    size_t p = field(r, t, i);
    *out = NULL; *n = 0;
    if (r->err) return 0;
    if (!p) return 1;
    size_t s = vec(r, p, 4, n);
    if (r->err) return 0;
    *out = malloc(*n ? *n * sizeof **out : 1);
    if (!*out) { r->err = "out of memory"; return 0; }
    for (size_t k = 0; k < *n; k++) {
        size_t e = s + 4 * k, tp = e + u32(r, e);
        size_t fa = field(r, tp, 0), fc = field(r, tp, 1);
        (*out)[k].a = fa ? u64(r, fa) : 0;
        (*out)[k].c = fc ? u32(r, fc) : 0;
        if (r->err) return 0;
    }
    return 1;
}

static const char *table_read(const uint8_t *b, size_t n, Table *t) {
    Rd r = {b, n, NULL};
    memset(t, 0, sizeof *t);
    size_t root = u32(&r, 0);
    size_t pn = field(&r, root, 1);
    if (r.err) return r.err;
    if (!read_u64s(&r, root, 0, &t->h, &t->nh) || !read_infos(&r, root, 2, &t->fi, &t->nfi) ||
        !read_infos(&r, root, 3, &t->pi, &t->npi) || !read_u64s(&r, root, 4, &t->h4, &t->nh4) ||
        !read_infos(&r, root, 5, &t->fi5, &t->nfi5)) {
        table_free(t);
        return r.err;
    }
    if (pn) {
        size_t s = vec(&r, pn, 4, &t->nnames);
        t->names = r.err ? NULL : malloc(t->nnames ? t->nnames * sizeof *t->names : 1);
        for (size_t k = 0; !r.err && t->names && k < t->nnames; k++) {
            size_t e = s + 4 * k, p = e + u32(&r, e), len = u32(&r, p);
            if (!r.err && in_range(&r, p + 4, len)) t->names[k] = (Str){b + p + 4, len};
        }
        if (!r.err && !t->names) r.err = "out of memory";
    }
    if (!r.err && (t->nh != t->nfi || t->nh4 != t->nfi5)) r.err = "list lengths differ";
    if (r.err) { table_free(t); return r.err; }
    return NULL;
}

// ---- writer
typedef struct { uint8_t *b; size_t n, cap; int bad; } Wr;

static size_t wr_room(Wr *w, size_t more) {
    if (w->n + more > w->cap) {
        size_t c = w->cap ? w->cap : 1 << 20;
        while (c < w->n + more) c *= 2;
        uint8_t *g = realloc(w->b, c);
        if (!g) { w->bad = 1; return w->n; }
        w->b = g; w->cap = c;
    }
    return w->n;
}
static void wr_align(Wr *w, size_t a, size_t skew) {   // pad so that (n + skew) is a multiple of a
    size_t pad = (a - (w->n + skew) % a) % a;
    size_t at = wr_room(w, pad);
    if (!w->bad) { memset(w->b + at, 0, pad); w->n += pad; }
}
static size_t wr_put(Wr *w, const void *p, size_t len) {
    size_t at = wr_room(w, len);
    if (!w->bad) { if (len) memcpy(w->b + at, p, len); w->n += len; }
    return at;
}
static void wr_set32(Wr *w, size_t at, uint32_t v) { if (!w->bad) memcpy(w->b + at, &v, 4); }
static size_t wr_u32(Wr *w, uint32_t v) { return wr_put(w, &v, 4); }
static size_t wr_u16(Wr *w, uint16_t v) { return wr_put(w, &v, 2); }

static size_t put_u64s(Wr *w, const uint64_t *v, size_t n) {
    wr_align(w, 8, 4);
    size_t at = wr_u32(w, (uint32_t)n);
    wr_put(w, v, n * 8);
    return at;
}

// One info table: soffset to the shared vtable at vt, the u32 at +4, the u64 at +8 (8-aligned).
static size_t put_info(Wr *w, size_t vt, Info x) {
    wr_align(w, 8, 0);
    size_t at = wr_u32(w, (uint32_t)(w->n - vt));
    wr_u32(w, x.c);
    wr_put(w, &x.a, 8);
    return at;
}

// A vector of tables: the count and the slots first, the tables after them (offsets only point forward).
static size_t put_infos(Wr *w, size_t vt, const Info *v, size_t n) {
    wr_align(w, 4, 0);
    size_t at = wr_u32(w, (uint32_t)n), slots = w->n;
    for (size_t k = 0; k < n; k++) wr_u32(w, 0);
    for (size_t k = 0; k < n; k++) {
        size_t tab = put_info(w, vt, v[k]);
        wr_set32(w, slots + 4 * k, (uint32_t)(tab - (slots + 4 * k)));
    }
    return at;
}

static size_t put_names(Wr *w, const Str *s, size_t n) {
    wr_align(w, 4, 0);
    size_t at = wr_u32(w, (uint32_t)n), slots = w->n;
    for (size_t k = 0; k < n; k++) wr_u32(w, 0);
    for (size_t k = 0; k < n; k++) {
        wr_align(w, 4, 0);
        size_t str = wr_u32(w, (uint32_t)s[k].len);
        wr_put(w, s[k].n, s[k].len);
        wr_put(w, "", 1);
        wr_set32(w, slots + 4 * k, (uint32_t)(str - (slots + 4 * k)));
    }
    return at;
}

static uint8_t *table_write(const Table *t, size_t *out_n) {
    Wr w = {0};
    wr_u32(&w, 0);                                 // root offset, patched at the end
    wr_align(&w, 2, 0);
    size_t vt_info = wr_u16(&w, 8);                // vtable of the info tables: size 8, table 16, u64 @8, u32 @4
    wr_u16(&w, 16); wr_u16(&w, 8); wr_u16(&w, 4);
    wr_align(&w, 4, 0);
    size_t vt_root = wr_u16(&w, 4 + 2 * 6);
    wr_u16(&w, 4 + 4 * 6);
    uint16_t slot[6] = {4, 8, 12, 16, t->nh4 ? 20 : 0, t->nh4 ? 24 : 0};
    for (int i = 0; i < 6; i++) wr_u16(&w, slot[i]);
    wr_align(&w, 4, 0);
    size_t root = wr_u32(&w, (uint32_t)(w.n - vt_root));
    size_t fslot[6];
    for (int i = 0; i < 6; i++) fslot[i] = wr_u32(&w, 0);
    size_t h = put_u64s(&w, t->h, t->nh);
    size_t names = put_names(&w, t->names, t->nnames);
    size_t fi = put_infos(&w, vt_info, t->fi, t->nfi);
    size_t pi = put_infos(&w, vt_info, t->pi, t->npi);
    size_t h4 = t->nh4 ? put_u64s(&w, t->h4, t->nh4) : 0;
    size_t f5 = t->nh4 ? put_infos(&w, vt_info, t->fi5, t->nfi5) : 0;
    if (w.bad) { free(w.b); return NULL; }
    wr_set32(&w, fslot[0], (uint32_t)(h - fslot[0]));
    wr_set32(&w, fslot[1], (uint32_t)(names - fslot[1]));
    wr_set32(&w, fslot[2], (uint32_t)(fi - fslot[2]));
    wr_set32(&w, fslot[3], (uint32_t)(pi - fslot[3]));
    if (t->nh4) {
        wr_set32(&w, fslot[4], (uint32_t)(h4 - fslot[4]));
        wr_set32(&w, fslot[5], (uint32_t)(f5 - fslot[5]));
    }
    wr_set32(&w, 0, (uint32_t)root);
    *out_n = w.n;
    return w.b;
}

// ---- merge
typedef struct { uint64_t h; size_t i; } Pair;
static int pair_cmp(const void *a, const void *b) {
    const Pair *x = a, *y = b;
    if (x->h != y->h) return x->h < y->h ? -1 : 1;
    return x->i < y->i ? -1 : x->i > y->i;
}

static int u64_cmp(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

static int same_infos(const Info *a, const Info *b, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (a[i].a != b[i].a || a[i].c != b[i].c) return 0;   // not memcmp: the structs have padding
    return 1;
}

const char *trpfd_merge(const uint8_t *in, size_t n, const uint64_t *hashes, size_t nh, uint8_t **out, size_t *out_n,
                        size_t *moved, size_t *absent) {
    Table g, o;
    *out = NULL; *out_n = 0; *moved = *absent = 0;
    const char *err = table_read(in, n, &g);
    if (err) return err;
    Pair *idx = malloc((g.nh ? g.nh : 1) * sizeof *idx);
    char *drop = calloc(g.nh ? g.nh : 1, 1);
    Pair *p4 = malloc((g.nh4 + nh + 1) * sizeof *p4);
    Info *fi4 = malloc((g.nh4 + nh + 1) * sizeof *fi4);
    uint64_t *sorted4 = malloc((g.nh4 + 1) * 8);
    if (!idx || !drop || !p4 || !fi4 || !sorted4) { err = "out of memory"; goto done_g; }
    for (size_t i = 0; i < g.nh; i++) idx[i] = (Pair){g.h[i], i};
    qsort(idx, g.nh, sizeof *idx, pair_cmp);
    memcpy(sorted4, g.h4, g.nh4 * 8);
    qsort(sorted4, g.nh4, 8, u64_cmp);
    size_t hit = 0;
    for (size_t k = 0; k < nh; k++) {
        size_t lo = 0, hi = g.nh;   // first element >= hash, then the last equal one (the Python dict keeps the last)
        while (lo < hi) { size_t m = (lo + hi) / 2; if (idx[m].h < hashes[k]) lo = m + 1; else hi = m; }
        if (lo < g.nh && idx[lo].h == hashes[k]) {
            size_t last = lo;
            while (last + 1 < g.nh && idx[last + 1].h == hashes[k]) last++;
            drop[idx[last].i] = 1;
            p4[g.nh4 + hit++] = (Pair){hashes[k], idx[last].i};   // .i: the source index in g.fi, renumbered below
        } else {
            *absent += !(g.nh4 && bsearch(&hashes[k], sorted4, g.nh4, 8, u64_cmp));
        }
    }
    *moved = hit;
    if (!hit) { err = NULL; goto done_g; }   // nothing to change: *out stays NULL, no error
    memset(&o, 0, sizeof o);
    o.names = g.names; o.nnames = g.nnames; o.pi = g.pi; o.npi = g.npi;
    size_t keep = g.nh - hit;
    o.h = malloc(keep ? keep * 8 : 1); o.fi = malloc(keep ? keep * sizeof *o.fi : 1);
    for (size_t i = 0, k = 0; i < g.nh; i++)
        if (!drop[i]) { o.h[k] = g.h[i]; o.fi[k++] = g.fi[i]; }
    o.nh = o.nfi = keep;
    // lists 4/5: the game's own (sort key: hash, then position), then the moved ones in hash order
    size_t total = g.nh4 + hit;
    for (size_t i = 0; i < g.nh4; i++) { p4[i] = (Pair){g.h4[i], i}; fi4[i] = g.fi5[i]; }
    for (size_t k = 0; k < hit; k++) {
        size_t src = p4[g.nh4 + k].i;
        p4[g.nh4 + k].i = g.nh4 + k;
        fi4[g.nh4 + k] = g.fi[src];
    }
    qsort(p4, total, sizeof *p4, pair_cmp);
    o.h4 = malloc(total * 8); o.fi5 = malloc(total * sizeof *o.fi5);
    for (size_t k = 0; k < total; k++) { o.h4[k] = p4[k].h; o.fi5[k] = fi4[p4[k].i]; }
    o.nh4 = o.nfi5 = total;
    uint8_t *data = (o.h && o.fi && o.h4 && o.fi5) ? table_write(&o, out_n) : NULL;
    if (!data) { err = "out of memory"; }
    else {
        Table c;
        const char *e2 = table_read(data, *out_n, &c);
        int ok = !e2 && c.nh == o.nh && c.nh4 == o.nh4 && c.npi == o.npi && c.nnames == o.nnames &&
                 (!o.nh || !memcmp(c.h, o.h, o.nh * 8)) && (!o.nh4 || !memcmp(c.h4, o.h4, o.nh4 * 8)) &&
                 same_infos(c.fi, o.fi, o.nh) && same_infos(c.fi5, o.fi5, o.nh4) && same_infos(c.pi, o.pi, o.npi);
        for (size_t k = 0; ok && k < o.nnames; k++)
            ok = c.names[k].len == o.names[k].len && !memcmp(c.names[k].n, o.names[k].n, o.names[k].len);
        if (!e2) table_free(&c);
        if (ok) *out = data;
        else { free(data); err = "the merged table failed its own check"; }
    }
    free(o.h); free(o.fi); free(o.h4); free(o.fi5);
done_g:
    free(idx); free(drop); free(p4); free(fi4); free(sorted4);
    table_free(&g);
    return err;
}
