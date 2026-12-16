#include "save_tx.hpp"

#include <chrono>
#include <fstream>
#include <map>
#include <thread>

#include "save_fs.hpp"
#include "slots.hpp"
#include "za_check.hpp"

#ifdef _WIN32
#include <windows.h>
#endif

namespace fs = std::filesystem;

int save_tx_crash_after = 0;

namespace {

fs::path journal_path(const fs::path &profile) { return profile / "save-import.journal"; }

// Temp file, flush, then one rename over the old journal.
bool journal_write(const fs::path &profile, const std::map<std::string, std::string> &j) {
    std::string text = "lumen-save-import 1\n";
    for (const auto &kv : j) text += kv.first + "=" + kv.second + "\n";
    const fs::path path = journal_path(profile), tmp = profile / "save-import.journal.tmp";
#ifdef _WIN32
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD wrote = 0;
    bool ok = WriteFile(h, text.data(), (DWORD)text.size(), &wrote, nullptr) && wrote == text.size() && FlushFileBuffers(h);
    CloseHandle(h);
    return ok && MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
#else
    {
        std::ofstream o(tmp, std::ios::binary | std::ios::trunc);
        o << text;
        o.close();
        if (!o) return false;
    }
    std::error_code ec;
    fs::rename(tmp, path, ec);
    return !ec;
#endif
}

// Antivirus and indexers hold new files open for a moment: a few tries.
bool move_dir(const fs::path &from, const fs::path &to, std::string *why) {
    std::error_code ec;
    for (int i = 0; i < 20; i++) {
        fs::rename(from, to, ec);
        if (!ec) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    if (why) *why = ec.message();
    return false;
}

bool present(const fs::path &p) {
    std::error_code ec;
    return fs::exists(p, ec);
}
bool commit_waiting(const fs::path &profile) {
    std::error_code ec;
    for (fs::directory_iterator it(profile / "save-tx", ec), end; !ec && it != end; it.increment(ec))
        if (it->path().filename().u8string().rfind("ready-", 0) == 0) return true;
    return false;
}
bool empty_or_absent(const fs::path &p) {
    std::error_code ec;
    return !fs::exists(p, ec) || (fs::is_directory(p, ec) && fs::is_empty(p, ec));
}

}  // namespace

bool save_tx_recover(const fs::path &profile, const fs::path &rescue_dir, std::string *note, std::string *err) {
    if (note) note->clear();
    auto fail = [&](const std::string &m) {
        if (err) *err = m;
        return false;
    };
    const fs::path jp = journal_path(profile);
    std::error_code ec;
    if (!fs::exists(jp, ec)) return true;
    std::map<std::string, std::string> j;
    {
        std::ifstream in(jp, std::ios::binary);
        std::string line;
        if (!std::getline(in, line) || line != "lumen-save-import 1")
            return fail("журнал импорта повреждён: " + jp.u8string());
        while (std::getline(in, line)) {
            const size_t eq = line.find('=');
            if (eq != std::string::npos) j[line.substr(0, eq)] = line.substr(eq + 1);
        }
    }
    const std::string state = j["state"], uid = j["uid"], token = j["token"];
    // Names are rebuilt from the profile, never taken as paths from the file.
    auto plain = [](const std::string &s) { return !s.empty() && s.find_first_of("/\\:.") == std::string::npos; };
    if (!plain(uid) || !plain(token) || (state != "staging" && state != "swapping"))
        return fail("журнал импорта повреждён: " + jp.u8string());
    const fs::path root = profile / "save", target = root / uid, staging = root / (".import-" + token), old = root / (".old-" + token);
    std::string said, why;

    bool installed = false;
    if (state == "swapping") {
        if (present(old)) {
            if (present(staging)) {
                // The new save never moved in. The game may have run since and made an empty (or a new) folder.
                if (!empty_or_absent(target)) {
                    fs::create_directories(rescue_dir, ec);
                    if (!move_dir(old, rescue_dir / uid, &why)) return fail("не удалось убрать прежнее сохранение в backup: " + why);
                    said = "Импорт был прерван, после этого игра записала новое сохранение; прежнее перенесено в " + rescue_dir.u8string();
                    installed = true;
                } else {
                    fs::remove(target, ec);
                    if (!move_dir(old, target, &why)) return fail("не удалось вернуть прежнее сохранение из " + old.u8string() + ": " + why);
                    said = "Импорт был прерван: прежнее сохранение возвращено.";
                }
            } else if (!present(target)) {
                if (!move_dir(old, target, &why)) return fail("не удалось вернуть прежнее сохранение из " + old.u8string() + ": " + why);
                said = "Импорт был прерван: прежнее сохранение возвращено.";
            } else {
                // Moved in; only the cleanup is left. The verified backup holds the old save as well.
                if (za_check_main(target / "main").ok) {
                    fs::remove_all(old, ec);
                    said = "Прерванный импорт завершён.";
                } else {
                    fs::create_directories(rescue_dir, ec);
                    if (!move_dir(target, rescue_dir / uid, &why) || !move_dir(old, target, &why))
                        return fail("не удалось откатить прерванный импорт: " + why);
                    said = "Импорт был прерван: прежнее сохранение возвращено.";
                }
                installed = true;
            }
        } else if (!present(staging) && !empty_or_absent(target)) {
            installed = true;   // there was no old save and the new one is in place
            said = "Прерванный импорт завершён.";
        }
    }
    fs::remove_all(staging, ec);
    fs::remove_all(profile / (".uid-" + token), ec);
    if (!installed && j["new_uid"] == "1" && empty_or_absent(target) && save_dir_name(profile) == uid &&
        !commit_waiting(profile)) {
        fs::remove(target, ec);
        fs::remove(profile / "account.uid", ec);
    }
    if (said.empty()) said = "Импорт был прерван до замены: сохранение слота не менялось.";
    fs::remove(jp, ec);
    if (ec) return fail("не удалось удалить журнал импорта: " + jp.u8string());
    if (note) *note = said;
    return true;
}

bool save_tx_install(const fs::path &profile, const fs::path &source, const fs::path &backup_dir, const std::string &token,
                     std::string *err) {
    auto fail = [&](const std::string &m) {
        if (err) *err = m;
        return false;
    };
    std::error_code ec;
    if (present(journal_path(profile))) return fail("остался незавершённый импорт: перезапустите лаунчер");

    std::string uid = save_dir_name(profile);
    const bool new_uid = uid.empty();
    if (new_uid && present(profile / "account.uid")) return fail("файл account.uid в слоте повреждён");

    const fs::path root = profile / "save";
    fs::create_directories(root, ec);
    if (ec) return fail("не удалось создать папку " + root.u8string());
    if (is_link(root) || (!uid.empty() && is_link(root / uid)))
        return fail("папка сохранения слота является ссылкой (symlink или junction), импорт в неё запрещён");

    // Backup of the current save, verified, before anything in the slot changes.
    std::string why;
    if (!uid.empty() && fs::is_directory(root / uid, ec) && !fs::is_empty(root / uid, ec)) {
        if (!copy_save_tree(root / uid, backup_dir / "save" / uid, &why))
            return fail("резервная копия не получилась, слот не изменён: " + why);
    }

    std::map<std::string, std::string> j;
    if (new_uid) {
        // create_account_uid writes the file itself; the journal must name it first, so make it in a scratch folder.
        const fs::path scratch = profile / (".uid-" + token);
        if (!create_account_uid(scratch, &why)) return fail(why);
        uid = save_dir_name(scratch);
        if (uid.empty()) return fail("не удалось создать account.uid");
    }
    const fs::path target = root / uid, staging = root / (".import-" + token), old = root / (".old-" + token);
    j["state"] = "staging";
    j["uid"] = uid;
    j["token"] = token;
    j["new_uid"] = new_uid ? "1" : "0";
    if (!journal_write(profile, j)) return fail("не удалось записать журнал импорта, слот не изменён");

    auto undo = [&](const std::string &m) {
        std::string n, e;
        if (!save_tx_recover(profile, backup_dir / "rescue", &n, &e)) return fail(m + ". " + e);
        return fail(n.empty() ? m : m + ". " + n);
    };
    if (new_uid) {
        fs::rename(profile / (".uid-" + token) / "account.uid", profile / "account.uid", ec);
        std::error_code e2;
        fs::remove(profile / (".uid-" + token), e2);
        if (ec) return undo("не удалось создать account.uid");
    }
    if (save_tx_crash_after == 1) return fail("crash 1");

    if (!copy_save_tree(source, staging, &why)) return undo("не удалось подготовить новое сохранение, слот не изменён: " + why);
    if (!za_check_main(staging / "main").ok) return undo("подготовленная копия не прошла проверку, слот не изменён");
    if (save_tx_crash_after == 2) return fail("crash 2");

    j["state"] = "swapping";
    if (!journal_write(profile, j)) return undo("не удалось записать журнал импорта, слот не изменён");
    if (present(target) && !move_dir(target, old, &why)) return undo("не удалось убрать текущее сохранение: " + why);
    if (save_tx_crash_after == 3) return fail("crash 3");
    if (!move_dir(staging, target, &why)) return undo("не удалось поставить новое сохранение: " + why);
    if (save_tx_crash_after == 4) return fail("crash 4");

    fs::remove_all(old, ec);   // the verified backup keeps it
    fs::remove(journal_path(profile), ec);
    return true;
}
