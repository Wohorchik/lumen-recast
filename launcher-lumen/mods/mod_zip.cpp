#include "mod_zip.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <memory>
#ifdef _WIN32
#include <windows.h>
#endif

#include "../slots/zip.hpp"   // crc32_of

namespace fs = std::filesystem;

namespace {

uint16_t rd16(const uint8_t *p) { return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8)); }
uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32); }

bool seek64(FILE *f, uint64_t off) {
#ifdef _WIN32
    return _fseeki64(f, (long long)off, SEEK_SET) == 0;
#else
    return fseeko(f, (off_t)off, SEEK_SET) == 0;
#endif
}
// Up to n bytes at off; -1 on a failed seek or read.
int64_t read_at(FILE *f, void *buf, size_t n, uint64_t off) {
    if (!seek64(f, off)) return -1;
    size_t got = fread(buf, 1, n, f);
    return ferror(f) ? -1 : (int64_t)got;
}
bool read_exact(FILE *f, void *buf, size_t n, uint64_t off) { return read_at(f, buf, n, off) == (int64_t)n; }

FILE *open_file(const fs::path &p, const char *mode) {
#ifdef _WIN32
    wchar_t m[8] = {};
    for (int i = 0; mode[i] && i < 7; i++) m[i] = (wchar_t)mode[i];
    return _wfopen(p.c_str(), m);
#else
    return fopen(p.c_str(), mode);
#endif
}

bool valid_utf8(const std::string &s) {
    for (size_t i = 0; i < s.size();) {
        unsigned char c = (unsigned char)s[i];
        int n = c < 0x80 ? 0 : (c >> 5) == 6 ? 1 : (c >> 4) == 14 ? 2 : (c >> 3) == 30 ? 3 : -1;
        if (n < 0) return false;
        for (int k = 1; k <= n; k++)
            if (i + k >= s.size() || ((unsigned char)s[i + k] >> 6) != 2) return false;
        i += n + 1;
    }
    return true;
}

// A name without the UTF-8 flag that is not UTF-8 is in the packer's console code page (866 on Russian Windows).
std::string local_to_utf8(const std::string &s) {
#ifdef _WIN32
    int wn = MultiByteToWideChar(CP_OEMCP, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(wn > 0 ? wn : 0, 0);
    if (wn > 0) MultiByteToWideChar(CP_OEMCP, 0, s.data(), (int)s.size(), &w[0], wn);
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string o(n > 0 ? n : 0, 0);
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &o[0], n, nullptr, nullptr);
    return o;
#else
    std::string o;
    for (unsigned char c : s) {
        if (c < 0x80) o.push_back((char)c);
        else o.push_back((char)(0xC0 | (c >> 6))), o.push_back((char)(0x80 | (c & 0x3F)));
    }
    return o;
#endif
}

void parse_zip64_extra(const uint8_t *extra, uint16_t extra_len, uint64_t *uncomp, uint64_t *comp, uint64_t *off) {
    size_t pos = 0;
    while (pos + 4 <= extra_len) {
        uint16_t id = rd16(extra + pos), sz = rd16(extra + pos + 2);
        pos += 4;
        if (pos + sz > extra_len) break;
        if (id == 0x0001u) {
            size_t ep = 0;
            if (*uncomp == 0xFFFFFFFFull && ep + 8 <= sz) { *uncomp = rd64(extra + pos + ep); ep += 8; }
            if (*comp == 0xFFFFFFFFull && ep + 8 <= sz) { *comp = rd64(extra + pos + ep); ep += 8; }
            if (*off == 0xFFFFFFFFull && ep + 8 <= sz) { *off = rd64(extra + pos + ep); ep += 8; }
            break;
        }
        pos += sz;
    }
}

// ---- RFC 1951 Deflate inflater with 32 KiB sliding window
#define IN_BUF_SIZE 65536u
#define WIN_SIZE 32768u
#define MAX_BITS 15
#define FAST_BITS 9

typedef struct {
    uint16_t fast[1u << FAST_BITS];
    uint16_t counts[MAX_BITS + 1];
    uint16_t syms[288];
    int max_len;
} Huff;

