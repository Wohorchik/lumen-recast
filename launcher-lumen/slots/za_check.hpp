// Checks the "main" file of a Pokemon Legends Z-A save: outer SHA-256, XOR pad, SCBlock walk and the blocks every Z-A
// save has. Read-only: nothing is re-encrypted or changed. Format description and sources: docs/saves.md.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>

struct ZaCheck {
    bool ok = false;
    std::string error;          // why not, in Russian, when !ok
    uint64_t size = 0;
    bool known_size = false;    // one of the sizes seen for a released game version
    long long revision = -1;    // block 0x0926555A: 0 base, 1 Mega Dimension, 2 end of life; -1 when absent
    size_t blocks = 0;
};

ZaCheck za_check_bytes(const unsigned char *data, size_t n);
ZaCheck za_check_main(const std::filesystem::path &main_file);

std::string sha256_hex(const unsigned char *p, size_t n);
