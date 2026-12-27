// The launcher's two languages. Every player-visible text is written in Russian and English side by side, as
// tr("Русский", "English") or, in a static table, as Text{"Русский", "English"}; tests/launcher_lang_test.py checks that
// none is left without its twin. The language follows the menu_lang setting, the F1 menu's one (launcher.cpp apply_lang).
#pragma once

namespace lang {

inline bool english = false;   // Russian until the launcher picks one; the libraries' tests read Russian

inline const char *tr(const char *ru, const char *en) { return english ? en : ru; }
inline const wchar_t *tr(const wchar_t *ru, const wchar_t *en) { return english ? en : ru; }

// A table entry: the choice is made when it is read, so a change of language shows at once. en may be left out for a
// text that is the same in both ("1280 × 720"). Pass get() to printf-like functions.
struct Text {
    const char *ru = "", *en = nullptr;
    Text() = default;
    constexpr Text(const char *r, const char *e = nullptr) : ru(r), en(e) {}
    const char *get() const { return english && en ? en : ru; }
    operator const char *() const { return get(); }
};

}  // namespace lang

using lang::Text;
using lang::tr;