typedef struct {
    FILE *f;
    FILE *out;
    uint64_t cur_off, rem;
    uint8_t in_buf[IN_BUF_SIZE];
    uint32_t in_pos, in_len;
    uint64_t bit_buf;
    int bit_cnt;
    uint8_t win[WIN_SIZE];
    uint32_t win_pos;
    uint64_t written, limit;
    uint32_t crc;
    ModZipStatus error;   // ModZipStatus::ok while all is well
    const std::function<bool(uint64_t)> *wrote;
} Inflate;

static int in_byte(Inflate *s) {
    if (s->in_pos >= s->in_len) {
        if (!s->rem) return -1;
        uint32_t want = s->rem > IN_BUF_SIZE ? IN_BUF_SIZE : (uint32_t)s->rem;
        int64_t got = read_at(s->f, s->in_buf, want, s->cur_off);
        if (got <= 0) { s->error = ModZipStatus::io; return -1; }
        s->cur_off += (uint64_t)got;
        s->rem -= (uint64_t)got;
        s->in_pos = 0;
        s->in_len = (uint32_t)got;
    }
    return s->in_buf[s->in_pos++];
}

static void fill_bits(Inflate *s, int n) {
    while (s->bit_cnt < n) {
        int b = in_byte(s);
        if (b < 0) break;
        s->bit_buf |= (uint64_t)(unsigned)b << s->bit_cnt;
        s->bit_cnt += 8;
    }
}

static void drop_bits(Inflate *s, int n) {
    s->bit_buf >>= n;
    s->bit_cnt -= n;
}

static uint32_t get_bits(Inflate *s, int n) {
    if (!n) return 0;
    if (s->bit_cnt < n) fill_bits(s, n);
    if (s->bit_cnt < n) { s->error = ModZipStatus::corrupt; return 0; }
    uint32_t v = (uint32_t)(s->bit_buf & ((1ull << n) - 1ull));
    s->bit_buf >>= n;
    s->bit_cnt -= n;
    return v;
}

static int out_flush(Inflate *s) {
    if (!s->win_pos) return 1;
    s->crc = crc32_of(s->win, s->win_pos, s->crc);
    if (fwrite(s->win, 1, s->win_pos, s->out) != s->win_pos) {
        s->error = ModZipStatus::io;
        return 0;
    }
    if (!(*s->wrote)(s->win_pos)) {
        s->error = ModZipStatus::cancelled;
        return 0;
    }
    s->win_pos = 0;
    return 1;
}

static int emit_byte(Inflate *s, uint8_t b) {
    if (s->written >= s->limit) { s->error = ModZipStatus::corrupt; return 0; }
    s->win[s->win_pos++] = b;
    s->written++;
    if (s->win_pos == WIN_SIZE && !out_flush(s)) return 0;
    return 1;
}

static uint16_t bitrev(uint16_t x, int n) {
    uint16_t r = 0;
    for (int i = 0; i < n; i++) {
        r = (uint16_t)((r << 1) | (x & 1));
        x >>= 1;
    }
    return r;
}

static int huff_build(Huff *h, const uint8_t *lens, int nsyms) {
    memset(h->counts, 0, sizeof h->counts);
    memset(h->fast, 0, sizeof h->fast);
    h->max_len = 0;
    for (int i = 0; i < nsyms; i++) {
        if (lens[i] > MAX_BITS) return 0;
        if (lens[i]) {
            h->counts[lens[i]]++;
            if (lens[i] > h->max_len) h->max_len = lens[i];
        }
    }
    if (!h->max_len) return 1;   // empty tree allowed for unused distance table
    int left = 1;
    for (int len = 1; len <= MAX_BITS; len++) {
        left <<= 1;
        left -= h->counts[len];
        if (left < 0) return 0;   // oversubscribed
    }
    uint16_t offs[MAX_BITS + 1] = {0};
    for (int len = 1; len < MAX_BITS; len++) offs[len + 1] = (uint16_t)(offs[len] + h->counts[len]);
    uint16_t next_code[MAX_BITS + 1] = {0};
    uint16_t code = 0;
    for (int len = 1; len <= MAX_BITS; len++) {
        code = (uint16_t)((code + h->counts[len - 1]) << 1);
        next_code[len] = code;
    }
    for (int sym = 0; sym < nsyms; sym++) {
        int len = lens[sym];
        if (!len) continue;
        h->syms[offs[len]++] = (uint16_t)sym;
        if (len <= FAST_BITS) {
            uint16_t rev = bitrev(next_code[len]++, len);
            uint16_t val = (uint16_t)((len << 12) | sym);
            for (uint32_t k = rev; k < (1u << FAST_BITS); k += (1u << len)) h->fast[k] = val;
        }
    }
    return 1;
}

