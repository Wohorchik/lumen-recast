// lumen.ini editor for the launcher: reads the file the way the runtime does (runtime/cfg.c,
// cfg_load) and writes changed keys back in place, so lines the launcher does not own (comments, F1 and F11 settings,
// bind_ lines, unknown keys) stay as they are.
#pragma once
#include <string>
#include <vector>

class IniFile {
public:
    // Reads path. A missing file is an empty file (returns true); false only when the file exists and cannot be read.
    bool load(const std::wstring &path);
    // Writes the lines to path through a temporary file and a rename. Keeps the file's own line ending.
    bool save(const std::wstring &path) const;

    // The value of key (case-insensitive, an optional TOTK_ prefix ignored) as the runtime sees it: the last
    // "key = value" line wins, surrounding double quotes are dropped, an empty value counts as unset.
    // Returns false when the key is unset.
    bool get(const std::string &key, std::string *value) const;

    // Sets key to value. Rewrites the last line that sets it (earlier ones are commented out so they cannot confuse a
    // reader); otherwise adds the line at the end of [section], creating the section at the end of the file.
    // The empty-value rule of get(): a "key =" line is skipped and keeps the earlier value, as cfg.c add() does.
    void set(const std::string &key, const std::string &value, const std::string &section);

    // Comments out every line that sets key, so the runtime uses its default. Returns whether a line changed.
    bool unset(const std::string &key);

    bool dirty() const { return dirty_; }
    const std::vector<std::string> &lines() const { return lines_; }

    // For tests: replace the content with text (as if read from a file).
    void parse(const std::string &text);
    std::string text() const;

private:
    std::vector<std::string> lines_;
    bool crlf_ = true;
    bool bom_ = false;
    bool dirty_ = false;
};

// A "|" separated list of names (mods_disabled): whether it has name, and the list with name added or taken out.
bool list_has(const std::string &list, const std::string &name);
std::string list_with(const std::string &list, const std::string &name, bool in);

// The frame limit as the runtime reads it (frame_rate.c limit_parse): fps_limit, or 30 when only the older fps60 = 0 is
// there; "" when unset. Setting it keeps fps60 in step, and "" takes both out, so the game runs at its default.
std::string get_fps_limit(const IniFile &ini);
void set_fps_limit(IniFile &ini, const std::string &value, const std::string &section);

// Key comparison used by the runtime: upper-case, without the TOTK_ prefix.
std::string ini_norm_key(const std::string &key);
