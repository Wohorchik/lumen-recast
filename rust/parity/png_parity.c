// PARITY old=runtime/png_write.c rename=png_write_rgb lib=lumen_rt
// The PNG writer: the files of the C and the Rust encoder, byte for byte, on pictures of many kinds and sizes.
//   png_parity [rounds] [seed]; exit 1 on the first difference. Writes and removes two files in the working folder.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "png_write.h"

int old_png_write_rgb(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h);

static uint64_t rs;

static uint32_t rnd(void) {   // splitmix64
    uint64_t z = rs += 0x9E3779B97F4A7C15ull;
    z = (z ^ z >> 30) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ z >> 27) * 0x94D049BB133111EBull;
    return (uint32_t)(z >> 32);
}
static uint32_t below(uint32_t n) { return (uint32_t)((uint64_t)rnd() * n >> 32); }

// kind 0: noise; 1: one colour; 2: slopes; 3: few colours in runs; 4: tiles repeated, near and far (distances up to and
// past 32 KiB); 5: slopes with noise in the low bits, as a rendered picture has; 6: noise that repeats after about
// 32 KiB: just that far (128 rows of 85 pixels, 256 bytes each), one byte further (99 rows of 110), a row less or more.
static void paint(uint8_t *px, uint32_t w, uint32_t h, int kind) {
    uint32_t c = rnd(), tile = 1 + below(64), run = 0, sx = below(9), sy = below(9);
    uint32_t rows = (w == 85 ? 127 : 98) + below(3);
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            uint8_t *p = px + 4 * ((size_t)y * w + x);
            uint32_t v = c;
            if (kind == 0) v = rnd();
            if (kind == 2 || kind == 5) v = (x * sx + y * sy) * 0x010101u + c;
            if (kind == 5) v ^= rnd() & 0x030303u;
            if (kind == 3) {
                if (!run--) c = rnd() & 0xc0c0c0, run = below(200);
                v = c;
            }
            if (kind == 4) v = ((x % tile) * 2654435761u ^ (y % tile) * 40503u) + c;
            if (kind == 6) v = (((y % rows) * w + x + c) * 2654435761u >> 7) * 40503u;
            memcpy(p, &v, 4);
        }
}

static uint8_t *slurp(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *n = (size_t)ftell(f);
    rewind(f);
    uint8_t *p = malloc(*n + 1);
    *n = fread(p, 1, *n, f);
    fclose(f);
    return p;
}

int main(int argc, char **argv) {
    long rounds = argc > 1 ? atol(argv[1]) : 8000, bad = 0;
    uint64_t seed = argc > 2 ? strtoull(argv[2], NULL, 0) : 1, raw = 0, packed = 0;
    long shrunk = 0;
    char cp[64], rp[64];   // names of their own, so that runs may share a folder
    snprintf(cp, sizeof cp, "png_parity_%llu_c.png", (unsigned long long)seed);
    snprintf(rp, sizeof rp, "png_parity_%llu_rust.png", (unsigned long long)seed);
    for (long r = 0; r < rounds; r++) {
        rs = seed * 0x100000001B3ull + (uint64_t)r * 0x2545F4914F6CDD1Dull;
        uint32_t w = below(90), h = below(90);
        if (r % 16 == 0) w = 1 + below(400), h = 1 + below(300);
        if (r % 16 == 1) w = below(4), h = below(4);
        if (r % 1024 == 2) w = 1280, h = 720;
        int kind = (int)below(6);
        if (r % 64 == 3) kind = 6, w = below(2) ? 85 : 110, h = 280;
        uint8_t *px = malloc(4 * (size_t)w * h);
        paint(px, w, h, kind);
        int c = old_png_write_rgb(cp, px, w, h), n = png_write_rgb(rp, px, w, h);
        size_t cn = 0, rn = 0;
        uint8_t *cb = slurp(cp, &cn), *rb = slurp(rp, &rn);
        if (c != 1 || n != 1 || !cb || !rb || cn != rn || memcmp(cb, rb, cn)) {
            size_t at = 0;
            while (cb && rb && at < cn && at < rn && cb[at] == rb[at]) at++;
            printf("png_parity: DIFFERENCE: round %ld, seed %llu: %ux%u, kind %d: C %d (%zu bytes), Rust %d (%zu "
                   "bytes), first at %zu\n", r, (unsigned long long)seed, w, h, kind, c, cn, n, rn, at);
            return 1;
        }
        raw += (uint64_t)h * (1 + 3 * (uint64_t)w), packed += cn, shrunk += cn < (size_t)h * (1 + 3 * (size_t)w);
        free(px), free(cb), free(rb);
    }
    remove(cp), remove(rp);

    // What cannot be written: a folder that is not there, a folder, a full disk, no memory for the picture.
    static const uint8_t px[4 * 4096];
    static const struct { const char *path; uint32_t w, h; } fails[] = {
        {"png_parity_no_such_folder/x.png", 8, 8}, {".", 8, 8}, {"", 8, 8},
#ifdef __linux__
        {"/dev/full", 64, 64},
#endif
        {"png_parity_huge.png", 0x80000000u, 0x7fffffffu},
    };
    for (size_t i = 0; i < sizeof fails / sizeof *fails; i++) {
        int c = old_png_write_rgb(fails[i].path, px, fails[i].w, fails[i].h);
        int n = png_write_rgb(fails[i].path, px, fails[i].w, fails[i].h);
        if (c || n) {
            printf("png_parity: DIFFERENCE: writing to \"%s\": C %d, Rust %d\n", fails[i].path, c, n);
            return 1;
        }
        bad++;
    }
    printf("png_parity: same: %ld pictures, seed %llu, %llu bytes of rows in %llu bytes of files, %ld%% of them "
           "smaller than their rows; %ld writes failed in both\n",
           rounds, (unsigned long long)seed, (unsigned long long)raw, (unsigned long long)packed,
           shrunk * 100 / (rounds ? rounds : 1), bad);
    return 0;
}
