// arc/data.trpfd: the FlatBuffer's list 0 (u64 hashes) and list 2 (offsets to the pack info tables) compacted in place.
// Every offset is range-checked. Mirrors ru-patcher/ru_patch.py trpfd_inplace; tests/trpfd_merge_check.py compares the
// two byte for byte.
#include <stdlib.h>
#include <string.h>

#include "trpfd_merge.h"

uint64_t trpfd_hash(const char *path) {
    uint64_t h = 0xcbf29ce484222645ull;
    for (const unsigned char *p = (const unsigned char *)path; *p; p++) h = (h ^ *p) * 0x100000001b3ull;
    return h;
}

static int fits(size_t n, size_t off, size_t len) { return off <= n && len <= n - off; }

static int rd32(const uint8_t *b, size_t n, size_t off, uint32_t *v) {
    if (!fits(n, off, 4)) return 0;
    memcpy(v, b + off, 4);
    return 1;
}

// The vector field i of the root table: *at is its first element, *count its length, esz bytes each.
static int root_vector(const uint8_t *b, size_t n, int i, size_t esz, size_t *at, size_t *count) {
    uint32_t root, so, rel, c;
    if (!rd32(b, n, 0, &root) || !rd32(b, n, root, &so)) return 0;
    int64_t vt = (int64_t)root - (int32_t)so;
    uint16_t vlen, fo;
    if (vt < 0 || !fits(n, (size_t)vt, 2)) return 0;
    memcpy(&vlen, b + vt, 2);
    if (4 + 2 * (size_t)i >= vlen || !fits(n, (size_t)vt + 4 + 2 * (size_t)i, 2)) return 0;
    memcpy(&fo, b + vt + 4 + 2 * i, 2);
    size_t p = root + (size_t)fo;
    if (!fo || !rd32(b, n, p, &rel)) return 0;
    size_t v = p + rel;
    if (!rd32(b, n, v, &c) || c > (n - v - 4) / esz) return 0;
    *at = v + 4;
    *count = c;
    return 1;
}

static int u64_cmp(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

const char *trpfd_merge(const uint8_t *in, size_t n, const uint64_t *hashes, size_t nh, uint8_t **out, size_t *removed,
                        size_t *absent) {
    *out = NULL;
    *removed = *absent = 0;
    size_t h, c, fi, cfi;
    if (!root_vector(in, n, 0, 8, &h, &c) || !root_vector(in, n, 2, 4, &fi, &cfi) || c != cfi)
        return "not a file table this code reads";
    uint8_t *o = malloc(n ? n : 1);
    char *seen = calloc(nh ? nh : 1, 1);
    if (!o || !seen) {
        free(o);
        free(seen);
        return "out of memory";
    }
    memcpy(o, in, n);
    size_t keep = 0;
    for (size_t i = 0; i < c; i++) {
        uint64_t x;
        memcpy(&x, in + h + 8 * i, 8);
        const uint64_t *f = nh ? bsearch(&x, hashes, nh, 8, u64_cmp) : NULL;
        if (f) {
            seen[f - hashes] = 1;
            continue;
        }
        // the offset of a table is relative to its own slot: a slot that moves down needs it that much larger
        uint32_t rel;
        memcpy(&rel, in + fi + 4 * i, 4);
        rel += (uint32_t)(4 * (i - keep));
        memcpy(o + h + 8 * keep, &x, 8);
        memcpy(o + fi + 4 * keep, &rel, 4);
        keep++;
    }
    for (size_t k = 0; k < nh; k++) *absent += !seen[k];
    free(seen);
    *removed = c - keep;
    if (!*removed) {
        free(o);
        return NULL;
    }
    uint32_t left = (uint32_t)keep;
    memcpy(o + h - 4, &left, 4);
    memcpy(o + fi - 4, &left, 4);
    *out = o;
    return NULL;
}
