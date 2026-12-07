// Function hooks: a host function that runs at a guest function's start, before its body (LZA-Recomp's mechanism,
// minimal: no build tables, no plugins). The generated code calls FN_ENTER(addr) first (cpu.h): for a hooked address
// the bit in g_fnhook_bits is set and rt_fnhook runs the hook; a hook that returns 1 ends the guest function at once.
// rt_call_original runs the game's own body past the hook (the next FN_ENTER of that function is let through).
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "dispatch.h"
#include "fnhook.h"

uint8_t g_fnhook_bits[1 << 17];

#define NHOOK 256   // hooked addresses: a small table, one entry per hook
static struct { uint64_t addr; FnHook fn; } hooks[NHOOK];
static __thread uint64_t bypass;   // rt_call_original: the next entry at this address runs the body

static uint32_t slot_of(uint64_t addr) { return (uint32_t)((addr >> 2) * 0x9E3779B1u) & (NHOOK - 1); }

void rt_register_fnhook_at(uint64_t addr, FnHook fn) {
    uint32_t s = slot_of(addr);
    while (hooks[s].addr && hooks[s].addr != addr) s = (s + 1) & (NHOOK - 1);
    if (!hooks[s].addr) {
        hooks[s].addr = addr;
        g_fnhook_bits[(addr >> 5) & 0x1ffff] |= (uint8_t)(1u << ((addr >> 2) & 7));
    }
    hooks[s].fn = fn;
}

int rt_fnhook(Cpu *c, uint64_t addr) {
    if (bypass == addr) { bypass = 0; return 0; }
    uint32_t s = slot_of(addr);
    while (hooks[s].addr) {
        if (hooks[s].addr == addr) return hooks[s].fn(c, addr);
        s = (s + 1) & (NHOOK - 1);
    }
    return 0;
}

void rt_call_original(Cpu *c, uint64_t addr) {
    GuestFn f = rt_dispatch_lookup(addr);
    if (!f) rt_fatal("fnhook: no lifted function at %#llx", (unsigned long long)addr);
    bypass = addr;
    f(c);
    bypass = 0;
}
