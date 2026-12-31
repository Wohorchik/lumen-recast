// The launcher's side of liblumen_launcher.a (rust/crates/launcher). launcher-lumen/rust/ answers the launcher's own
// C++ headers with these; nothing else includes this file.
//
// Paths are NUL-terminated strings of the system's own kind (std::filesystem::path::c_str()). Text comes back through a
// callback in UTF-8, so no memory changes hands. No function throws or unwinds; 99 as an error number is a bug inside.
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
typedef wchar_t LumenPathChar;
#else
typedef char LumenPathChar;
#endif

typedef struct {
    void (*put)(void *ctx, const char *text, size_t n);   // NULL: the text is not wanted
    void *ctx;
} LumenText;

typedef struct {
    const char *name;             // "dir/file", UTF-8
    size_t name_len;
    const char *data;             // used when src is NULL
    size_t data_len;
    const LumenPathChar *src;     // a file to read
} LumenPackItem;

typedef struct {
    int32_t refusal;              // 0 a good save, 1 its size, 2 the hash, 3 the blocks, 4 the file cannot be read
    int32_t known_size;
    uint64_t size;
    int64_t revision;             // -1 when the save has none
    uint64_t blocks;
} LumenSaveCheck;

#ifdef __cplusplus
extern "C" {
#endif

// slots/zip.hpp. 0, or an error number (savezip.rs Error); detail gets the name or path an error is about.
int32_t lumen_save_unzip(const LumenPathChar *zip, const LumenPathChar *dest, LumenText detail);
int32_t lumen_save_zip(const LumenPathChar *zip, const LumenPackItem *items, size_t n, uint16_t dos_time,
                       uint16_t dos_date, LumenText detail);
uint32_t lumen_crc32(const uint8_t *p, size_t n, uint32_t crc);

// slots/za_check.hpp
LumenSaveCheck lumen_za_check_bytes(const uint8_t *p, size_t n);
LumenSaveCheck lumen_za_check_file(const LumenPathChar *file);
void lumen_sha256(const uint8_t *p, size_t n, uint8_t out[32]);

#ifdef __cplusplus
}
#endif