static int huff_decode(Inflate *s, const Huff *h) {
    if (!h->max_len) { s->error = ModZipStatus::corrupt; return -1; }
    if (s->bit_cnt < FAST_BITS) fill_bits(s, FAST_BITS);
    if (s->bit_cnt > 0) {
        uint32_t p = (uint32_t)(s->bit_buf & ((1u << FAST_BITS) - 1u));
        uint16_t f = h->fast[p];
        if (f) {
            int len = f >> 12;
            if (len <= s->bit_cnt) {
                drop_bits(s, len);
                return f & 0x0FFFu;
            }
        }
    }
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= MAX_BITS; len++) {
        if (s->bit_cnt < 1) fill_bits(s, 1);
        if (s->bit_cnt < 1) { s->error = ModZipStatus::corrupt; return -1; }
        code |= (int)(s->bit_buf & 1u);
        drop_bits(s, 1);
        int count = h->counts[len];
        if (code - count < first) return h->syms[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    s->error = ModZipStatus::corrupt;
    return -1;
}

static int decode_codes(Inflate *s, const Huff *lit, const Huff *dist) {
    static const uint16_t len_base[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
    };
    static const uint8_t len_ext[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
    };
    static const uint16_t dist_base[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
    };
    static const uint8_t dist_ext[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
    };
    for (;;) {
        int sym = huff_decode(s, lit);
        if (sym < 0) return 0;
        if (sym < 256) {
            if (!emit_byte(s, (uint8_t)sym)) return 0;
        } else if (sym == 256) {
            return 1;
        } else {
            sym -= 257;
            if (sym >= 29) { s->error = ModZipStatus::corrupt; return 0; }
            uint32_t length = len_base[sym] + get_bits(s, len_ext[sym]);
            if (s->error != ModZipStatus::ok) return 0;
            int dsym = huff_decode(s, dist);
            if (dsym < 0 || dsym >= 30) { s->error = ModZipStatus::corrupt; return 0; }
            uint32_t d = dist_base[dsym] + get_bits(s, dist_ext[dsym]);
            if (s->error != ModZipStatus::ok || d == 0 || d > s->written || d > WIN_SIZE) { s->error = ModZipStatus::corrupt; return 0; }
            for (uint32_t i = 0; i < length; i++) {
                uint8_t b = s->win[(s->win_pos + WIN_SIZE - d) & (WIN_SIZE - 1)];
                if (!emit_byte(s, b)) return 0;
            }
        }
    }
}

static int inflate_stream(Inflate *s) {
    static const uint8_t cl_order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    Huff lit, dist;
    int last = 0;
    while (!last) {
        last = (int)get_bits(s, 1);
        uint32_t type = get_bits(s, 2);
        if (s->error != ModZipStatus::ok) return 0;
        if (type == 0) {
            int skip = s->bit_cnt & 7;
            if (skip) drop_bits(s, skip);
            uint32_t len = get_bits(s, 16);
            uint32_t nlen = get_bits(s, 16);
            if (s->error != ModZipStatus::ok || (len ^ 0xFFFFu) != nlen) { s->error = ModZipStatus::corrupt; return 0; }
            for (uint32_t i = 0; i < len; i++) {
                uint32_t b = get_bits(s, 8);
                if (s->error != ModZipStatus::ok || !emit_byte(s, (uint8_t)b)) return 0;
            }
        } else if (type == 1) {
            uint8_t ll[288], dl[32];
            for (int i = 0; i <= 143; i++) ll[i] = 8;
            for (int i = 144; i <= 255; i++) ll[i] = 9;
            for (int i = 256; i <= 279; i++) ll[i] = 7;
            for (int i = 280; i <= 287; i++) ll[i] = 8;
            for (int i = 0; i < 32; i++) dl[i] = 5;
            if (!huff_build(&lit, ll, 288) || !huff_build(&dist, dl, 32) || !decode_codes(s, &lit, &dist))
                return 0;
        } else if (type == 2) {
            int hlit = (int)get_bits(s, 5) + 257;
            int hdist = (int)get_bits(s, 5) + 1;
            int hclen = (int)get_bits(s, 4) + 4;
            if (s->error != ModZipStatus::ok || hlit > 286 || hdist > 30) { s->error = ModZipStatus::corrupt; return 0; }
            uint8_t cl[19] = {0};
            for (int i = 0; i < hclen; i++) cl[cl_order[i]] = (uint8_t)get_bits(s, 3);
            if (s->error != ModZipStatus::ok) return 0;
            Huff ch;
            if (!huff_build(&ch, cl, 19)) { s->error = ModZipStatus::corrupt; return 0; }
            uint8_t lens[320] = {0};
            int total = hlit + hdist, idx = 0;
            while (idx < total) {
                int sym = huff_decode(s, &ch);
                if (sym < 0) return 0;
                if (sym < 16) {
                    lens[idx++] = (uint8_t)sym;
                } else {
                    uint8_t val = 0;
                    int rep = 0;
                    if (sym == 16) {
                        if (!idx) { s->error = ModZipStatus::corrupt; return 0; }
                        val = lens[idx - 1];
                        rep = (int)get_bits(s, 2) + 3;
                    } else if (sym == 17) {
                        rep = (int)get_bits(s, 3) + 3;
                    } else {
                        rep = (int)get_bits(s, 7) + 11;
                    }
                    if (s->error != ModZipStatus::ok || idx + rep > total) { s->error = ModZipStatus::corrupt; return 0; }
                    while (rep--) lens[idx++] = val;
                }
            }
            if (!lens[256] || !huff_build(&lit, lens, hlit) || !huff_build(&dist, lens + hlit, hdist) ||
                !decode_codes(s, &lit, &dist))
                return 0;
        } else {
            s->error = ModZipStatus::corrupt;
            return 0;
        }
    }
    return out_flush(s);
}

}  // namespace

