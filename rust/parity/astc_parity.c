// PARITY old=runtime/tex_astc.c rename=astc_decode_block,astc_decode_ldr lib=lumen_rt
// The ASTC decoder: the C functions against the Rust ones, bit for bit, on blocks and images of all 14 2D block sizes.
//   astc_parity [rounds] [seed]; exit 1 on the first difference. A round is one block of each kind for each block size;
//   every 64th one is an image of each block size too.
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool astc_decode_block(const uint8_t block[16], uint32_t bw, uint32_t bh, bool srgb, uint8_t *rgba_out);
void astc_decode_ldr(const uint8_t *blocks, uint32_t width, uint32_t height, uint32_t bw, uint32_t bh, bool srgb,
                     uint8_t *rgba_out);
bool old_astc_decode_block(const uint8_t block[16], uint32_t bw, uint32_t bh, bool srgb, uint8_t *rgba_out);
void old_astc_decode_ldr(const uint8_t *blocks, uint32_t width, uint32_t height, uint32_t bw, uint32_t bh, bool srgb,
                         uint8_t *rgba_out);

static const uint8_t sizes[14][2] = {{4, 4}, {5, 4}, {5, 5}, {6, 5}, {6, 6}, {8, 5}, {8, 6}, {8, 8},
                                     {10, 5}, {10, 6}, {10, 8}, {10, 10}, {12, 10}, {12, 12}};

static uint64_t rs;

static uint64_t rnd64(void) {   // splitmix64
    uint64_t z = rs += 0x9E3779B97F4A7C15ull;
    z = (z ^ z >> 30) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ z >> 27) * 0x94D049BB133111EBull;
    return z ^ z >> 31;
}
static uint32_t below(uint32_t n) { return (uint32_t)((rnd64() >> 32) * n >> 32); }

enum { RANDOM, MODE, SIMPLE, HDR, EXTENT, KINDS };
static const char *const kinds[KINDS] = {"random", "valid mode", "few values", "HDR endpoints", "void extent"};
static long good[KINDS], error[KINDS];

// Weight grids the size takes, from the C decoder itself: the modes under which an all-zero colour part decodes.
static uint16_t modes[14][2048];
static int n_modes[14];

static void block_of(uint8_t out[16], int kind, int s) {
    uint64_t lo = rnd64(), hi = rnd64();
    if (kind != RANDOM && kind != EXTENT) lo = (lo & ~0x7FFull) | modes[s][below((uint32_t)n_modes[s])];
    if (kind == SIMPLE) {   // one partition or two, a mode of few values: the finer colour quantizations
        lo &= ~0x1800ull;
        if (below(2)) lo |= 0x800, lo &= ~(0x3Full << 23);
        else lo &= ~(3ull << 15);
    }
    if (kind == HDR) {
        static const uint8_t cem[] = {2, 3, 7, 11, 14, 15};
        lo = (lo & ~0x1F800ull) | (uint64_t)cem[below(6)] << 13;
    }
    if (kind == EXTENT) {
        lo = (lo & ~0xFFFull) | 0xDFC;
        if (!below(8)) lo ^= 1ull << (9 + below(3));
        if (!below(3)) lo |= ~0xFFFull;                                    // no extent
        else if (below(4)) lo = (lo & ~(1ull << 24 | 1ull << 50)) | 1ull << 37 | 1ull << 63;   // start before end
    }
    memcpy(out, &lo, 8), memcpy(out + 8, &hi, 8);
}

static void hex(const uint8_t *b) {
    for (int i = 0; i < 16; i++) printf("%02x", b[i]);
}

static int one_block(int kind, int s, bool srgb, long round) {
    uint32_t bw = sizes[s][0], bh = sizes[s][1];
    uint8_t b[16], c[12 * 12 * 4 + 16], r[12 * 12 * 4 + 16];
    block_of(b, kind, s);
    memset(c, 0xA5, sizeof c), memset(r, 0xA5, sizeof r);   // the bytes past the block too
    bool cok = old_astc_decode_block(b, bw, bh, srgb, c), rok = astc_decode_block(b, bw, bh, srgb, r);
    if (cok != rok || memcmp(c, r, sizeof c)) {
        size_t at = 0;
        while (at < sizeof c && c[at] == r[at]) at++;
        printf("astc_parity: DIFFERENCE: round %ld: %ux%u %s, %s block ", round, bw, bh,
               srgb ? "sRGB" : "linear", kinds[kind]);
        hex(b);
        printf(": C %d, Rust %d, first at byte %zu\n", cok, rok, at);
        return 0;
    }
    cok ? good[kind]++ : error[kind]++;
    return 1;
}

