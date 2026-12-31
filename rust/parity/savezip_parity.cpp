// The save archives (slots/zip.cpp) and the check of a save (slots/za_check.cpp): C++ against Rust.
// Built and fed by savezip_parity.py. Usage: savezip_parity <corpus> <work folder> <save rounds> <seed>
// corpus: archives one after another, each a u32 length and its bytes.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#endif

#include "../../launcher-lumen/lang.hpp"
#include "../../launcher-lumen/slots/za_check.hpp"
#include "../../launcher-lumen/slots/zip.hpp"

namespace fs = std::filesystem;

// The C++ files under names of their own; their headers are already in, so only the functions move.
#define zip_extract old_zip_extract
#define zip_write old_zip_write
#define crc32_of old_crc32_of
uint32_t crc32_of(const unsigned char *p, size_t n, uint32_t crc = 0);
#include "../../launcher-lumen/slots/zip.cpp"
#undef zip_extract
#undef zip_write
#undef crc32_of
#define sha256_hex old_sha256_hex
#define za_check_bytes old_za_check_bytes
#define za_check_main old_za_check_main
#include "../../launcher-lumen/slots/za_check.cpp"
#undef sha256_hex
#undef za_check_bytes
#undef za_check_main

static std::mt19937_64 rng;
static uint32_t rnd(uint32_t n) { return n ? (uint32_t)(rng() % n) : 0; }

[[noreturn]] static void fail(const std::string &what) {
    printf("FAIL %s\n", what.c_str());
    exit(1);
}