ModZip::~ModZip() {
    if (f_) fclose(f_);
}

ModZipStatus ModZip::open(const fs::path &path, uint64_t max_entries) {
    std::error_code ec;
    const uintmax_t fsize = fs::file_size(path, ec);
    if (ec) return ModZipStatus::io;
    if (fsize < 22) return ModZipStatus::corrupt;
    f_ = open_file(path, "rb");
    if (!f_) return ModZipStatus::io;
    size_ = fsize;

    const size_t tail_len = (size_t)std::min<uint64_t>(fsize, 65536 + 22);
    const uint64_t tail_off = fsize - tail_len;
    std::vector<uint8_t> tail(tail_len);
    if (!read_exact(f_, tail.data(), tail_len, tail_off)) return ModZipStatus::io;
    size_t eocd = SIZE_MAX;
    for (size_t i = tail_len - 22;; i--) {
        if (rd32(&tail[i]) == 0x06054B50u && i + 22 + rd16(&tail[i + 20]) == tail_len) {
            eocd = i;
            break;
        }
        if (!i) break;
    }
    if (eocd == SIZE_MAX) return ModZipStatus::corrupt;
    uint64_t count = rd16(&tail[eocd + 10]), cd_size = rd32(&tail[eocd + 12]), cd_off = rd32(&tail[eocd + 16]);
    const uint64_t eocd_abs = tail_off + eocd;
    if (eocd_abs >= 20 && (count == 0xFFFF || cd_size == 0xFFFFFFFFull || cd_off == 0xFFFFFFFFull)) {
        uint8_t loc[20], z64[56];
        if (!read_exact(f_, loc, 20, eocd_abs - 20)) return ModZipStatus::io;
        if (rd32(loc) == 0x07064B50u) {
            const uint64_t at = rd64(loc + 8);
            if (at > fsize || fsize - at < 56 || !read_exact(f_, z64, 56, at) || rd32(z64) != 0x06064B50u)
                return ModZipStatus::corrupt;
            count = rd64(z64 + 32);
            cd_size = rd64(z64 + 40);
            cd_off = rd64(z64 + 48);
        }
    }
    if (count > max_entries || cd_size > (64u << 20)) return ModZipStatus::too_big;
    if (cd_off > fsize || cd_size > fsize - cd_off) return ModZipStatus::corrupt;
    std::vector<uint8_t> cd((size_t)cd_size);
    if (cd_size && !read_exact(f_, cd.data(), cd.size(), cd_off)) return ModZipStatus::io;

    size_t pos = 0;
    for (uint64_t i = 0; i < count; i++) {
        if (pos + 46 > cd.size() || rd32(&cd[pos]) != 0x02014B50u) return ModZipStatus::corrupt;
        const uint8_t *h = &cd[pos];
        const uint16_t flags = rd16(h + 8), name_len = rd16(h + 28), extra_len = rd16(h + 30), comm_len = rd16(h + 32);
        if (pos + 46 + name_len + extra_len + comm_len > cd.size()) return ModZipStatus::corrupt;
        ModZipEntry e;
        e.method = rd16(h + 10);
        e.crc32 = rd32(h + 16);
        e.comp_size = rd32(h + 20);
        e.uncomp_size = rd32(h + 24);
        e.local_off = rd32(h + 42);
        e.encrypted = flags & 1u;
        e.is_link = (h[5] == 3 || h[5] == 19) && ((rd32(h + 38) >> 16) & 0xF000u) == 0xA000u;
        if (extra_len) parse_zip64_extra(h + 46 + name_len, extra_len, &e.uncomp_size, &e.comp_size, &e.local_off);
        e.name.assign((const char *)h + 46, name_len);
        if (!valid_utf8(e.name)) e.name = local_to_utf8(e.name);
        for (char &c : e.name)
            if (c == '\\') c = '/';
        e.is_dir = !e.name.empty() && e.name.back() == '/';
        pos += 46 + (size_t)name_len + extra_len + comm_len;
        entries_.push_back(std::move(e));
    }
    return ModZipStatus::ok;
}

