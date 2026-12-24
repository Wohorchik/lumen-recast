// One argument of a command line for CreateProcessW, quoted so that CommandLineToArgvW and the C runtime (python.exe)
// read back exactly the same text: a backslash is doubled only before a quote, and the closing quote counts. Plain
// L"\"" + arg + L"\"" turns the folder D:\My Games\ into D:\My Games" and swallows the arguments after it.
#pragma once
#include <string>

inline std::wstring quote_arg(const std::wstring &arg) {
    std::wstring out = L"\"";
    size_t slashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') {
            slashes++;
            continue;
        }
        out.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        slashes = 0;
        out += c;
    }
    out.append(slashes * 2, L'\\');
    return out + L"\"";
}
