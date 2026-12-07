// Function hooks (fnhook.c): run a host function at a guest function's start (see cpu.h FN_ENTER).
#pragma once
#include <stdint.h>

#include "cpu.h"

// A hook: returns 1 to end the guest function at once (the registers it left are the result), 0 to run the body.
typedef int (*FnHook)(Cpu *c, uint64_t addr);

// Hook the guest function at addr (its start, a module address). Call before the guest runs; a second call replaces.
void rt_register_fnhook_at(uint64_t addr, FnHook fn);

// Run the game's own body of the function at addr from inside a hook (x0.. as the hook received them).
void rt_call_original(Cpu *c, uint64_t addr);
