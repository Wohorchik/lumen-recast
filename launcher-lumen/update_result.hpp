// What the updater (updater/lumen_updater.py) answered, read for the launcher's update panel: the JSON line a command
// prints, updates\last-run.json and updates\update-state.json, and the player's words for each error. No Windows and no
// launcher parts here, so tests/test_update_result.cpp covers it. tests/updater_test.py checks that every error text
// looked for in why() is still one the updater writes.
#pragma once
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <map>
#include <string>

#include "lang.hpp"

namespace upd {

struct Value {
    char kind = 0;      // s string, b true/false, n number, 0 null, a list or an object (their contents are not kept)
    std::string text;   // the string as UTF-8, else as written
};
using Fields = std::map<std::string, Value>;

// The top-level fields of one JSON object. Only whole, well-formed objects are accepted.
class Reader {
public:
    explicit Reader(const std::string &text) : t(text) {}

    bool object(Fields *out) {
        if (!value(nullptr, out, 0)) return false;
        space();
        return at == t.size() && top_is_object;
    }

private:
    const std::string &t;
    size_t at = 0;
    bool top_is_object = false;

    void space() {
        while (at < t.size() && (t[at] == ' ' || t[at] == '\t' || t[at] == '\r' || t[at] == '\n')) at++;
    }
    bool eat(char c) {
        space();
        if (at >= t.size() || t[at] != c) return false;
        at++;
        return true;
    }
    bool hex4(unsigned *u) {
        if (t.size() - at < 4) return false;
        *u = 0;
        for (int i = 0; i < 4; i++) {
            char c = t[at++];
            int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (d < 0) return false;
            *u = *u * 16 + (unsigned)d;
        }
        return true;
    }
    static void utf8(unsigned u, std::string *o) {
        if (u < 0x80) *o += (char)u;
        else if (u < 0x800) *o += (char)(0xC0 | u >> 6), *o += (char)(0x80 | (u & 63));
        else if (u < 0x10000) *o += (char)(0xE0 | u >> 12), *o += (char)(0x80 | (u >> 6 & 63)), *o += (char)(0x80 | (u & 63));
        else
            *o += (char)(0xF0 | u >> 18), *o += (char)(0x80 | (u >> 12 & 63)), *o += (char)(0x80 | (u >> 6 & 63)),
                *o += (char)(0x80 | (u & 63));
    }
    bool string(std::string *o) {
        if (!eat('"')) return false;
        while (at < t.size()) {
            char c = t[at++];
            if (c == '"') return true;
            if ((unsigned char)c < 0x20) return false;
            if (c != '\\') {
                *o += c;
                continue;
            }
            if (at >= t.size()) return false;
            switch (c = t[at++]) {
            case '"': case '\\': case '/': *o += c; break;
            case 'n': *o += '\n'; break;
            case 't': *o += '\t'; break;
            case 'r': *o += '\r'; break;
            case 'b': case 'f': *o += ' '; break;
            case 'u': {
                unsigned u, low;
                if (!hex4(&u)) return false;
                if (u >= 0xD800 && u < 0xDC00) {   // the first half of a pair
                    if (t.compare(at, 2, "\\u")) return false;
                    at += 2;
                    if (!hex4(&low) || low < 0xDC00 || low > 0xDFFF) return false;
                    u = 0x10000 + ((u - 0xD800) << 10) + (low - 0xDC00);
                } else if (u >= 0xDC00 && u < 0xE000) return false;
                utf8(u, o);
                break;
            }
            default: return false;
            }
        }
        return false;
    }
    // fields: where the members of this object go (the top one only)
    bool value(Value *v, Fields *fields, int depth) {
        Value none;
        if (!v) v = &none;
        space();
        if (at >= t.size() || depth > 32) return false;
        char c = t[at];
        if (c == '"') return v->kind = 's', string(&v->text);
        if (c == '{') {
            at++;
            v->kind = 'a';
            if (!depth) top_is_object = true;
            if (eat('}')) return true;
            do {
                std::string key;
                Value member;
                if (!string(&key) || !eat(':') || !value(&member, nullptr, depth + 1)) return false;
                if (fields) (*fields)[key] = member;
            } while (eat(','));
            return eat('}');
        }
        if (c == '[') {
            at++;
            v->kind = 'a';
            if (eat(']')) return true;
            do
                if (!value(nullptr, nullptr, depth + 1)) return false;
            while (eat(','));
            return eat(']');
        }
        size_t from = at;
        while (at < t.size() && (isalnum((unsigned char)t[at]) || t[at] == '-' || t[at] == '+' || t[at] == '.')) at++;
        v->text = t.substr(from, at - from);
        if (v->text == "true" || v->text == "false") v->kind = 'b';
        else if (v->text == "null") v->kind = 0;
        else if (!v->text.empty() && (isdigit((unsigned char)v->text[0]) || v->text[0] == '-')) v->kind = 'n';
        else return false;
        return true;
    }
};

inline bool parse(const std::string &text, Fields *out) {
    out->clear();
    if (Reader(text).object(out)) return true;
    out->clear();
    return false;
}

inline std::string str(const Fields &f, const char *key) {
    auto i = f.find(key);
    return i != f.end() && i->second.kind == 's' ? i->second.text : "";
}
inline bool flag(const Fields &f, const char *key) {
    auto i = f.find(key);
    return i != f.end() && i->second.kind == 'b' && i->second.text == "true";
}
inline long long number(const Fields &f, const char *key) {
    auto i = f.find(key);
    return i != f.end() && i->second.kind == 'n' ? atoll(i->second.text.c_str()) : 0;
}

// The answer in a command's output: the last line that is a JSON object (a Python warning may stand before it).
inline bool parse_output(const std::string &out, Fields *f) {
    for (size_t end = out.size(); end > 0;) {
        size_t nl = out.rfind('\n', end - 1), from = nl == std::string::npos ? 0 : nl + 1;
        if (parse(out.substr(from, end - from), f)) return true;
        end = nl == std::string::npos ? 0 : nl;
    }
    f->clear();
    return false;
}

// "0.3.13+973c626" as the player sees it: 0.3.13 (the part after + is the commit).
inline std::string shown_version(const std::string &v) {
    return v.substr(0, std::min<size_t>(v.find('+'), 24));
}

// The first line of update-pubkey.txt says something: only then can a check work.
inline bool has_key(const std::string &file) { return file.find_first_not_of(" \t\r\n") != std::string::npos; }

inline const char *no_key() {
    return tr("Обновление кнопкой в этой версии ещё не включено. Новые версии можно скачать на странице проекта.",
    "Updating with a button is not enabled in this version yet. New versions can be downloaded from the project page.");
}

struct Why {
    std::string text;
    bool page = false;   // offer the project's download page
};

// The player's words for an "error" of the updater.
inline Why why(const std::string &e) {
    auto has = [&](const char *part) { return e.find(part) != std::string::npos; };
    const bool space = has("not enough free disk space");
    if (has("previous version restored"))
        return {std::string(tr("Обновление не установилось, прежняя версия возвращена.",
                "The update was not installed, the previous version is back.")) +
                (space ? tr(" Не хватило места на диске.", " Not enough disk space.") : tr(" Попробуйте ещё раз.", " Try again."))};
    if (space) return {tr("Не хватает места на диске. Освободите место и попробуйте снова.",
                "Not enough disk space. Free some and try again.")};
    if (has("no public key") || has("not a base64 Ed25519 public key")) return {no_key(), true};
    if (has("another update or the game setup is running"))
        return {tr("Сейчас уже идёт обновление или установка игры. Дождитесь окончания и попробуйте снова.",
                "An update or a game setup is already running. Wait for it to finish and try again.")};
    if (has("the launcher is still running"))
        return {tr("Обновление не началось: лаунчер не закрылся вовремя. Попробуйте ещё раз.",
                "The update did not start: the launcher did not close in time. Try again.")};
    if (has("download failed: HTTP Error 404"))
        return {tr("На странице проекта пока нет обновления для этой кнопки. Попробуйте позже.",
                "The project page has no update for this button yet. Try later."), true};
    if (has("download failed: HTTP Error")) return {tr("GitHub сейчас не отвечает как надо. Попробуйте позже.",
                "GitHub is not answering properly right now. Try later."), true};
    if (has("download failed")) return {tr("Нет связи с GitHub. Проверьте интернет и попробуйте снова.",
                "No connection to GitHub. Check your internet and try again.")};
    if (has("manifest signature is wrong") || has("does not match the manifest") || has("size mismatch") ||
        has("hash mismatch") || has("archive lacks"))
        return {tr("Скачанное обновление не прошло проверку, поэтому не установлено. Попробуйте позже.",
                "The downloaded update failed verification, so it was not installed. Try later.")};
    if (has("was unpacked by hand over the last update"))
        return {tr("Вернуть прошлую версию нельзя: после обновления вы распаковали поверх другую версию.",
                "Cannot go back to the previous version: another one was unpacked over the update."), true};
    if (has("nothing to roll back") || has("the state file names no backup") || has("the backup of the last update") ||
        has("the journal of the last update"))
        return {tr("Вернуть прошлую версию нельзя: её копии нет или она повреждена.",
                "Cannot go back to the previous version: its copy is missing or damaged."), true};
    if (has("the cryptography module is missing"))
        return {tr("В папке лаунчера не хватает файлов. Скачайте Lumen Recast заново.",
                "Files are missing from the launcher folder. Download Lumen Recast again."), true};
    if (has("Errno 13") || has("WinError 5]") || has("WinError 32]"))
        return {tr("Windows не дала изменить файлы. Закройте программы, которые их держат, и проверьте права на папку.",
                "Windows did not allow changing the files. Close programs that hold them and check the folder permissions.")};
    return {tr("Обновить не получилось. Подробности в журнале.", "The update failed. See the log for details."), true};
}

// updates\update-state.json: what the launcher offers without asking anything on the network.
struct State {
    bool damaged = false;       // the files of an update may be half replaced: a check offers the release again
    bool interrupted = false;   // an update or a rollback was cut off and can be undone
    bool done = false;          // the last update is in place and names its backup
    bool rebuild = false;       // that update asked for the game to be set up again
    std::string from, backup;   // the version before it and the name of its backup folder
};
inline State read_state(bool exists, const std::string &text) {
    State s;
    if (!exists) return s;
    Fields f;
    if (!parse(text, &f)) {
        s.damaged = true;
        return s;
    }
    const std::string status = str(f, "status"), name = str(f, "backup");
    s.damaged = status == "damaged";
    s.interrupted = status == "applying" || status == "rolling-back";
    s.rebuild = flag(f, "requires_rebuild");
    s.from = str(f, "from_version");
    // a folder of updates\ and nothing else; the updater itself checks what is in it
    if (name.compare(0, 7, "backup-") == 0 && name.find_first_of("/\\:") == std::string::npos) s.backup = name;
    // from == to: a repair of damaged files; going "back" would bring the damaged ones back
    s.done = status == "done" && !s.backup.empty() && !s.from.empty() && s.from != str(f, "to_version");
    return s;
}

// updates\last-run.json as the player's news after the restart.
struct News {
    std::string text;
    bool bad = false, rebuild = false, page = false;
};
inline News read_news(const std::string &text, const State &st) {
    News n;
    Fields f;
    if (!parse(text, &f) || str(f, "cmd").empty()) {
        n.text = tr("Не удалось прочитать, чем закончилось обновление. Нажмите «Проверить обновления».",
                "Could not read how the update ended. Press “Check for updates”.");
        n.bad = true;
        return n;
    }
    const std::string status = str(f, "status"), error = str(f, "error");
    if (status == "updated") {
        n.text = tr("Обновлено до версии ", "Updated to version ") + shown_version(str(f, "to")) + ".";
        n.rebuild = flag(f, "requires_rebuild");
        if (n.rebuild) n.text += tr(" Чтобы обновилась и сама игра, установите её заново. Сохранения останутся.",
                " To update the game itself too, install it again. Your saves are kept.");
    } else if (status == "rolled-back") {
        n.text = tr("Возвращена версия ", "Returned to version ") + shown_version(str(f, "version")) + ".";
        if (st.rebuild) n.text += tr(" Если после обновления вы ставили игру заново, поставьте её ещё раз.",
                " If you reinstalled the game after the update, install it once more.");
        n.rebuild = st.rebuild;
    } else if (status == "up-to-date") {
        n.text = tr("У вас уже последняя версия.", "You already have the latest version.");
    } else {
        Why w = why(error);
        n.text = w.text;
        n.page = w.page;
        n.bad = true;
    }
    return n;
}

}  // namespace upd
