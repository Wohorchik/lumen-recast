#include "zip.hpp"

#include <cstdint>
#include <cstring>
#include <ctime>
#include <cwctype>
#include <fstream>
#include <set>

#include "../lang.hpp"

#ifdef _WIN32
#include <windows.h>
#endif

namespace fs = std::filesystem;

uint32_t crc32_of(const unsigned char *p, size_t n, uint32_t crc) {
    static uint32_t table[256];
    static bool ready = false;
    if (!ready) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        ready = true;
    }
    crc = ~crc;
    for (size_t i = 0; i < n; i++) crc = table[(crc ^ p[i]) & 0xff] ^ (crc >> 8);
    return ~crc;
}

namespace {

// ---- inflate (RFC 1951), after zlib's puff.c ------------------------------------------------------------------------
struct Bits {
    const unsigned char *in;
    size_t len, pos = 0;
    uint32_t buf = 0;
    int cnt = 0;
    bool bad = false;
    int need(int n) {
        long v = buf;
        while (cnt < n) {
            if (pos >= len) { bad = true; return 0; }
            v |= (long)in[pos++] << cnt;
            cnt += 8;
        }
        buf = (uint32_t)(v >> n);
        cnt -= n;
        return (int)(v & ((1L << n) - 1));
    }
};
struct Huff {
    short count[16];
    short symbol[288];
};
int decode(Bits &s, const Huff &h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= 15; len++) {
        code |= s.need(1);
        if (s.bad) return -1;
        int count = h.count[len];
        if (code - count < first) return h.symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return -1;
}
int construct(Huff &h, const short *length, int n) {
    for (int l = 0; l <= 15; l++) h.count[l] = 0;
    for (int i = 0; i < n; i++) h.count[length[i]]++;
    if (h.count[0] == n) return 0;
    int left = 1;
    for (int l = 1; l <= 15; l++) {
        left <<= 1;
        left -= h.count[l];
        if (left < 0) return left;
    }
    short offs[16];
    offs[1] = 0;
    for (int l = 1; l < 15; l++) offs[l + 1] = offs[l] + h.count[l];
    for (int i = 0; i < n; i++)
        if (length[i]) h.symbol[offs[length[i]]++] = (short)i;
    return left;
}
bool codes(Bits &s, std::string &out, size_t cap, const Huff &lc, const Huff &dc) {
    static const short lens[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const short lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const short dists[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static const short dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    for (;;) {
        int sym = decode(s, lc);
        if (sym < 0) return false;
        if (sym < 256) {
            if (out.size() >= cap) return false;
            out.push_back((char)sym);
        } else if (sym == 256) {
            return true;
        } else {
            sym -= 257;
            if (sym >= 29) return false;
            int len = lens[sym] + s.need(lext[sym]);
            int ds = decode(s, dc);
            if (ds < 0 || ds >= 30) return false;
            size_t dist = (size_t)dists[ds] + (size_t)s.need(dext[ds]);
            if (s.bad || dist > out.size() || out.size() + len > cap) return false;
            size_t from = out.size() - dist;
            for (int i = 0; i < len; i++) out.push_back(out[from + i]);
        }
    }
}
bool inflate_raw(const unsigned char *in, size_t n, std::string &out, size_t cap) {
    Bits s{in, n};
    int last;
    do {
        last = s.need(1);
        int type = s.need(2);
        if (s.bad) return false;
        if (type == 0) {
            s.buf = 0;
            s.cnt = 0;
            if (s.pos + 4 > n) return false;
            unsigned len = in[s.pos] | (in[s.pos + 1] << 8), nlen = in[s.pos + 2] | (in[s.pos + 3] << 8);
            s.pos += 4;
            if (len != (~nlen & 0xffff) || s.pos + len > n || out.size() + len > cap) return false;
            out.append((const char *)in + s.pos, len);
            s.pos += len;
        } else if (type == 1 || type == 2) {
            Huff lc, dc;
            if (type == 1) {
                short l[288];
                int i = 0;
                for (; i < 144; i++) l[i] = 8;
                for (; i < 256; i++) l[i] = 9;
                for (; i < 280; i++) l[i] = 7;
                for (; i < 288; i++) l[i] = 8;
                construct(lc, l, 288);
                short d[30];
                for (i = 0; i < 30; i++) d[i] = 5;
                construct(dc, d, 30);
            } else {
                static const short order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
                int nlen = s.need(5) + 257, ndist = s.need(5) + 1, ncode = s.need(4) + 4;
                if (s.bad || nlen > 286 || ndist > 30) return false;
                short l[320];
                int i = 0;
                for (; i < ncode; i++) l[order[i]] = (short)s.need(3);
                for (; i < 19; i++) l[order[i]] = 0;
                Huff cl;
                if (construct(cl, l, 19) != 0) return false;
                i = 0;
                while (i < nlen + ndist) {
                    int sym = decode(s, cl);
                    if (sym < 0) return false;
                    if (sym < 16) l[i++] = (short)sym;
                    else {
                        int len = 0, rep;
                        if (sym == 16) {
                            if (i == 0) return false;
                            len = l[i - 1];
                            rep = 3 + s.need(2);
                        } else if (sym == 17) rep = 3 + s.need(3);
                        else rep = 11 + s.need(7);
                        if (s.bad || i + rep > nlen + ndist) return false;
                        while (rep--) l[i++] = (short)len;
                    }
                }
                if (l[256] == 0) return false;
                int e = construct(lc, l, nlen);
                if (e < 0 || (e > 0 && nlen - lc.count[0] != 1)) return false;
                e = construct(dc, l + nlen, ndist);
                if (e < 0 || (e > 0 && ndist - dc.count[0] != 1)) return false;
            }
            if (!codes(s, out, cap, lc, dc)) return false;
        } else return false;
    } while (!last);
    return true;
}

uint16_t rd16(const unsigned char *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
uint32_t rd32(const unsigned char *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
void wr16(std::string &o, unsigned v) { o.push_back((char)(v & 0xff)); o.push_back((char)((v >> 8) & 0xff)); }
void wr32(std::string &o, uint32_t v) { wr16(o, v & 0xffff); wr16(o, v >> 16); }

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
std::string latin1_to_utf8(const std::string &s) {
    std::string o;
    for (unsigned char c : s) {
        if (c < 0x80) o.push_back((char)c);
        else { o.push_back((char)(0xC0 | (c >> 6))); o.push_back((char)(0x80 | (c & 0x3F))); }
    }
    return o;
}

// CON, NUL, COM1 and the other names Windows keeps for devices, with any extension.
bool device_name(const std::string &part) {
    std::string s = part.substr(0, part.find('.'));
    while (!s.empty() && s.back() == ' ') s.pop_back();
    for (char &c : s) c = (char)toupper((unsigned char)c);
    if (s == "CON" || s == "PRN" || s == "AUX" || s == "NUL") return true;
    return s.size() == 4 && (s.compare(0, 3, "COM") == 0 || s.compare(0, 3, "LPT") == 0) && s[3] >= '0' && s[3] <= '9';
}

// Case folding as the file system does it, for "two entries, one file".
std::wstring folded(const fs::path &p) {
    std::wstring w = p.generic_wstring();
#ifdef _WIN32
    CharUpperBuffW(&w[0], (DWORD)w.size());
#else
    for (wchar_t &c : w) c = (wchar_t)towupper(c);
#endif
    return w;
}

// "a/b/c" -> safe relative path, or empty when the name could escape the destination.
bool safe_name(std::string n, fs::path *out) {
    for (char &c : n)
        if (c == '\\') c = '/';
    if (n.empty() || n[0] == '/') return false;
    fs::path p;
    size_t i = 0;
    while (i <= n.size()) {
        size_t j = n.find('/', i);
        if (j == std::string::npos) j = n.size();
        std::string part = n.substr(i, j - i);
        i = j + 1;
        if (part.empty()) continue;   // "a//b", trailing slash
        if (part == "." || part == ".." || part.find(':') != std::string::npos) return false;
        if (part.back() == ' ' || part.back() == '.') return false;
        if (part.size() > 200 || device_name(part)) return false;
        p /= fs::u8path(part);
    }
    if (p.empty() || std::distance(p.begin(), p.end()) > 16) return false;
    *out = p;
    return true;
}

}  // namespace

static bool zip_extract_impl(const fs::path &zip, const fs::path &dest, std::string *err) {
    auto fail = [&](const std::string &m) { if (err) *err = m; return false; };
    std::error_code fec;
    const auto zsize = fs::file_size(zip, fec);
    if (fec) return fail(tr("не удалось открыть ZIP", "could not open the ZIP"));
    if (zsize > ((uintmax_t)1 << 30)) return fail(tr("ZIP слишком большой", "the ZIP is too large"));
    std::ifstream in(zip, std::ios::binary);
    if (!in) return fail(tr("не удалось открыть ZIP", "could not open the ZIP"));
    std::string buf((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (buf.size() > (size_t)1 << 30) return fail(tr("ZIP слишком большой", "the ZIP is too large"));
    const unsigned char *b = (const unsigned char *)buf.data();
    const size_t n = buf.size();
    if (n < 22) return fail(tr("это не ZIP-файл", "this is not a ZIP file"));
    size_t eocd = std::string::npos;
    for (size_t i = n - 22, lim = n > 22 + 65535 ? n - 22 - 65535 : 0;; i--) {
        if (rd32(b + i) == 0x06054b50) { eocd = i; break; }
        if (i == lim) break;
    }
    if (eocd == std::string::npos) return fail(tr("это не ZIP-файл", "this is not a ZIP file"));
    unsigned count = rd16(b + eocd + 10);
    uint32_t cd_size = rd32(b + eocd + 12), cd_off = rd32(b + eocd + 16);
    if (count == 0xffff || cd_off == 0xffffffffu) return fail(tr("архивы Zip64 не поддерживаются",
                "Zip64 archives are not supported"));
    if (count > 4096) return fail(tr("в ZIP слишком много файлов", "the ZIP has too many files"));
    if ((size_t)cd_off + cd_size > n) return fail(tr("ZIP повреждён (каталог)", "the ZIP is damaged (directory)"));
    std::error_code ec;
    fs::create_directories(dest, ec);
    size_t total = 0, p = cd_off;
    std::set<std::wstring> seen;
    for (unsigned e = 0; e < count; e++) {
        if (p + 46 > n || rd32(b + p) != 0x02014b50) return fail(tr("ZIP повреждён (запись каталога)",
                "the ZIP is damaged (directory entry)"));
        unsigned flags = rd16(b + p + 8), method = rd16(b + p + 10);
        const unsigned made_by = rd16(b + p + 4), unix_mode = rd32(b + p + 38) >> 16;
        if ((made_by >> 8) == 3 && (unix_mode & 0xF000) == 0xA000) return fail(tr("ссылки внутри ZIP не поддерживаются",
                "links inside a ZIP are not supported"));
        uint32_t crc = rd32(b + p + 16), csize = rd32(b + p + 20), usize = rd32(b + p + 24), lho = rd32(b + p + 42);
        unsigned nl = rd16(b + p + 28), xl = rd16(b + p + 30), cl = rd16(b + p + 32);
        if (p + 46 + nl + xl + cl > n) return fail(tr("ZIP повреждён (имена)", "the ZIP is damaged (names)"));
        std::string name((const char *)b + p + 46, nl);
        if (!valid_utf8(name)) name = latin1_to_utf8(name);   // old tools write the local code page; the name is only a label
        p += 46 + nl + xl + cl;
        if (flags & 1) return fail(tr("ZIP с паролем не поддерживается", "password-protected ZIPs are not supported"));
        const bool is_dir = !name.empty() && (name.back() == '/' || name.back() == '\\');
        fs::path rel;
        if (!safe_name(name, &rel)) {
            if (name.empty() || is_dir) continue;
            return fail(tr("опасное имя файла в ZIP: ", "unsafe file name in the ZIP: ") + name);
        }
        if (!is_dir && !seen.insert(folded(rel)).second) return fail(tr("в ZIP дважды есть файл ",
                "the ZIP holds this file twice: ") + name);
        if (is_dir) {
            fs::create_directories(dest / rel, ec);
            continue;
        }
        if (csize == 0xffffffffu || usize == 0xffffffffu) return fail(tr("архивы Zip64 не поддерживаются",
                "Zip64 archives are not supported"));
        if ((size_t)lho + 30 > n || rd32(b + lho) != 0x04034b50) return fail(tr("ZIP повреждён (заголовок файла)",
                "the ZIP is damaged (file header)"));
        size_t data = (size_t)lho + 30 + rd16(b + lho + 26) + rd16(b + lho + 28);
        if (data + csize > n) return fail(tr("ZIP повреждён (данные)", "the ZIP is damaged (data)"));
        total += usize;
        if (total > ((size_t)256 << 20)) return fail(tr("ZIP распаковывается больше чем в 256 МиБ",
                "the ZIP unpacks to more than 256 MiB"));
        std::string out;
        if (method == 0) {
            if (csize != usize) return fail(tr("ZIP повреждён (размер)", "the ZIP is damaged (size)"));
            out.assign((const char *)b + data, csize);
        } else if (method == 8) {
            out.reserve(usize);
            if (!inflate_raw(b + data, csize, out, usize) || out.size() != usize) return fail(tr("ZIP повреждён: ",
                "the ZIP is damaged: ") + name);
        } else return fail(tr("неизвестный способ сжатия у файла ", "unknown compression method in file ") + name);
        if (crc32_of((const unsigned char *)out.data(), out.size()) != crc) return fail(tr("не сошлась контрольная сумма в ZIP: ",
                "checksum mismatch in the ZIP: ") + name);
        fs::path target = dest / rel;
        fs::create_directories(target.parent_path(), ec);
        std::ofstream o(target, std::ios::binary | std::ios::trunc);
        o.write(out.data(), (std::streamsize)out.size());
        o.close();
        if (!o) return fail(tr("не удалось записать ", "could not write ") + target.u8string());
    }
    return true;
}

static bool zip_write_impl(const fs::path &zip, const std::vector<ZipItem> &items, std::string *err) {
    auto fail = [&](const std::string &m) { if (err) *err = m; return false; };
    std::error_code ec;
    if (fs::exists(zip, ec)) return fail(tr("такой файл уже есть: ", "the file already exists: ") + zip.u8string());
    if (items.size() > 4096) return fail(tr("слишком много файлов", "too many files"));
    std::time_t t = std::time(nullptr);
    std::tm tmv{};
#ifdef _WIN32
    localtime_s(&tmv, &t);
#else
    localtime_r(&t, &tmv);
#endif
    unsigned dtime = (tmv.tm_hour << 11) | (tmv.tm_min << 5) | (tmv.tm_sec / 2);
    unsigned ddate = (((tmv.tm_year + 1900 - 1980) < 0 ? 0 : (tmv.tm_year + 1900 - 1980)) << 9) | ((tmv.tm_mon + 1) << 5) | tmv.tm_mday;
    std::string out, cd;
    for (const ZipItem &it : items) {
        std::string data = it.data;
        if (!it.src.empty()) {
            std::ifstream f(it.src, std::ios::binary);
            if (!f) return fail(tr("не удалось прочитать ", "could not read ") + it.src.u8string());
            data.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        }
        if (data.size() >= 0xffffffffu || out.size() >= 0xf0000000u) return fail(tr("архив получился бы слишком большим",
                "the archive would be too large"));
        uint32_t crc = crc32_of((const unsigned char *)data.data(), data.size());
        uint32_t off = (uint32_t)out.size();
        wr32(out, 0x04034b50); wr16(out, 20); wr16(out, 0x0800); wr16(out, 0); wr16(out, dtime); wr16(out, ddate);
        wr32(out, crc); wr32(out, (uint32_t)data.size()); wr32(out, (uint32_t)data.size()); wr16(out, (unsigned)it.name.size()); wr16(out, 0);
        out += it.name;
        out += data;
        wr32(cd, 0x02014b50); wr16(cd, 20); wr16(cd, 20); wr16(cd, 0x0800); wr16(cd, 0); wr16(cd, dtime); wr16(cd, ddate);
        wr32(cd, crc); wr32(cd, (uint32_t)data.size()); wr32(cd, (uint32_t)data.size()); wr16(cd, (unsigned)it.name.size());
        wr16(cd, 0); wr16(cd, 0); wr16(cd, 0); wr16(cd, 0); wr32(cd, 0); wr32(cd, off);
        cd += it.name;
    }
    uint32_t cd_off = (uint32_t)out.size();
    out += cd;
    wr32(out, 0x06054b50); wr16(out, 0); wr16(out, 0); wr16(out, (unsigned)items.size()); wr16(out, (unsigned)items.size());
    wr32(out, (uint32_t)cd.size()); wr32(out, cd_off); wr16(out, 0);
    fs::path tmp = zip;
    tmp += ".tmp";
    {
        std::ofstream o(tmp, std::ios::binary | std::ios::trunc);
        o.write(out.data(), (std::streamsize)out.size());
        o.close();
        if (!o) { fs::remove(tmp, ec); return fail(tr("не удалось записать ", "could not write ") + tmp.u8string()); }
    }
    fs::rename(tmp, zip, ec);
    if (ec) { fs::remove(tmp, ec); return fail(tr("не удалось дописать ", "could not finish writing ") + zip.u8string()); }
    return true;
}

bool zip_extract(const fs::path &zip, const fs::path &dest, std::string *err) {
    try {
        return zip_extract_impl(zip, dest, err);
    } catch (const std::exception &e) {
        if (err) *err = std::string("ZIP: ") + e.what();
        return false;
    }
}

bool zip_write(const fs::path &zip, const std::vector<ZipItem> &items, std::string *err) {
    try {
        return zip_write_impl(zip, items, err);
    } catch (const std::exception &e) {
        if (err) *err = std::string("ZIP: ") + e.what();
        return false;
    }
}
