// Checks quote_arg (cmdline.hpp) against the reader Windows itself uses, CommandLineToArgvW.
// Build and run from launcher-lumen/: x86_64-w64-mingw32-clang++ -std=c++17 -static tests/test_cmdline.cpp -lshell32 -o test_cmdline.exe
#include "../cmdline.hpp"

#include <windows.h>
#include <shellapi.h>

#include <cstdio>
#include <vector>

int main() {
    const std::vector<std::wstring> args = {
        L"--out", L"D:\\My Games\\", L"--base", L"F:\\Pokemon Legends Z-A [NSZ]\\игра.nsz", L"C:\\plain", L"",
        L"two\\\\", L"a\"b", L"a\\\"b", L"a\\\\\"", L"\\\\server\\share dir\\", L"tab\there"};
    std::wstring cmd = L"\"C:\\Lumen Recast\\python\\python.exe\"";
    for (const std::wstring &a : args) cmd += L" " + quote_arg(a);
    int argc = 0, fails = 0;
    wchar_t **argv = CommandLineToArgvW(cmd.c_str(), &argc);
    if (!argv || argc != (int)args.size() + 1) {
        printf("FAIL: %d arguments came back, %d were given\n", argc - 1, (int)args.size());
        return 1;
    }
    for (size_t i = 0; i < args.size(); i++) {
        bool ok = args[i] == argv[i + 1];
        printf("%s argument %d\n", ok ? "ok:  " : "FAIL:", (int)i);
        fails += !ok;
    }
    LocalFree(argv);
    // what the launcher did before: the folder's last backslash hides the closing quote
    std::wstring plain = L"x \"--out\" \"D:\\My Games\\\" \"--base\" \"game.nsz\"";
    argv = CommandLineToArgvW(plain.c_str(), &argc);
    if (argv && argc == 5) printf("FAIL: plain quoting passes too, the test proves nothing\n"), fails++;
    LocalFree(argv);
    return fails ? 1 : 0;
}
