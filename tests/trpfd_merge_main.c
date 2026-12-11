// Test driver for runtime/trpfd_merge.c: trpfd_merge_main <in.trpfd> <hashes.txt (decimal per line)> <out.trpfd>
// Prints "moved absent bytes" or the error. tests/trpfd_merge_check.py runs it against tools/trpfd_unlist.py.
#include <stdio.h>
#include <stdlib.h>
#include "../runtime/trpfd_merge.h"

static int cmp(const void *a, const void *b) {
    unsigned long long x = *(const unsigned long long *)a, y = *(const unsigned long long *)b;
    return x < y ? -1 : x > y;
}

int main(int argc, char **argv) {
    if (argc < 4) return 2;
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 2;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    unsigned char *in = malloc(n);
    if (fread(in, 1, n, f) != (size_t)n) return 2;
    fclose(f);
    unsigned long long *h = malloc(1 << 24), v;
    size_t nh = 0;
    f = fopen(argv[2], "r");
    while (f && fscanf(f, "%llu", &v) == 1) h[nh++] = v;
    if (f) fclose(f);
    qsort(h, nh, 8, cmp);
    size_t u = 0;
    for (size_t k = 0; k < nh; k++) if (!u || h[u - 1] != h[k]) h[u++] = h[k];
    uint8_t *out; size_t out_n, moved, absent;
    const char *e = trpfd_merge(in, n, (uint64_t *)h, u, &out, &out_n, &moved, &absent);
    if (e) { printf("error %s\n", e); return 1; }
    if (out) { f = fopen(argv[3], "wb"); fwrite(out, 1, out_n, f); fclose(f); }
    printf("%zu %zu %zu\n", moved, absent, out ? out_n : 0);
    return 0;
}
