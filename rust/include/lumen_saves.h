// Bringing a save into a slot, answered by liblumen_launcher.a (rust/crates/launcher/src/saves). launcher-lumen/rust/
// answers slots/save_fs.hpp, save_tx.hpp and save_importer.hpp with these; nothing else includes this file.
//
// Paths and callbacks are as in lumen_launcher.h. The functions called back run C++ code and must not throw. An int32_t
// result is 1 for yes or done, 0 for no; every 0 with an `err` beside it has said why.
#pragma once
#include "lumen_launcher.h"

// Receives a message to the player, one phrase per call, in reading order: saves/mod.rs Phrase, what it is about
// (UTF-8, not terminated) and the system's error number, for the phrases that have them.
typedef struct {
    void (*say)(void *ctx, int32_t phrase, const char *about, size_t n, int32_t error);
    void *ctx;
} LumenSay;

// slots.cpp create_account_uid and save_dir_name: the one place that knows account.uid.
typedef struct {
    int32_t (*create)(void *ctx, const LumenPathChar *folder);
    void (*name)(void *ctx, const LumenPathChar *folder, char out[40]);   // NUL-terminated, "" when there is none
    void *ctx;
} LumenAccount;

typedef struct {
    const char *title_id, *game_version;   // of the game this launcher runs
    int32_t (*unpack)(void *ctx, const LumenPathChar *zip, const LumenPathChar *folder);   // slots/zip.hpp
    void (*main_refused)(void *ctx, const LumenPathChar *main);   // find the words for it now, the file may go away
    void (*found)(void *ctx, const LumenPathChar *root, const LumenPathChar *temp);   // once; temp is NULL when unused
    void *ctx;
    LumenSay warning, err;
} LumenSourceAsk;

typedef struct {
    int32_t ok;
    int32_t kind;                 // saves/import.rs Kind
    int32_t known_size;           // from here on as in LumenSaveCheck
    uint64_t size;
    int64_t revision;
    uint64_t blocks;
} LumenSaveSource;

#ifdef __cplusplus
extern "C" {
#endif

// slots/save_fs.hpp
int32_t lumen_is_link(const LumenPathChar *p);
int32_t lumen_list_save_files(const LumenPathChar *root,
                              void (*each)(void *ctx, const char *rel, size_t n, uint64_t size), void *ctx,
                              LumenSay err);
int32_t lumen_copy_save_tree(const LumenPathChar *src, const LumenPathChar *dst, LumenSay err);
int32_t lumen_file_sha256(const LumenPathChar *file, uint8_t out[32]);

// slots/save_tx.hpp. crash_after is the tests' save_tx_crash_after. note stays silent when there was nothing to do.
int32_t lumen_save_tx_install(const LumenPathChar *profile, const LumenPathChar *source,
                              const LumenPathChar *backup_dir, const char *token, int32_t crash_after,
                              LumenAccount account, LumenSay err);
int32_t lumen_save_tx_recover(const LumenPathChar *profile, const LumenPathChar *rescue_dir, LumenAccount account,
                              LumenSay note, LumenSay err);

// slots/save_importer.hpp. temps gets the unpacked archive or the copy of a picked file; gone again on a 0.
LumenSaveSource lumen_resolve_save_source(const LumenPathChar *source, const LumenPathChar *temps, LumenSourceAsk ask);

#ifdef __cplusplus
}
#endif
