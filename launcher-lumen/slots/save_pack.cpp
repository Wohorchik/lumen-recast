#include "save_pack.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <chrono>
#include <fstream>
#include <vector>

#include "zip.hpp"

namespace fs = std::filesystem;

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
    0x9E, 0xC9, 0x9C, 0xD7, 0x0E, 0xD3, 0x3C, 0x44, 0xFB, 0x93, 0x03, 0xDC, 0xEB, 0x39, 0xB4, 0x2A, 0x19, 0x47, 0xE9, 0x63, 0x4B, 0xA2,
    0x33, 0x44, 0x16, 0xBF, 0x82, 0xA2, 0xBA, 0x63, 0x55, 0xB6, 0x3D, 0x9D, 0xF2, 0x4B, 0x5F, 0x7B, 0x6A, 0xB2, 0x62, 0x1D, 0xC2, 0x1B,
    0x68, 0xE5, 0xC8, 0xB5, 0x3A, 0x05, 0x90, 0x00, 0xE8, 0xA8, 0x10, 0x3D, 0xE2, 0xEC, 0xF0, 0x0C, 0xB2, 0xED, 0x4F, 0x6D};
const unsigned char kOutro[64] = {
    0xD6, 0xC0, 0x1C, 0x59, 0x8B, 0xC8, 0xB8, 0xCB, 0x46, 0xE1, 0x53, 0xFC, 0x82, 0x8C, 0x75, 0x75, 0x13, 0xE0, 0x45, 0xDF,
    0x32, 0x69, 0x3C, 0x75, 0xF0, 0x59, 0xF8, 0xD9, 0xA2, 0x5F, 0xB2, 0x17, 0xE0, 0x80, 0x52, 0xDB, 0xEA, 0x89, 0x73, 0x99,
    0x75, 0x79, 0xAF, 0xCB, 0x2E, 0x80, 0x07, 0xE6, 0xF1, 0x26, 0xE0, 0x03, 0x0A, 0xE6, 0x6F, 0xF6, 0x41, 0xBF, 0x7E, 0x59,
    0xC2, 0xAE, 0x55, 0xFD};

std::string lower_path(const fs::path &p) {
    std::string s = p.generic_u8string();
    for (char &c : s) c = (char)tolower((unsigned char)c);
    return s;
}

// "key": "value" in a flat JSON text; "" when absent.
std::string json_str(const std::string &j, const std::string &key) {
    size_t k = j.find("\"" + key + "\"");
    if (k == std::string::npos) return "";
    size_t c = j.find(':', k);
    if (c == std::string::npos) return "";
    size_t a = j.find_first_of("\"0123456789", c);
    if (a == std::string::npos) return "";
    if (j[a] == '"') {
        size_t e = j.find('"', a + 1);
        return e == std::string::npos ? "" : j.substr(a + 1, e - a - 1);
    }
    size_t e = a;
    while (e < j.size() && isdigit((unsigned char)j[e])) e++;
    return j.substr(a, e - a);
}

struct Cand {
    fs::path dir;
    int depth;
    bool title;
    fs::file_time_type mtime;
};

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

bool za_main_valid(const fs::path &main_file) {
    std::ifstream in(main_file, std::ios::binary);
    if (!in) return false;
    std::vector<unsigned char> raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (raw.size() <= 32 || raw.size() > ((size_t)256 << 20)) return false;
    Sha s;
    s.add(kIntro, 64);
    s.add(raw.data(), raw.size() - 32);
    s.add(kOutro, 64);
    unsigned char d[32];
    s.finish(d);
    return memcmp(d, raw.data() + raw.size() - 32, 32) == 0;
}

