#include "save_importer.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <chrono>
#include <fstream>
#include <vector>

#include "save_fs.hpp"
#include "za_check.hpp"
#include "zip.hpp"

namespace fs = std::filesystem;

namespace {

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
    ZaCheck check;
};

// The "entries" of our manifest (version 2): [{"path": "save/main", "size": N, "sha256": "..."}]. Every file under
// save/ must be listed and match, and nothing listed may be missing.
bool verify_manifest(const std::string &j, const fs::path &save_dir, std::string *err) {
    size_t a = j.find("\"entries\"");
    if (a == std::string::npos) return true;
    a = j.find('[', a);
    if (a == std::string::npos) return false;
    std::vector<TreeEntry> files;
    if (!list_save_files(save_dir, &files, err)) return false;
    size_t listed = 0;
    for (;;) {
        const size_t open = j.find_first_of("{]", a + 1);
        if (open == std::string::npos) return false;
        if (j[open] == ']') break;
        a = j.find('}', open);
        if (a == std::string::npos) return false;
        const std::string obj = j.substr(open, a - open + 1);
        const std::string path = json_str(obj, "path"), size = json_str(obj, "size"), hash = json_str(obj, "sha256");
        bool found = false;
        for (const TreeEntry &f : files)
            if ("save/" + f.rel == path) {
                std::string h;
                if (std::to_string(f.size) != size || !file_sha256(f.abs, &h) || h != hash) {
                    *err = "архив повреждён: файл " + path + " не совпадает с manifest.json";
                    return false;
                }
                found = true;
            }
        if (!found) {
            *err = "архив повреждён: нет файла " + path + " из manifest.json";
            return false;
        }
        listed++;
    }
    if (listed != files.size()) {
        *err = "архив повреждён: в нём есть файлы, которых нет в manifest.json";
        return false;
    }
    return true;
}

}  // namespace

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
        if (ext == ".zip" || ext == ".lumensave") {
            zip = true;
            out->temp = tmp_parent / ("unzip-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
            fs::remove_all(out->temp, ec);
            std::string zerr;
            if (!zip_extract(src, out->temp, &zerr)) return fail("не удалось распаковать ZIP: " + zerr);
            scan = out->temp;
        } else if (src.filename() == "main") {
            // One picked file: that file, and the game's "backup" next to it. Nothing else from its folder.
            out->temp = tmp_parent / ("file-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
            fs::create_directories(out->temp, ec);
            if (is_link(src) || !fs::copy_file(src, out->temp / "main", ec) || ec) return fail("не удалось прочитать файл main");
            const fs::path second = src.parent_path() / "backup";
            if (fs::is_regular_file(second, ec) && !is_link(second) && za_check_main(second).ok)
                fs::copy_file(second, out->temp / "backup", ec);
            // A read-only source must not leave temp files that cannot be deleted.
            for (const char *name : {"main", "backup"})
                fs::permissions(out->temp / name, fs::perms::owner_write, fs::perm_options::add, ec);
            scan = out->temp;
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
    std::string why_bad;
    auto consider = [&](const fs::path &dir, int depth) {
        std::error_code e2;
        if (!fs::is_regular_file(dir / "main", e2) || is_link(dir / "main")) return;
        seen_main++;
        const ZaCheck c = za_check_main(dir / "main");
        if (!c.ok) {
            why_bad = c.error;
            return;
        }
        valid.push_back({dir, depth, lower_path(dir).find("0100f43008c44000") != std::string::npos,
                         fs::last_write_time(dir / "main", e2), c});
    };
    size_t visited = 0;
    std::vector<std::pair<fs::path, int>> dirs;
    if (lumen) {
        // Only what the manifest lists (save/) may be imported.
        if (!is_link(scan / "save")) consider(scan / "save", 1);
    } else {
        consider(scan, 0);
        dirs.push_back({scan, 0});
    }
    while (!dirs.empty()) {
        const auto d = dirs.back();
        dirs.pop_back();
        std::error_code e1;
        for (fs::directory_iterator it(d.first, fs::directory_options::skip_permission_denied, e1), end; !e1 && it != end; it.increment(e1)) {
            if (++visited > 20000) return fail("в источнике слишком много файлов: выберите папку с сохранением, а не корень диска или «Загрузки»");
            std::error_code e2;
            if (is_link(it->path()) || !it->is_directory(e2)) continue;   // links are never followed
            consider(it->path(), d.second + 1);
            if (d.second + 1 < 8) dirs.push_back({it->path(), d.second + 1});
        }
    }
    // Ryujinx keeps the committed save in <id>/0 and a working copy in <id>/1: take the committed one.
    for (size_t i = valid.size(); i-- > 0;) {
        if (valid[i].dir.filename() != "1") continue;
        // Only Ryujinx keeps 0 and 1 this way; a JKSV or hand-made backup with such folders is not guessed at.
        if (lower_path(valid[i].dir).find("/bis/user/save") == std::string::npos) continue;
        const fs::path committed = valid[i].dir.parent_path() / "0";
        bool have = false;
        for (const Cand &c : valid)
            if (c.dir == committed) have = true;
        if (have) valid.erase(valid.begin() + i);
    }
    // A Lumen profile keeps earlier and half-made saves beside save/: the game's save-backup, the launcher's backups
    // and the save-tx work, new (also work-<n>, new-<n>) and old folders. When that profile's save/ holds a save, none of them is taken, whatever
    // its date (a restored save keeps the old date of its source). save-tx/ready-N stays: it is a finished commit.
    for (size_t i = valid.size(); i-- > 0;) {
        for (fs::path a = valid[i].dir; a != scan && a != a.parent_path(); a = a.parent_path()) {
            const std::string name = a.filename().u8string();
            const bool in_tx = a.parent_path().filename() == "save-tx" && (name == "work" || name.rfind("work-", 0) == 0 || name == "new" || name.rfind("new-", 0) == 0 || name == "old");
            if (!in_tx && name != "save-backup" && name != "backups") continue;
            const fs::path save = (in_tx ? a.parent_path().parent_path() : a.parent_path()) / "save";
            if (std::any_of(valid.begin(), valid.end(), [&](const Cand &c) { return c.dir.parent_path() == save; })) {
                valid.erase(valid.begin() + i);
                break;
            }
        }
    }
    if (valid.empty()) {
        if (seen_main) return fail("файл main найден, но не принят: " + why_bad);
        return fail("в источнике нет файла main: это не сохранение Pokémon Legends Z-A");
    }
    std::sort(valid.begin(), valid.end(), [](const Cand &a, const Cand &b) {
        if (a.title != b.title) return a.title;
        if (a.depth != b.depth) return a.depth < b.depth;
        if (a.mtime != b.mtime) return a.mtime > b.mtime;
        return a.dir < b.dir;
    });
    out->root = valid[0].dir;
    out->check = valid[0].check;
    {   // the whole folder is copied: refuse one that has links or is clearly not a save folder
        std::vector<TreeEntry> files;
        std::string lerr;
        if (!list_save_files(out->root, &files, &lerr)) return fail(lerr + ": выберите саму папку сохранения");
    }
    if (!valid[0].check.known_size)
        out->warning += "Размер main незнаком (возможно, новая версия игры), но проверки пройдены. ";
    if (valid[0].check.revision < 0)
        out->warning += "В сохранении нет номера ревизии (очень старая версия игры?). ";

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
        std::string verr;
        if (!verify_manifest(manifest, scan / "save", &verr)) return fail(verr.empty() ? "повреждён manifest.json" : verr);
        std::string gv = json_str(manifest, "game_version"), tid = json_str(manifest, "title_id");
        if (!tid.empty() && tid != kZaTitleId) return fail("в manifest.json другая игра (title_id " + tid + ")");
        if (gv != kZaGameVersion)
            out->warning += "Сохранение сделано на версии игры " + (gv.empty() ? std::string("неизвестной") : gv) + ", порт рассчитан на " +
                            kZaGameVersion + ". ";
        std::string fv = json_str(manifest, "version");
        if (!fv.empty() && fv != "1" && fv != "2") out->warning += "Формат экспорта новее известного (version " + fv + "). ";
    } else {
        out->warning += std::string("Версия игры в этом сохранении неизвестна; порт рассчитан на ") + kZaGameVersion +
                        ". Сохранение с более новой версии игры может не загрузиться. ";
    }
    return true;
}
