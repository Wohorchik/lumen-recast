#include "save_fs.hpp"

#include <algorithm>
#include <cstdio>
#include <cwchar>
#include <fstream>

#include "za_check.hpp"

#include "../lang.hpp"

#ifdef _WIN32
#include <windows.h>
#endif

namespace fs = std::filesystem;

bool is_link(const fs::path &p) {
#ifdef _WIN32
    const DWORD a = GetFileAttributesW(p.c_str());
    if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(p.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return true;   // cannot tell: treat as a link
    FindClose(h);
    return IsReparseTagNameSurrogate(fd.dwReserved0) != 0;
#else
    std::error_code ec;
    return fs::is_symlink(fs::symlink_status(p, ec));
#endif
}

namespace {

bool service_file(const std::string &name) {
    std::string n = name;
    for (char &c : n)
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return n == ".nx_save_meta.bin" || n == ".ds_store" || n == "desktop.ini" || n == "thumbs.db";
}

bool flush_file(const fs::path &p) {
#ifdef _WIN32
    HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    const bool ok = FlushFileBuffers(h) != 0;
    CloseHandle(h);
    return ok;
#else
    (void)p;
    return true;
#endif
}

}  // namespace

bool file_sha256(const fs::path &p, std::string *hex) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return false;
    std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (in.bad()) return false;
    *hex = sha256_hex(reinterpret_cast<const unsigned char *>(data.data()), data.size());
    return true;
}

bool list_save_files(const fs::path &root, std::vector<TreeEntry> *out, std::string *err) {
    out->clear();
    uint64_t total = 0;
    size_t seen = 0;
    std::vector<std::pair<fs::path, std::string>> dirs{{root, ""}};
    auto fail = [&](const std::string &m) {
        if (err) *err = m;
        return false;
    };
    while (!dirs.empty()) {
        const auto d = dirs.back();
        dirs.pop_back();
        std::error_code ec;
        for (fs::directory_iterator it(d.first, ec), end; !ec && it != end; it.increment(ec)) {
            const fs::path p = it->path();
            const std::string name = p.filename().u8string();
            const std::string rel = d.second.empty() ? name : d.second + "/" + name;
            if (++seen > 4000) return fail(tr("в папке сохранения слишком много файлов",
                "the save folder has too many files"));
            if (is_link(p)) return fail(tr("в папке сохранения есть ссылка (symlink или junction): ",
                "the save folder contains a link (symlink or junction): ") + rel);
            std::error_code e2;
            if (it->is_directory(e2)) {
                if (std::count(rel.begin(), rel.end(), '/') >= 8) return fail(tr("слишком глубокая вложенность папок: ",
                "folders are nested too deeply: ") + rel);
                dirs.push_back({p, rel});
            } else if (it->is_regular_file(e2)) {
                if (service_file(name)) continue;
                const uint64_t size = it->file_size(e2);
                if (e2) return fail(tr("не читается файл: ", "cannot read file: ") + rel);
                total += size;
                if (total > ((uint64_t)256 << 20) || out->size() >= 2000)
                    return fail(tr("папка слишком большая для сохранения (больше 256 МБ или 2000 файлов)",
                "the folder is too large for a save (more than 256 MB or 2000 files)"));
                out->push_back({rel, p, size});
            }
        }
        if (ec) return fail(tr("не читается папка: ", "cannot read folder: ") + d.first.u8string() + " (" + ec.message() + ")");
    }
    std::sort(out->begin(), out->end(), [](const TreeEntry &a, const TreeEntry &b) { return a.rel < b.rel; });
    return true;
}

bool copy_save_tree(const fs::path &src, const fs::path &dst, std::string *err) {
    std::vector<TreeEntry> files;
    if (!list_save_files(src, &files, err)) return false;
    std::error_code ec;
    fs::create_directories(dst, ec);
    if (ec) {
        if (err) *err = tr("не удалось создать папку ", "could not create folder ") + dst.u8string();
        return false;
    }
    for (const TreeEntry &f : files) {
        const fs::path to = dst / fs::u8path(f.rel);
        fs::create_directories(to.parent_path(), ec);
        fs::copy_file(f.abs, to, fs::copy_options::none, ec);
        std::string a, b;
        std::error_code pe;
        fs::permissions(to, fs::perms::owner_write, fs::perm_options::add, pe);
        if (ec || !flush_file(to) || !file_sha256(f.abs, &a) || !file_sha256(to, &b) || a != b) {
            if (err) *err = tr("копия не совпала с оригиналом или не записалась: ",
                "the copy does not match the original or was not written: ") + f.rel;
            return false;
        }
    }
    return true;
}
