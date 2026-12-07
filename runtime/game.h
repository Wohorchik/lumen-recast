// The game this build runs: identity, main thread and boot checks, from games/<game>/game.toml.
//
// tools/build_game.py --game <name> reads the profile (tools/game_profile.py) and writes `rt_game` into the generated
// modules.c, next to the layout and the version, so the prebuilt runtime library stays the same for every game. A
// value of 0 means "not known for this game": the code that reads it then takes the value from the game's own files
// (main.npdm) or skips the check, and says so in the log.
#pragma once
#include <stdint.h>

#define RT_GAME_MAX_INITS 12

typedef struct {
    const char *name;     // module name, as in layout.h ("main", "subsdk0", "sdk")
    uint64_t entries;     // DT_INIT_ARRAYSZ / 8 the version is known to have
} RtGameInit;

typedef struct {
    const char *id;               // profile folder name: "totk", "za"
    const char *name;             // display name
    uint64_t program_id;          // GetInfo 18, the save data owner, the Atmosphere contents/<id> folder of mods
    char program_hex[17];         // program_id as 16 upper-case hex digits
    // main.npdm META: what the profile expects (0: take what main.npdm says)
    int npdm_priority;            // META+0xE; -1: take it from main.npdm
    int npdm_core;                // META+0xF; -1: take it from main.npdm
    uint64_t npdm_stack;          // META+0x1C
    // --boot checkpoints for the built version: return addresses in main (0: not known, logged but not checked)
    uint64_t boot_checkpoint_ret; // nnMain's nn::oe::SetFocusHandlingMode call
    uint64_t boot_nvn_ret;        // the first nvnBootstrapLoader call
    // init_array sizes the version is known to have, in DT_INIT order; none: every loaded module in load order,
    // counts not checked
    int ninits;
    RtGameInit inits[RT_GAME_MAX_INITS];
} RtGame;

extern const RtGame rt_game;      // modules.c (tools/build_game.py)
