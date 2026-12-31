// Checks update_result.hpp: the updater's answers as the launcher's update panel reads them. Needs no Windows, network,
// key or game. Build and run from launcher-lumen/: x86_64-w64-mingw32-clang++ -std=c++17 -static tests/test_update_result.cpp -o test_update_result.exe
#include "../update_result.hpp"

#include <cstdio>

static int fails;
static void check(bool ok, const char *what) {
    printf("%s %s\n", ok ? "ok:  " : "FAIL:", what);
    fails += !ok;
}
static bool has(const std::string &s, const char *part) { return s.find(part) != std::string::npos; }

int main() {
    using namespace upd;
    Fields f;

    check(parse_output("{\"current\": \"0.3.13+973c626\", \"latest\": \"0.4.0\", \"update_available\": true, \"requires_rebuild\": false, "
                       "\"size\": 154942826, \"notes\": \"Вода \\\"чище\\\" \\u0438 \\ud83d\\ude00\\n\\\"latest\\\": \\\"9\\\"\"}\r\n", &f) &&
              str(f, "latest") == "0.4.0" && flag(f, "update_available") && !flag(f, "requires_rebuild") &&
              number(f, "size") == 154942826 && str(f, "notes") == "Вода \"чище\" и \xF0\x9F\x98\x80\n\"latest\": \"9\"",
          "the answer of check, with quotes, a pair and a look-alike field in the notes");
    check(parse_output("{\"a\": 1}\nwarning: {odd\n{\"error\": \"x\"}\n\n", &f) && str(f, "error") == "x", "the last JSON line counts");
    check(parse("{\"x\": {\"error\": \"inner\"}, \"l\": [1, [\"]\"], {}], \"n\": null}", &f) && str(f, "error").empty() && f.size() == 3,
          "a nested field is not a field of the answer");
    check(str(f, "n").empty() && !flag(f, "n") && number(f, "l") == 0 && str(f, "none").empty(), "fields of another kind read as empty");
    bool any = false;
    for (const char *bad : {"", "[1]", "\"s\"", "{", "{\"a\": \"b", "{\"a\" 1}", "{\"a\": tru}", "{\"a\": 1} x", "{\"a\": \"\\ud83d\"}", "{\"a\": \"\\x\"}",
                            "{\"a\": 1,}", "Traceback (most recent call last):"})
        if (parse(bad, &f) || !f.empty()) printf("accepted: %s\n", bad), any = true;
    check(!any && !parse_output("Traceback\n  File\n", &f), "damaged answers are refused");
    check(!parse(std::string(5000, '[') + std::string(5000, ']'), &f), "deep nesting is refused, not followed");

    check(shown_version("0.3.13+973c626") == "0.3.13" && shown_version("0.4.0") == "0.4.0", "the version without the commit");
    check(!has_key("") && !has_key(" \r\n") && has_key("AAAA\n"), "an empty key file is no key");

    check(why("updates are not configured: no public key (updater/update-pubkey.txt)").text == no_key() &&
              why("no public key").page, "no key: said plainly, with the page");
    check(has(why("download failed: <urlopen error [Errno 11001] getaddrinfo failed>").text, "интернет"), "no internet");
    check(!has(why("download failed: HTTP Error 404: Not Found").text, "интернет"), "nothing published yet is not \"no internet\"");
    check(has(why("download failed: not enough free disk space for the update; free some space and update again").text, "места"),
          "a full disk during the download");
    check(has(why("update failed, previous version restored: not enough free disk space for").text, "прежняя версия возвращена") &&
              has(why("update failed, previous version restored: not enough free disk space for").text, "места"), "undone, disk full");
    check(has(why("another update or the game setup is running in this folder; wait until it ends").text, "уже идёт"), "folder in use");
    check(has(why("[WinError 5] Access is denied: 'x'").text, "Windows"), "no rights");
    check(!why("something new").text.empty() && !has(why("something new").text, "something"), "no English for the player");

    State s = read_state(false, "");
    check(!s.done && !s.damaged && !s.interrupted, "no state file: nothing to offer");
    check(read_state(true, "{\"status\": \"appl").damaged && read_state(true, "").damaged, "unreadable state");
    s = read_state(true, "{\"status\": \"done\", \"from_version\": \"0.3.13+1\", \"to_version\": \"0.4.0\", \"backup\": \"backup-0.3.13_1-20261224-101010\", \"requires_rebuild\": true}");
    check(s.done && s.rebuild && s.from == "0.3.13+1", "a finished update can be rolled back");
    check(!read_state(true, "{\"status\": \"done\", \"from_version\": \"0.4.0\", \"to_version\": \"0.4.0\", \"backup\": \"backup-1\"}").done,
          "a repair of the same version has nothing to go back to");
    check(!read_state(true, "{\"status\": \"done\", \"from_version\": \"1\", \"to_version\": \"2\", \"backup\": \"backup-/../../profile\"}").done &&
              !read_state(true, "{\"status\": \"done\", \"from_version\": \"1\", \"to_version\": \"2\", \"backup\": 7}").done, "a backup outside updates");
    for (const char *st : {"rolled-back", "applying", "rolling-back", "damaged"})
        check(!read_state(true, std::string("{\"from_version\": \"1\", \"to_version\": \"2\", \"backup\": \"backup-1\", \"status\": \"") + st + "\"}").done, st);
    check(read_state(true, "{\"status\": \"applying\"}").interrupted && read_state(true, "{\"status\": \"rolling-back\"}").interrupted, "interrupted");

    News n = read_news("{\n  \"status\": \"updated\",\n  \"to\": \"0.4.0\",\n  \"requires_rebuild\": true,\n  \"cmd\": \"apply\"\n}", s);
    check(!n.bad && n.rebuild && has(n.text, "0.4.0") && has(n.text, "заново"), "updated, the game has to be set up again");
    n = read_news("{\"status\": \"rolled-back\", \"version\": \"0.3.13+973c626\", \"cmd\": \"rollback\"}", State());
    check(!n.bad && !n.rebuild && has(n.text, "0.3.13.") && !has(n.text, "973c626"), "rolled back");
    n = read_news("{\"error\": \"nothing to roll back: version 0.6.0 was unpacked by hand over the last update (0.5.0)\", \"cmd\": \"rollback\"}", State());
    check(n.bad && has(n.text, "распаковали поверх"), "no way back over a release unpacked by hand");
    n = read_news("{\"error\": \"nothing to roll back\", \"cmd\": \"rollback\"}", State());
    check(n.bad && n.page, "a failure");
    check(read_news("{\"status\": \"upd", State()).bad && read_news("", State()).bad && read_news("{}", State()).bad, "a damaged last-run.json");
    return fails ? 1 : 0;
}