static std::string slurp(const fs::path &p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

static std::map<std::string, std::string> tree(const fs::path &root) {
    std::map<std::string, std::string> t;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
        t[it->path().lexically_relative(root).generic_u8string()] = it->is_directory() ? "/" : "=" + slurp(it->path());
    return t;
}

// The reason without the folder names, which differ between the two sides.
static std::string plain(std::string s, const fs::path &dir) {
    const std::string d = dir.u8string();
    for (size_t at; (at = s.find(d)) != std::string::npos;) s.replace(at, d.size(), "<dir>");
    return s;
}

static bool strict_utf8(const std::string &s) {   // what str::from_utf8 takes
    for (size_t i = 0; i < s.size();) {
        const auto b = [&](size_t k) { return i + k < s.size() ? (unsigned char)s[i + k] : 0; };
        const unsigned c = b(0);
        const int n = c < 0x80 ? 1 : c >= 0xC2 && c < 0xE0 ? 2 : c >= 0xE0 && c < 0xF0 ? 3 : c >= 0xF0 && c < 0xF5 ? 4 : 0;
        if (!n) return false;
        for (int k = 1; k < n; k++)
            if ((b(k) & 0xC0) != 0x80) return false;
        if ((c == 0xE0 && b(1) < 0xA0) || (c == 0xED && b(1) > 0x9F) || (c == 0xF0 && b(1) < 0x90) || (c == 0xF4 && b(1) > 0x8F))
            return false;
        i += n;
    }
    return true;
}

// An entry name on which the two sides are meant to differ: bytes that look like UTF-8 but are none (C++ takes them on
// Linux and stops with a conversion error on Windows; Rust reads them as Latin-1), or a zero byte (Rust refuses).
static bool odd_names(const std::string &z) {
    for (size_t at = 0; (at = z.find("PK\1\2", at)) != std::string::npos; at++) {
        if (at + 46 > z.size()) break;
        const std::string name = z.substr(at + 46, rd16((const unsigned char *)&z[at + 28]));
        if ((valid_utf8(name) && !strict_utf8(name)) || name.find('\0') != std::string::npos) return true;
    }
    return false;
}

static int archives(const char *corpus, const fs::path &work) {
    std::ifstream in(corpus, std::ios::binary);
    long good = 0, bad = 0, odd = 0;
    std::map<std::string, long> why;
    lang::english = true;
    for (uint32_t n; in.read((char *)&n, 4);) {
        std::string z(n, 0);
        in.read(&z[0], n);
        if (odd_names(z)) {
            odd++;
            continue;
        }
        const fs::path file = work / "a.zip", a = work / "old", b = work / "new";
        std::ofstream(file, std::ios::binary | std::ios::trunc) << z;
        fs::remove_all(a), fs::remove_all(b);
        std::string ea, eb;
        const bool ra = old_zip_extract(file, a, &ea), rb = zip_extract(file, b, &eb);
        ea = plain(ea, a), eb = plain(eb, b);
        if (ra != rb || ea != eb || tree(a) != tree(b)) {
            fs::copy_file(file, work / "different.zip", fs::copy_options::overwrite_existing);
            fail("archive " + std::to_string(good + bad + odd) + " (kept as different.zip): old " + std::to_string(ra) + " '" + ea +
                 "', new " + std::to_string(rb) + " '" + eb + "'" + (tree(a) != tree(b) ? ", the files differ" : ""));
        }
        ra ? good++ : bad++;
        if (!ra) why[ea.substr(0, std::min(ea.find(':'), std::min(ea.find(" in file "), ea.find(" <dir>"))))]++;
    }
    printf("savezip_parity: same; %ld archives unpacked by both, %ld refused by both, %ld left out for odd names\n", good, bad, odd);
    for (const auto &w : why) printf("  %6ld %s\n", w.second, w.first.c_str());
    return good && bad ? 0 : 1;
}

static void written(const fs::path &work) {   // the export: byte for byte (both in the same two seconds)
    for (int round = 0; round < 200; round++) {
        std::vector<ZipItem> items;
        for (uint32_t k = rnd(6); k; k--) {
            ZipItem i;
            i.name = "save/" + std::to_string(rnd(1000)) + (rnd(2) ? "/имя" : "");
            for (uint32_t c = rnd(5000); c; c--) i.data.push_back((char)rnd(256));
            if (rnd(2)) {
                i.src = work / ("src" + std::to_string(k));
                std::ofstream(i.src, std::ios::binary | std::ios::trunc) << i.data;
                if (!rnd(12)) fs::remove(i.src);
            }
            items.push_back(i);
        }
        const fs::path a = work / "w-old.zip", b = work / "w-new.zip";
        fs::remove(a), fs::remove(b);
        std::string ea, eb;
        bool same = false;
        for (int attempt = 0; attempt < 5 && !same; attempt++) {   // the clock may tick between the two
            fs::remove(a), fs::remove(b);
            const bool ra = old_zip_write(a, items, &ea), rb = zip_write(b, items, &eb);
            same = ra == rb && ea == eb && slurp(a) == slurp(b);
        }
        if (!same) fail("zip_write round " + std::to_string(round) + ": '" + ea + "' '" + eb + "'");
        if (fs::exists(a) && (old_zip_write(a, items, &ea) || zip_write(a, items, &eb) || ea != eb)) fail("zip_write over a file");
        if (fs::exists(work / "w-new.zip.tmp")) fail("zip_write leaves its temp file");
    }
}

static void put32(std::vector<unsigned char> &o, uint32_t v) { for (int i = 0; i < 4; i++) o.push_back((unsigned char)(v >> 8 * i)); }

static std::vector<unsigned char> save() {
    std::vector<unsigned char> b;
    std::vector<uint32_t> keys(std::begin(kRequired), std::end(kRequired));
    if (!rnd(6)) keys.erase(keys.begin() + rnd((uint32_t)keys.size()));
    if (rnd(4)) keys.push_back(kSaveRevision);
    for (uint32_t k = rnd(12); k; k--) keys.push_back((uint32_t)rng());
    if (!rnd(12)) keys.push_back(keys[rnd((uint32_t)keys.size())]);
    std::shuffle(keys.begin(), keys.end(), rng);
    for (uint32_t key : keys) {
        put32(b, key);
        Rng r(key);
        const unsigned type = rnd(40) ? 1 + rnd(17) : rnd(256);
        b.push_back((unsigned char)(type ^ r.next()));
        uint64_t len = type_size(type);
        if (type >= 1 && type <= 3) len = 0;
        if (type == 4 || type == 5) {
            uint32_t count = rnd(60) ? rnd(40) : (uint32_t)rng();
            for (int i = 0; i < 4; i++) b.push_back((unsigned char)((count >> 8 * i) ^ r.next()));
            len = count;
            if (type == 5) {
                const unsigned sub = rnd(40) ? 1 + rnd(17) : rnd(256);
                b.push_back((unsigned char)(sub ^ r.next()));
                len *= type_size(sub);
            }
        }
        for (uint64_t i = 0; i < std::min<uint64_t>(len, 400); i++) b.push_back((unsigned char)rnd(256));
    }
    for (uint32_t k = rnd(12) ? 0 : 1 + rnd(5); k; k--) b.push_back((unsigned char)rnd(256));
    if (!rnd(12)) b.resize(rnd((uint32_t)b.size() + 1));
    for (size_t i = 0; i < b.size(); i++) b[i] ^= kPad[i % 127];
    Sha s;
    s.add(kIntro, 64), s.add(b.data(), b.size()), s.add(kOutro, 64);
    unsigned char d[32];
    s.finish(d);
    b.insert(b.end(), d, d + 32);
    if (!rnd(12)) b[rnd((uint32_t)b.size())] ^= (unsigned char)(1 + rnd(255));
    return b;
}

static void saves(long rounds, const fs::path &work) {
    long good = 0, bad = 0;
    auto same = [](const ZaCheck &a, const ZaCheck &b) {
        return a.ok == b.ok && a.error == b.error && a.size == b.size && a.known_size == b.known_size && a.revision == b.revision &&
               a.blocks == b.blocks;
    };
    for (long r = 0; r < rounds; r++) {
        std::vector<unsigned char> s = save();
        if (!rnd(200)) s.assign(kKnownSizes[rnd(4)], 0);
        if (!rnd(200)) s.resize(rnd(34));
        lang::english = rnd(2);
        const ZaCheck a = old_za_check_bytes(s.data(), s.size()), b = za_check_bytes(s.data(), s.size());
        if (!same(a, b)) fail("za_check_bytes round " + std::to_string(r) + ": '" + a.error + "' '" + b.error + "'");
        if (old_sha256_hex(s.data(), s.size()) != sha256_hex(s.data(), s.size())) fail("sha256_hex");
        if (old_crc32_of(s.data(), s.size(), (uint32_t)r) != crc32_of(s.data(), s.size(), (uint32_t)r)) fail("crc32_of");
        a.ok ? good++ : bad++;
        if (r % 50) continue;
        const fs::path f = work / "main";
        std::ofstream(f, std::ios::binary | std::ios::trunc).write((const char *)s.data(), (std::streamsize)s.size());
        if (!same(old_za_check_main(f), za_check_main(f))) fail("za_check_main");
    }
    for (const fs::path &p : {work / "none", fs::path()})
        if (!same(old_za_check_main(p), za_check_main(p))) fail("za_check_main of no file");
    printf("savezip_parity: same; %ld saves accepted by both, %ld refused by both\n", good, bad);
    if (!good || !bad) fail("one of the two kinds of save never came up");
}

int main(int argc, char **argv) {
    if (argc < 5) return 2;
    const fs::path work = fs::u8path(argv[2]);
    fs::create_directories(work);
    rng.seed(strtoull(argv[4], nullptr, 0));
    saves(atol(argv[3]), work);
    written(work);
    return archives(argv[1], work);
}
