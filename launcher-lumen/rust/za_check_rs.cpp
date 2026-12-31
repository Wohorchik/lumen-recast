// slots/za_check.hpp answered by Rust (rust/crates/core/src/zasave.rs), in place of slots/za_check.cpp.
#include "../slots/za_check.hpp"

#include "../lang.hpp"
#include "bridge.hpp"

static ZaCheck told(const LumenSaveCheck &r) {
    ZaCheck c;
    c.ok = r.refusal == 0;
    c.size = r.size;
    c.known_size = r.known_size != 0;
    c.revision = r.revision;
    c.blocks = (size_t)r.blocks;
    switch (r.refusal) {
    case 0: break;
    case 1: c.error = tr("неподходящий размер файла main", "the main file has the wrong size"); break;
    case 2:
        c.error = tr("хеш не совпал: это не сохранение Pokémon Legends Z-A или оно повреждено",
                     "hash mismatch: this is not a Pokémon Legends Z-A save or it is damaged");
        break;
    case 3:
        c.error = tr("структура блоков не похожа на сохранение Pokémon Legends Z-A (повреждено или другая игра)",
                     "the block structure does not look like a Pokémon Legends Z-A save (damaged or another game)");
        break;
    default:
        c.error = tr("файл main не читается или слишком большой", "the main file cannot be read or is too large");
    }
    return c;
}

ZaCheck za_check_bytes(const unsigned char *data, size_t n) { return told(lumen_za_check_bytes(data, n)); }
ZaCheck za_check_main(const std::filesystem::path &main_file) { return told(lumen_za_check_file(main_file.c_str())); }

std::string sha256_hex(const unsigned char *p, size_t n) {
    static const char digit[] = "0123456789abcdef";
    uint8_t d[32];
    lumen_sha256(p, n, d);
    std::string s;
    for (uint8_t b : d) s += digit[b >> 4], s += digit[b & 15];
    return s;
}
