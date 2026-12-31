// slots/save_fs.hpp answered by Rust (rust/crates/launcher/src/saves/tree.rs), in place of slots/save_fs.cpp, and the
// player's words for all of the save code (save_words.hpp).
#include "../slots/save_fs.hpp"

#include <algorithm>
#include <system_error>

#include "../lang.hpp"
#include "../slots/save_importer.hpp"   // kZaGameVersion
#include "save_words.hpp"

namespace fs = std::filesystem;

std::string save_words(int32_t phrase, const std::string &about, int32_t error) {
    const auto why = [&] { return std::error_code(error, std::system_category()).message(); };
    switch (phrase) {   // rust/crates/launcher/src/saves/mod.rs Phrase
    case 2: return ". ";

    case 10: return tr("в папке сохранения слишком много файлов", "the save folder has too many files");
    case 11:
        return tr("в папке сохранения есть ссылка (symlink или junction): ",
                  "the save folder contains a link (symlink or junction): ") + about;
    case 12: return tr("слишком глубокая вложенность папок: ", "folders are nested too deeply: ") + about;
    case 13: return tr("не читается файл: ", "cannot read file: ") + about;
    case 14:
        return tr("папка слишком большая для сохранения (больше 256 МБ или 2000 файлов)",
                  "the folder is too large for a save (more than 256 MB or 2000 files)");
    case 15: return tr("не читается папка: ", "cannot read folder: ") + about + " (" + why() + ")";
    case 16: return tr("не удалось создать папку ", "could not create folder ") + about;
    case 17:
        return tr("копия не совпала с оригиналом или не записалась: ",
                  "the copy does not match the original or was not written: ") + about;

    case 30: return tr("журнал импорта повреждён: ", "the import journal is damaged: ") + about;
    case 31:
        return tr("не удалось убрать прежнее сохранение в backup: ", "could not move the previous save to backup: ") +
               why();
    case 32:
        return tr("Импорт был прерван, после этого игра записала новое сохранение; прежнее перенесено в ",
                  "The import was interrupted and the game then wrote a new save; the previous one was moved to ") +
               about;
    case 33:
        return tr("не удалось вернуть прежнее сохранение из ", "could not restore the previous save from ") + about +
               ": " + why();
    case 34:
        return tr("Импорт был прерван: прежнее сохранение возвращено.",
                  "The import was interrupted: the previous save was restored.");
    case 35: return tr("Прерванный импорт завершён.", "The interrupted import was finished.");
    case 36:
        return tr("не удалось откатить прерванный импорт: ", "could not roll back the interrupted import: ") + why();
    case 37:
        return tr("Импорт был прерван до замены: сохранение слота не менялось.",
                  "The import was interrupted before the replacement: the slot's save was not changed.");
    case 38: return tr("не удалось удалить журнал импорта: ", "could not delete the import journal: ") + about;
    case 39:
        return tr("остался незавершённый импорт: перезапустите лаунчер",
                  "an unfinished import remains: restart the launcher");
    case 40: return tr("файл account.uid в слоте повреждён", "the slot's account.uid file is damaged");
    case 41:
        return tr("папка сохранения слота является ссылкой (symlink или junction), импорт в неё запрещён",
                  "the slot's save folder is a link (symlink or junction), importing into it is not allowed");
    case 42:
        return tr("резервная копия не получилась, слот не изменён: ", "the backup failed, the slot was not changed: ");
    case 43: return tr("не удалось создать account.uid", "could not create account.uid");
    case 44:
        return tr("не удалось записать журнал импорта, слот не изменён",
                  "could not write the import journal, the slot was not changed");
    case 45:
        return tr("не удалось подготовить новое сохранение, слот не изменён: ",
                  "could not prepare the new save, the slot was not changed: ");
    case 46:
        return tr("подготовленная копия не прошла проверку, слот не изменён",
                  "the prepared copy failed the check, the slot was not changed");
    case 47: return tr("не удалось убрать текущее сохранение: ", "could not move the current save away: ") + why();
    case 48: return tr("не удалось поставить новое сохранение: ", "could not put the new save in place: ") + why();
    case 49: return "crash " + about;

    case 60: return tr("не удалось распаковать ZIP: ", "could not unpack the ZIP: ");
    case 61: return tr("не удалось прочитать файл main", "could not read the main file");
    case 62: return tr("нужна папка, ZIP или файл main", "a folder, a ZIP or a main file is needed");
    case 63: return tr("папка или файл не найдены", "folder or file not found");
    case 64:
        return tr("в источнике слишком много файлов: выберите папку с сохранением, а не корень диска или «Загрузки»",
                  "the source has too many files: pick the save folder, not a drive root or “Downloads”");
    case 65: return tr("файл main найден, но не принят: ", "a main file was found but not accepted: ");
    case 66:
        return tr("в источнике нет файла main: это не сохранение Pokémon Legends Z-A",
                  "the source has no main file: this is not a Pokémon Legends Z-A save");
    case 67: return tr(": выберите саму папку сохранения", ": pick the save folder itself");
    case 68:
        return tr("Размер main незнаком (возможно, новая версия игры), но проверки пройдены. ",
                  "The size of main is unfamiliar (maybe a new game version), but the checks passed. ");
    case 69:
        return tr("В сохранении нет номера ревизии (очень старая версия игры?). ",
                  "The save has no revision number (a very old game version?). ");
    case 70:
        return tr("В источнике найдено несколько сохранений (", "Several saves were found in the source (") + about;
    case 71: return tr("), взято одно: ", "), one was taken: ") + about + ". ";
    case 72: return tr("повреждён manifest.json", "manifest.json is damaged");
    case 73:
        return tr("архив повреждён: файл ", "the archive is damaged: file ") + about +
               tr(" не совпадает с manifest.json", " does not match manifest.json");
    case 74:
        return tr("архив повреждён: нет файла ", "the archive is damaged: file ") + about +
               tr(" из manifest.json", " from manifest.json is missing");
    case 75:
        return tr("архив повреждён: в нём есть файлы, которых нет в manifest.json",
                  "the archive is damaged: it has files that are not in manifest.json");
    case 76:
        return tr("в manifest.json другая игра (title_id ", "manifest.json names another game (title_id ") + about +
               ")";
    case 77:
        return tr("Сохранение сделано на версии игры ", "The save was made on game version ") +
               (about.empty() ? std::string(tr("неизвестной", "unknown")) : about) +
               tr(", порт рассчитан на ", ", the port is made for ") + kZaGameVersion + ". ";
    case 78:
        return tr("Формат экспорта новее известного (version ", "The export format is newer than known (version ") +
               about + "). ";
    case 79:
        return std::string(tr("Версия игры в этом сохранении неизвестна; порт рассчитан на ",
                              "The game version of this save is unknown; the port is made for ")) + kZaGameVersion +
               tr(". Сохранение с более новой версии игры может не загрузиться. ",
                  ". A save from a newer game version may not load. ");
    default:
        return tr("внутренняя ошибка импорта, перезапустите лаунчер", "internal import error, restart the launcher");
    }
}