static int one_image(int s, bool srgb, long round) {
    uint32_t bw = sizes[s][0], bh = sizes[s][1], w = below(70), h = below(70);
    if (!below(4)) w = bw;                      // the C code decodes such a column in place
    if (!below(4)) h = bh * (1 + below(4));
    if (!below(16)) bw = below(16), bh = below(16);   // most of them no block size: nothing is written
    uint32_t dw = bw ? bw : 1, dh = bh ? bh : 1;
    size_t blocks = (size_t)((w + dw - 1) / dw) * ((h + dh - 1) / dh), n = (size_t)w * h * 4 + 16;
    uint8_t *in = malloc(blocks * 16), *c = malloc(n), *r = malloc(n);
    for (size_t i = 0; i < blocks; i++) block_of(in + 16 * i, (int)below(KINDS), s);
    memset(c, 0xA5, n), memset(r, 0xA5, n);
    old_astc_decode_ldr(in, w, h, bw, bh, srgb, c);
    astc_decode_ldr(in, w, h, bw, bh, srgb, r);
    int same = !memcmp(c, r, n);
    if (!same)
        printf("astc_parity: DIFFERENCE: round %ld: image %ux%u of %ux%u blocks, srgb %d\n", round, w, h, bw, bh, srgb);
    free(in), free(c), free(r);
    return same;
}

int main(int argc, char **argv) {
    long rounds = argc > 1 ? atol(argv[1]) : 100000, images = 0;
    uint64_t seed = argc > 2 ? strtoull(argv[2], NULL, 0) : 1;
    uint8_t out[12 * 12 * 4];
    for (int s = 0; s < 14; s++)
        for (uint32_t m = 0; m < 2048; m++) {
            uint8_t b[16] = {(uint8_t)m, (uint8_t)(m >> 8)};
            if ((m & 0x1FF) != 0x1FC && old_astc_decode_block(b, sizes[s][0], sizes[s][1], false, out))
                modes[s][n_modes[s]++] = (uint16_t)m;
        }
    // every size that is none: false, and nothing written
    for (uint32_t i = 0; i < 20 * 20; i++) {
        uint32_t bw = i % 20, bh = i / 20;
        if (bw >= 4 && bw <= 12 && bh >= 4 && bh <= 12) continue;
        uint8_t b[16] = {0}, c[4] = {1, 2, 3, 4};
        if (old_astc_decode_block(b, bw, bh, false, c) || astc_decode_block(b, bw, bh, false, c) ||
            memcmp(c, "\1\2\3\4", 4)) {
            printf("astc_parity: DIFFERENCE: block size %ux%u\n", bw, bh);
            return 1;
        }
    }
    for (long r = 0; r < rounds; r++) {
        rs = seed * 0x100000001B3ull + (uint64_t)r * 0x2545F4914F6CDD1Dull;
        for (int s = 0; s < 14; s++) {
            for (int kind = 0; kind < KINDS; kind++)
                if (!one_block(kind, s, below(2), r)) return 1;
            if (r % 64 == 0) {
                if (!one_image(s, below(2), r)) return 1;
                images++;
            }
        }
    }
    long g = 0, e = 0;
    for (int k = 0; k < KINDS; k++) g += good[k], e += error[k];
    printf("astc_parity: same: %ld rounds, seed %llu; %ld blocks decoded by both, %ld error blocks in both (%ld%% "
           "decoded;", rounds, (unsigned long long)seed, g, e, g * 100 / (g + e ? g + e : 1));
    for (int k = 0; k < KINDS; k++) {
        long n = good[k] + error[k];
        printf(" %s %ld%%", kinds[k], good[k] * 100 / (n ? n : 1));
    }
    printf("); %ld images\n", images);
    return 0;
}
