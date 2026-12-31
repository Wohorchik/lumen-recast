// The mod installer of liblumen_launcher.a (rust/crates/launcher/src/mods.rs), which launcher-lumen/rust/mods_rs.cpp
// answers mods/mod_install.hpp with. Paths, texts and the rules of lumen_launcher.h hold here too.
#pragma once
#include "lumen_launcher.h"

// mods::Item. Its texts live as long as the call they are passed to.
typedef struct {
    const char *name;
    size_t name_len;
    const char *root;
    size_t root_len;
    uint64_t files, bytes;
    int32_t exists, romfs, code, install;
} LumenModItem;

typedef struct {
    void (*put)(void *ctx, const LumenModItem *item);
    void *ctx;
} LumenModItems;

typedef struct {
    int32_t (*step)(void *ctx, uint64_t written);   // bytes written since the last call; 0 from it cancels the install
    void *ctx;
} LumenModStep;

#ifdef __cplusplus
extern "C" {
#endif

// The three return a mods::Status by its number, 99 for a bug inside. detail gets Plan::detail or Result::detail;
// blocked and installed are called once for every name.
int32_t lumen_mod_probe(const LumenPathChar *zip, const LumenPathChar *mods, LumenModItems items, LumenText blocked,
                        uint64_t *bytes, LumenText detail);
// choice: the items of the probe, with the player's choice in install.
int32_t lumen_mod_apply(const LumenPathChar *zip, const LumenPathChar *mods, const LumenModItem *choice, size_t n,
                        LumenModStep step, LumenText installed, LumenText detail);
int32_t lumen_mod_recover(const LumenPathChar *mods, LumenText detail);

#ifdef __cplusplus
}
#endif