bool is_link(const fs::path &p) { return lumen_is_link(p.c_str()) != 0; }

bool list_save_files(const fs::path &root, std::vector<TreeEntry> *out, std::string *err) {
    struct Ctx {
        const fs::path &root;
        std::vector<TreeEntry> *out;
    } ctx{root, out};
    out->clear();
    const auto each = [](void *c, const char *rel, size_t n, uint64_t size) noexcept {
        const Ctx &ctx = *static_cast<Ctx *>(c);
        TreeEntry e;
        e.rel.assign(rel, n);
        e.abs = ctx.root;
        for (size_t a = 0, b; a < n; a = b + 1) {   // part by part, so that Windows gets its own separators
            b = std::min(e.rel.find('/', a), n);
            e.abs /= fs::u8path(e.rel.substr(a, b - a));
        }
        e.size = size;
        ctx.out->push_back(std::move(e));
    };
    SayOut why;
    return why.answer(lumen_list_save_files(root.c_str(), each, &ctx, why), err);
}

bool copy_save_tree(const fs::path &src, const fs::path &dst, std::string *err) {
    SayOut why;
    return why.answer(lumen_copy_save_tree(src.c_str(), dst.c_str(), why), err);
}

bool file_sha256(const fs::path &p, std::string *hex) {
    static const char digit[] = "0123456789abcdef";
    uint8_t d[32];
    if (!lumen_file_sha256(p.c_str(), d)) return false;
    hex->clear();
    for (uint8_t b : d) *hex += digit[b >> 4], *hex += digit[b & 15];
    return true;
}
