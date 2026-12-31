#include "ini.h"

#include <windows.h>

#include <cctype>
#include <cstdio>

static std::string trim(const std::string &s) {
    // The runtime's trim (cfg.c): leading blanks and tabs, trailing blanks, tabs and CR.
    size_t b = 0, e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t')) b++;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r')) e--;
    return s.substr(b, e - b);
}

std::string ini_norm_key(const std::string &key) {
    std::string k;
    for (char c : key) k += (char)toupper((unsigned char)c);
    if (k.compare(0, 5, "TOTK_") == 0) k.erase(0, 5);
    return k;
}

static std::string lower(const std::string &s) {
    std::string r;
    for (char c : s) r += (char)tolower((unsigned char)c);
    return r;
}

// A setting line: not blank, not a comment, not a section, with '='. Fills the normalized key and the raw value.
static bool setting_of(const std::string &line, std::string *key, std::string *value) {
    std::string s = trim(line);
    if (s.empty() || s[0] == '#' || s[0] == ';' || s[0] == '[') return false;
    size_t eq = s.find('=');
    if (eq == std::string::npos) return false;
    *key = ini_norm_key(trim(s.substr(0, eq)));
    *value = trim(s.substr(eq + 1));
    return !key->empty();
}

// The section name of a "[name]" line, lower-case; false for any other line.
static bool section_of(const std::string &line, std::string *name) {
    std::string s = trim(line);
    if (s.size() < 2 || s[0] != '[') return false;
    size_t close = s.find(']');
    if (close == std::string::npos) return false;
    *name = lower(trim(s.substr(1, close - 1)));
    return true;
}

void IniFile::parse(const std::string &raw) {
    lines_.clear();
    dirty_ = false;
    std::string text = raw;
    bom_ = text.size() >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB &&
           (unsigned char)text[2] == 0xBF;
    if (bom_) text.erase(0, 3);
    crlf_ = text.empty() || text.find("\r\n") != std::string::npos || text.find('\n') == std::string::npos;
    size_t p = 0;
    while (p < text.size()) {
        size_t nl = text.find('\n', p);
        std::string line = text.substr(p, nl == std::string::npos ? std::string::npos : nl - p);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines_.push_back(line);
        if (nl == std::string::npos) break;
        p = nl + 1;
    }
}

std::string IniFile::text() const {
    std::string out;
    if (bom_) out = "\xEF\xBB\xBF";
    for (const std::string &l : lines_) {
        out += l;
        out += crlf_ ? "\r\n" : "\n";
    }
    return out;
}

bool IniFile::load(const std::wstring &path) {
    FILE *f = _wfopen(path.c_str(), L"rb");
    if (!f) {
        parse("");
        return GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES;   // missing is fine, unreadable is not
    }
    std::string data;
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) data.append(buf, n);
    bool ok = !ferror(f);
    fclose(f);
    parse(data);
    return ok;
}

bool IniFile::save(const std::wstring &path) const {
    std::wstring tmp = path + L".lumen-tmp";
    std::string data = text();
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    BOOL ok = WriteFile(h, data.data(), (DWORD)data.size(), &written, nullptr) && written == data.size();
    ok = FlushFileBuffers(h) && ok;
    CloseHandle(h);
    if (!ok || !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

bool IniFile::get(const std::string &key, std::string *value) const {
    std::string want = ini_norm_key(key), k, v, found;
    bool have = false;
    for (const std::string &l : lines_)
        if (setting_of(l, &k, &v) && k == want) {
            if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
            if (v.empty()) continue;   // cfg.c add(): "key =" is skipped and keeps an earlier value
            found = v;
            have = true;   // the later line wins, as in cfg.c add()
        }
    if (!have) return false;
    if (value) *value = found;
    return true;
}

void IniFile::set(const std::string &key, const std::string &value, const std::string &section) {
    std::string want = ini_norm_key(key), k, v;
    std::string line = lower(want) + " = " + value;
    std::vector<size_t> at;
    for (size_t i = 0; i < lines_.size(); i++)
        if (setting_of(lines_[i], &k, &v) && k == want) at.push_back(i);
    if (!at.empty()) {
        for (size_t j = 0; j + 1 < at.size(); j++) {
            lines_[at[j]] = "# " + lines_[at[j]];
            dirty_ = true;
        }
        size_t last = at.back();
        std::string cur;
        setting_of(lines_[last], &k, &cur);
        if (cur != value) {
            lines_[last] = line;
            dirty_ = true;
        }
        return;
    }
    // The very line unset() left is taken back, so switching a value off and on does not pile up comments.
    for (size_t i = lines_.size(); i-- > 0;)
        if (lines_[i] == "# " + line) {
            lines_[i] = line;
            dirty_ = true;
            return;
        }
    // No line yet: at the end of the section's own lines, before the blank lines that precede the next section.
    std::string want_sec = lower(section), name;
    for (size_t i = 0; i < lines_.size(); i++) {
        if (!section_of(lines_[i], &name) || name != want_sec) continue;
        size_t end = i + 1;
        while (end < lines_.size() && !section_of(lines_[end], &name)) end++;
        size_t ins = end;
        while (ins > i + 1 && trim(lines_[ins - 1]).empty()) ins--;
        lines_.insert(lines_.begin() + (long)ins, line);
        dirty_ = true;
        return;
    }
    if (!lines_.empty() && !trim(lines_.back()).empty()) lines_.push_back("");
    lines_.push_back("[" + section + "]");
    lines_.push_back(line);
    dirty_ = true;
}

bool IniFile::unset(const std::string &key) {
    std::string want = ini_norm_key(key), k, v;
    bool changed = false;
    for (std::string &l : lines_)
        if (setting_of(l, &k, &v) && k == want) {
            l = "# " + l;
            changed = true;
        }
    dirty_ = dirty_ || changed;
    return changed;
}

static std::vector<std::string> split_list(const std::string &list) {
    std::vector<std::string> out;
    for (size_t at = 0; at <= list.size();) {
        size_t end = list.find('|', at);
        if (end == std::string::npos) end = list.size();
        if (end > at) out.push_back(list.substr(at, end - at));
        at = end + 1;
    }
    return out;
}

bool list_has(const std::string &list, const std::string &name) {
    for (const std::string &n : split_list(list))
        if (n == name) return true;
    return false;
}

std::string list_with(const std::string &list, const std::string &name, bool in) {
    std::string out;
    for (const std::string &n : split_list(list))
        if (n != name) out += (out.empty() ? "" : "|") + n;
    if (in) out += (out.empty() ? "" : "|") + name;
    return out;
}

std::string get_fps_limit(const IniFile &ini) {
    std::string v, old;
    if (ini.get("fps_limit", &v)) return v;
    return ini.get("fps60", &old) && old == "0" ? "30" : "";
}

void set_fps_limit(IniFile &ini, const std::string &value, const std::string &section) {
    if (value.empty()) {
        ini.unset("fps_limit");
        ini.unset("fps60");
        return;
    }
    ini.set("fps_limit", value, section);
    if (value == "30" || value == "40" || value == "45" || value == "60")   // exact caps need FPS60 to match
        ini.set("fps60", value == "30" ? "0" : "1", section);
}