bool resolve_save_source(const fs::path &src, const fs::path &tmp_parent, SaveSource *out, std::string *err) {
    *out = SaveSource{};
    std::error_code ec;
    auto fail = [&](const std::string &m) {
        if (!out->temp.empty()) fs::remove_all(out->temp, ec);
        out->temp.clear();
        if (err) *err = m;
        return false;
    };
    fs::path scan = src;
    bool zip = false;
    if (fs::is_regular_file(src, ec)) {
        std::string ext = lower_path(src.extension());
        if (ext == ".zip") {
            zip = true;
            out->temp = tmp_parent / ("unzip-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
            fs::remove_all(out->temp, ec);
            std::string zerr;
            if (!zip_extract(src, out->temp, &zerr)) return fail("не удалось распаковать ZIP: " + zerr);
            scan = out->temp;
        } else if (src.filename() == "main") {
            scan = src.parent_path();
        } else {
            return fail("нужна папка, ZIP или файл main");
        }
    } else if (!fs::is_directory(src, ec)) {
        return fail("папка или файл не найдены");
    }

    // Manifest of our own format (only at the top of the scanned folder).
    std::string manifest;
    {
        std::ifstream m(scan / "manifest.json", std::ios::binary);
        if (m) manifest.assign((std::istreambuf_iterator<char>(m)), std::istreambuf_iterator<char>());
    }
    const bool lumen = json_str(manifest, "format") == "LumenSave";

    std::vector<Cand> valid;
    int seen_main = 0;
    auto consider = [&](const fs::path &dir, int depth) {
        std::error_code e2;
        if (!fs::is_regular_file(dir / "main", e2)) return;
        seen_main++;
        if (!za_main_valid(dir / "main")) return;
        fs::path rel = fs::relative(dir, scan, e2);
        valid.push_back({dir, depth, lower_path(dir).find("0100f43008c44000") != std::string::npos, fs::last_write_time(dir / "main", e2)});
        (void)rel;
    };
    consider(scan, 0);
    size_t visited = 0;
    for (fs::recursive_directory_iterator it(scan, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
        if (++visited > 20000) return fail("в источнике слишком много файлов: выберите папку с сохранением, а не корень диска или «Загрузки»");
        if (it.depth() >= 8) { it.disable_recursion_pending(); continue; }
        if (it->is_directory(ec)) consider(it->path(), it.depth() + 1);
    }
    if (valid.empty()) {
        if (seen_main) return fail("файл main найден, но это не сохранение Pokémon Legends Z-A (хеш не совпал) или оно повреждено");
        return fail("в источнике нет файла main: это не сохранение Pokémon Legends Z-A");
    }
    std::sort(valid.begin(), valid.end(), [](const Cand &a, const Cand &b) {
        if (a.title != b.title) return a.title;
        if (a.depth != b.depth) return a.depth < b.depth;
        return a.mtime > b.mtime;
    });
    out->root = valid[0].dir;
    {   // the whole folder is copied: refuse one that is clearly not a save folder
        uintmax_t total = 0;
        size_t files = 0;
        for (fs::recursive_directory_iterator it(out->root, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
            if (++files > 2000) break;
            std::error_code e2;
            if (it->is_regular_file(e2)) total += it->file_size(e2);
            if (total > ((uintmax_t)256 << 20)) break;
        }
        if (files > 2000 || total > ((uintmax_t)256 << 20))
            return fail("папка с main слишком большая для сохранения (больше 256 МБ или 2000 файлов): выберите саму папку сохранения");
    }

    std::string pl = lower_path(src) + "|" + lower_path(out->root);
    if (lumen) out->kind = zip ? "ZIP Lumen" : "папка Lumen";
    else if (pl.find("/bis/user/save") != std::string::npos) out->kind = "Ryujinx";
    else if (pl.find("/nand/user/save") != std::string::npos) out->kind = "yuzu";
    else if (pl.find("checkpoint") != std::string::npos) out->kind = "Checkpoint";
    else if (pl.find("jksv") != std::string::npos) out->kind = "JKSV";
    else out->kind = zip ? "ZIP" : "папка";

    if (valid.size() > 1)
        out->warning += "В источнике найдено несколько сохранений (" + std::to_string(valid.size()) + "), взято одно: " +
                        fs::relative(out->root, scan, ec).generic_u8string() + ". ";
    if (lumen) {
        std::string gv = json_str(manifest, "game_version"), tid = json_str(manifest, "title_id");
        if (!tid.empty() && tid != kZaTitleId) return fail("в manifest.json другая игра (title_id " + tid + ")");
        if (gv != kZaGameVersion)
            out->warning += "Сохранение сделано на версии игры " + (gv.empty() ? std::string("неизвестной") : gv) + ", порт рассчитан на " +
                            kZaGameVersion + ". ";
        std::string fv = json_str(manifest, "version");
        if (!fv.empty() && fv != "1") out->warning += "Формат экспорта новее известного (version " + fv + "). ";
    } else {
        out->warning += std::string("Версия игры в этом сохранении неизвестна; порт рассчитан на ") + kZaGameVersion +
                        ". Сохранение с более новой версии игры может не загрузиться. ";
    }
    return true;
}
