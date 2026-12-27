#include "za_check.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <unordered_set>
#include <vector>

#include "../lang.hpp"

namespace {

struct Sha {
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    unsigned char buf[64];
    size_t fill = 0;
    uint64_t total = 0;
    static uint32_t ror(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
    void block(const unsigned char *p) {
        static const uint32_t k[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
            0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
            0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
            0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
            0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
            0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
        uint32_t w[64];
        for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 | (uint32_t)p[i * 4 + 2] << 8 | p[i * 4 + 3];
        for (int i = 16; i < 64; i++) {
            uint32_t s0 = ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ (w[i - 15] >> 3), s1 = ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; i++) {
            uint32_t t1 = hh + (ror(e, 6) ^ ror(e, 11) ^ ror(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
            uint32_t t2 = (ror(a, 2) ^ ror(a, 13) ^ ror(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }
    void add(const unsigned char *p, size_t n) {
        total += n;
        while (n) {
            size_t c = std::min(n, 64 - fill);
            memcpy(buf + fill, p, c);
            fill += c; p += c; n -= c;
            if (fill == 64) { block(buf); fill = 0; }
        }
    }
    void finish(unsigned char out[32]) {
        uint64_t bits = total * 8;
        unsigned char pad = 0x80;
        add(&pad, 1);
        unsigned char z = 0;
        while (fill != 56) add(&z, 1);
        unsigned char l[8];
        for (int i = 0; i < 8; i++) l[i] = (unsigned char)(bits >> (56 - 8 * i));
        add(l, 8);
        for (int i = 0; i < 8; i++)
            for (int j = 0; j < 4; j++) out[i * 4 + j] = (unsigned char)(h[i] >> (24 - 8 * j));
    }
};

const unsigned char kIntro[64] = {
    0x9E, 0xC9, 0x9C, 0xD7, 0x0E, 0xD3, 0x3C, 0x44, 0xFB, 0x93, 0x03, 0xDC, 0xEB, 0x39, 0xB4, 0x2A, 0x19, 0x47,
    0xE9, 0x63, 0x4B, 0xA2, 0x33, 0x44, 0x16, 0xBF, 0x82, 0xA2, 0xBA, 0x63, 0x55, 0xB6, 0x3D, 0x9D, 0xF2, 0x4B,
    0x5F, 0x7B, 0x6A, 0xB2, 0x62, 0x1D, 0xC2, 0x1B, 0x68, 0xE5, 0xC8, 0xB5, 0x3A, 0x05, 0x90, 0x00, 0xE8, 0xA8,
    0x10, 0x3D, 0xE2, 0xEC, 0xF0, 0x0C, 0xB2, 0xED, 0x4F, 0x6D};
const unsigned char kOutro[64] = {
    0xD6, 0xC0, 0x1C, 0x59, 0x8B, 0xC8, 0xB8, 0xCB, 0x46, 0xE1, 0x53, 0xFC, 0x82, 0x8C, 0x75, 0x75, 0x13, 0xE0,
    0x45, 0xDF, 0x32, 0x69, 0x3C, 0x75, 0xF0, 0x59, 0xF8, 0xD9, 0xA2, 0x5F, 0xB2, 0x17, 0xE0, 0x80, 0x52, 0xDB,
    0xEA, 0x89, 0x73, 0x99, 0x75, 0x79, 0xAF, 0xCB, 0x2E, 0x80, 0x07, 0xE6, 0xF1, 0x26, 0xE0, 0x03, 0x0A, 0xE6,
    0x6F, 0xF6, 0x41, 0xBF, 0x7E, 0x59, 0xC2, 0xAE, 0x55, 0xFD};
// 128 bytes; the pad repeats every 127.
const unsigned char kPad[128] = {
    0xA0, 0x92, 0xD1, 0x06, 0x07, 0xDB, 0x32, 0xA1, 0xAE, 0x01, 0xF5, 0xC5, 0x1E, 0x84, 0x4F, 0xE3, 0x53, 0xCA,
    0x37, 0xF4, 0xA7, 0xB0, 0x4D, 0xA0, 0x18, 0xB7, 0xC2, 0x97, 0xDA, 0x5F, 0x53, 0x2B, 0x75, 0xFA, 0x48, 0x16,
    0xF8, 0xD4, 0x8A, 0x6F, 0x61, 0x05, 0xF4, 0xE2, 0xFD, 0x04, 0xB5, 0xA3, 0x0F, 0xFC, 0x44, 0x92, 0xCB, 0x32,
    0xE6, 0x1B, 0xB9, 0xB1, 0x2E, 0x01, 0xB0, 0x56, 0x53, 0x36, 0xD2, 0xD1, 0x50, 0x3D, 0xDE, 0x5B, 0x2E, 0x0E,
    0x52, 0xFD, 0xDF, 0x2F, 0x7B, 0xCA, 0x63, 0x50, 0xA4, 0x67, 0x5D, 0x23, 0x17, 0xC0, 0x52, 0xE1, 0xA6, 0x30,
    0x7C, 0x2B, 0xB6, 0x70, 0x36, 0x5B, 0x2A, 0x27, 0x69, 0x33, 0xF5, 0x63, 0x7B, 0x36, 0x3F, 0x26, 0x9B, 0xA3,
    0xED, 0x7A, 0x53, 0x00, 0xA4, 0x48, 0xB3, 0x50, 0x9E, 0x14, 0xA0, 0x52, 0xDE, 0x7E, 0x10, 0x2B, 0x1B, 0x77,
    0x6E, 0x00};

// The per-block stream: a xorshift32 seeded with the block key, read one byte at a time.
struct Rng {
    uint32_t s;
    int c = 0;
    explicit Rng(uint32_t seed) : s(seed) {
        for (uint32_t b = seed; b; b &= b - 1) advance();
    }
    void advance() {
        s ^= s << 2;
        s ^= s >> 15;
        s ^= s << 13;
    }
    unsigned char next() {
        unsigned char r = (unsigned char)(s >> (8 * c));
        if (++c == 4) { c = 0; advance(); }
        return r;
    }
};

// Bytes of one value of a type code; 0 for a code this format does not have. 1..3 are booleans (no data as a block,
// one byte as an array element).
unsigned type_size(unsigned t) {
    switch (t) {
    case 1: case 2: case 3: case 8: case 12: return 1;
    case 9: case 13: return 2;
    case 10: case 14: case 16: return 4;
    case 11: case 15: case 17: return 8;
    default: return 0;
    }
}

constexpr uint32_t kSaveRevision = 0x0926555A;
// Box, party, items, trainer, box names, Pokedex.
constexpr uint32_t kRequired[] = {0x0D66012C, 0x3AA1A9AD, 0x21C9BD44, 0xE3E89BD1, 0x19722C89, 0x2D87BE5C};
// main sizes of 1.0.0, 1.0.2, 2.0.0 and 2.0.1 (2.0.2 writes the 2.0.1 size).
constexpr uint64_t kKnownSizes[] = {0x2F3284, 0x2F3289, 0x309FA6, 0x309FB3};

// Walks every block of the unpadded body. Only headers are decoded (and the revision value): each block's stream
// depends on its own key, so the data can be skipped.
bool walk(const std::vector<unsigned char> &p, ZaCheck *out) {
    size_t o = 0;
    const size_t n = p.size();
    std::unordered_set<uint32_t> keys;
    while (o < n) {
        if (n - o < 5) return false;
        const uint32_t key = (uint32_t)p[o] | (uint32_t)p[o + 1] << 8 | (uint32_t)p[o + 2] << 16 | (uint32_t)p[o + 3] << 24;
        o += 4;
        Rng r(key);
        const unsigned type = p[o++] ^ r.next();
        uint64_t len = 0;
        if (type >= 1 && type <= 3) {
            len = 0;
        } else if (type == 4 || type == 5) {
            if (n - o < 4) return false;
            uint32_t count = 0;
            for (int i = 0; i < 4; i++) count |= (uint32_t)(p[o++] ^ r.next()) << (8 * i);
            len = count;
            if (type == 5) {
                if (o >= n) return false;
                const unsigned sub = p[o++] ^ r.next();
                if (!type_size(sub)) return false;
                len *= type_size(sub);
            }
        } else {
            len = type_size(type);
            if (!len) return false;
        }
        if (len > n - o) return false;
        if (key == kSaveRevision && type >= 8 && len <= 8) {
            uint64_t v = 0;
            for (unsigned i = 0; i < len; i++) v |= (uint64_t)(p[o + i] ^ r.next()) << (8 * i);
            out->revision = (long long)v;
        }
        o += (size_t)len;
        if (!keys.insert(key).second) return false;
    }
    out->blocks = keys.size();
    for (uint32_t k : kRequired)
        if (!keys.count(k)) return false;
    return true;
}

}  // namespace

std::string sha256_hex(const unsigned char *p, size_t n) {
    Sha s;
    s.add(p, n);
    unsigned char d[32];
    s.finish(d);
    char out[65];
    for (int i = 0; i < 32; i++) snprintf(out + i * 2, 3, "%02x", d[i]);
    return out;
}

ZaCheck za_check_bytes(const unsigned char *data, size_t n) {
    ZaCheck c;
    c.size = n;
    c.known_size = std::find(std::begin(kKnownSizes), std::end(kKnownSizes), (uint64_t)n) != std::end(kKnownSizes);
    if (n <= 32 || n > ((size_t)64 << 20)) {
        c.error = tr("неподходящий размер файла main", "the main file has the wrong size");
        return c;
    }
    Sha s;
    s.add(kIntro, sizeof kIntro);
    s.add(data, n - 32);
    s.add(kOutro, sizeof kOutro);
    unsigned char d[32];
    s.finish(d);
    if (memcmp(d, data + n - 32, 32) != 0) {
        c.error = tr("хеш не совпал: это не сохранение Pokémon Legends Z-A или оно повреждено",
                "hash mismatch: this is not a Pokémon Legends Z-A save or it is damaged");
        return c;
    }
    std::vector<unsigned char> body(data, data + n - 32);
    for (size_t i = 0; i < body.size(); i++) body[i] ^= kPad[i % 127];
    if (!walk(body, &c)) {
        c.error = tr("структура блоков не похожа на сохранение Pokémon Legends Z-A (повреждено или другая игра)",
                "the block structure does not look like a Pokémon Legends Z-A save (damaged or another game)");
        return c;
    }
    c.ok = true;
    return c;
}

ZaCheck za_check_main(const std::filesystem::path &main_file) {
    ZaCheck c;
    std::error_code ec;
    const auto size = std::filesystem::file_size(main_file, ec);
    std::ifstream in(main_file, std::ios::binary);
    if (ec || !in || size > ((uintmax_t)64 << 20)) {
        c.error = tr("файл main не читается или слишком большой", "the main file cannot be read or is too large");
        return c;
    }
    std::vector<unsigned char> raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return za_check_bytes(raw.data(), raw.size());
}