ModZipStatus ModZip::extract(size_t i, const fs::path &dest, const std::function<bool(uint64_t)> &wrote) {
    if (i >= entries_.size()) return ModZipStatus::io;
    const ModZipEntry &e = entries_[i];
    if (e.encrypted || (e.method != 0 && e.method != 8)) return ModZipStatus::unsupported;
    uint8_t lfh[30];
    if (e.local_off > size_ || size_ - e.local_off < 30 || !read_exact(f_, lfh, 30, e.local_off) ||
        rd32(lfh) != 0x04034B50u)
        return ModZipStatus::corrupt;
    const uint64_t data_off = e.local_off + 30u + rd16(lfh + 26) + rd16(lfh + 28);
    if (data_off > size_ || e.comp_size > size_ - data_off) return ModZipStatus::corrupt;

    std::error_code ec;
    if (fs::exists(dest, ec)) return ModZipStatus::io;
    FILE *out = open_file(dest, "wb");
    if (!out) return ModZipStatus::io;
    uint32_t crc = 0;
    ModZipStatus st = ModZipStatus::ok;
    if (e.method == 0) {
        std::vector<uint8_t> buf(65536);
        if (e.comp_size != e.uncomp_size) st = ModZipStatus::corrupt;
        for (uint64_t rem = e.comp_size, off = data_off; st == ModZipStatus::ok && rem;) {
            const size_t chunk = (size_t)std::min<uint64_t>(rem, buf.size());
            if (!read_exact(f_, buf.data(), chunk, off) || fwrite(buf.data(), 1, chunk, out) != chunk)
                st = ModZipStatus::io;
            else if (!wrote(chunk))
                st = ModZipStatus::cancelled;
            crc = crc32_of(buf.data(), chunk, crc);
            off += chunk;
            rem -= chunk;
        }
    } else {
        std::unique_ptr<Inflate> s(new Inflate());
        s->f = f_;
        s->out = out;
        s->cur_off = data_off;
        s->rem = e.comp_size;
        s->limit = e.uncomp_size;   // never more than the directory said: the size checks hold
        s->wrote = &wrote;
        if (!inflate_stream(s.get())) st = s->error != ModZipStatus::ok ? s->error : ModZipStatus::corrupt;
        else if (s->written != e.uncomp_size) st = ModZipStatus::corrupt;
        crc = s->crc;
    }
    if (fclose(out) != 0 && st == ModZipStatus::ok) st = ModZipStatus::io;
    if (st == ModZipStatus::ok && crc != e.crc32) st = ModZipStatus::crc;
    if (st != ModZipStatus::ok) fs::remove(dest, ec);
    return st;
}
