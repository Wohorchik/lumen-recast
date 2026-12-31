// slots/save_importer.hpp answered by Rust (rust/crates/launcher/src/saves/import.rs), in place of
// slots/save_importer.cpp.
#include "../slots/save_importer.hpp"

#include <exception>

#include "../lang.hpp"
#include "../slots/zip.hpp"
#include "save_words.hpp"

namespace fs = std::filesystem;

static const char *kind_words(int32_t kind) {
    switch (kind) {   // rust/crates/launcher/src/saves/import.rs Kind
    case 1: return "ZIP";
    case 2: return tr("папка Lumen", "Lumen folder");
    case 3: return "ZIP Lumen";
    case 4: return "JKSV";
    case 5: return "Checkpoint";
    case 6: return "Ryujinx";
    case 7: return "yuzu";
    default: return tr("папка", "folder");
    }
}

bool resolve_save_source(const fs::path &src, const fs::path &tmp_parent, SaveSource *out, std::string *err) {
    struct Ctx {
        SaveSource *out;
        std::string said;   // why the archive or the last main was refused
    } ctx{out, {}};
    *out = SaveSource{};
    SayOut warning, why(&ctx.said);
    LumenSourceAsk ask{};
    ask.title_id = kZaTitleId;
    ask.game_version = kZaGameVersion;
    ask.unpack = [](void *c, const LumenPathChar *zip, const LumenPathChar *folder) noexcept -> int32_t {
        std::string &said = static_cast<Ctx *>(c)->said;
        try {
            return zip_extract(zip, folder, &said);
        } catch (const std::exception &e) {
            said = e.what();
            return 0;
        }
    };
    ask.main_refused = [](void *c, const LumenPathChar *main) noexcept {
        static_cast<Ctx *>(c)->said = za_check_main(main).error;
    };
    ask.found = [](void *c, const LumenPathChar *root, const LumenPathChar *temp) noexcept {
        SaveSource *out = static_cast<Ctx *>(c)->out;
        out->root = root;
        if (temp) out->temp = temp;
    };
    ask.ctx = &ctx;
    ask.warning = warning;
    ask.err = why;
    const LumenSaveSource r = lumen_resolve_save_source(src.c_str(), tmp_parent.c_str(), ask);
    if (!r.ok) return why.answer(0, err);
    out->kind = kind_words(r.kind);
    out->warning = warning.str();
    out->check.ok = true;
    out->check.size = r.size;
    out->check.known_size = r.known_size != 0;
    out->check.revision = r.revision;
    out->check.blocks = (size_t)r.blocks;
    return true;
}
