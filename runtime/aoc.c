// Add-on content: the Mega Dimension DLC of Pokémon Legends: Z-A 2.0.2.
//
// The DLC package is a licence. Its data (data id 0100F43008C45002, add-on index 2 of base id 0100F43008C45000) is a
// 604-byte RomFS that holds one empty keyfile.dat; everything the DLC unlocks is already in the 2.0.2 update the game
// runs from (found by LZA-Recomp 6f55c91 and PokeZ-ARecomp fa5d9f4 / 1911987). The installer
// (installer/prepare_za.py --dlc, tools/za_dlc.py) takes that RomFS out of the player's own DLC .nsp and writes it as
// files to <game folder>/aoc/0100f43008c45002/, beside romfs/. When that folder holds keyfile.dat, the game is told it
// owns add-on 2 and MountAddOnContent mounts the folder read-only; without it the answers are those of a console with
// no add-on content, as before.
//
// Lumen answers the SDK by function name (HOST_OVERRIDE), not by IPC, so the nn::aoc and nn::fs add-on functions are
// overridden here. The aoc:u service below (ipc.c) is a safety net for an nn::aoc function this list misses that
// reaches the SDK's own client code: it answers the commands the game sends on LZA and Hexveil (2, 3, 5, 7, 8, 10, 50).
//
// TOTK_AOC=0 (lumen.ini: aoc = 0) runs as without the DLC, for a comparison in a bug report.
// Logged once at start: "aoc: Mega Dimension present (<folder>)" or "aoc: no add-on content (<why>)"; the first calls
// of each function are logged with their caller.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "aoc.h"
#include "cfg.h"
#include "fnhook.h"
#include "fs.h"
#include "game.h"
#include "host.h"
#include "ipc.h"
#include "platform/platform.h"

#define ZA_PROGRAM_ID 0x0100F43008C44000ull
#define ZA_AOC_BASE_ID 0x0100F43008C45000ull   // index 1 (0100F43008C45001) is the Switch 2 Edition, not the DLC
#define ZA_AOC_INDEX 2
#define ZA_AOC_FOLDER "0100f43008c45002"       // ZA_AOC_BASE_ID + ZA_AOC_INDEX, as the installer writes it
#define ZA_AOC_KEYFILE "keyfile.dat"
#define AOC_CACHE_SIZE 0x1000u                 // QueryMountAddOnContentCacheSize: the buffer is not used by the host mount
#define R_FS_TARGET_NOT_FOUND (2u | 1002u << 9)

static char g_dir[PLAT_PATH_MAX * 2];
static int g_present;
static PlatOnce g_once = PLAT_ONCE_INIT;

typedef struct { int files, keyfile, others; uint64_t keyfile_size; } AocListing;

static int count_entry(const char *name, int kind, uint64_t size, void *ctx) {
    AocListing *l = ctx;
    l->files++;
    if (kind == PLAT_FS_FILE && !strcmp(name, ZA_AOC_KEYFILE)) l->keyfile = 1, l->keyfile_size = size;
    else l->others++;
    return 1;
}

static void scan(void *arg) {
    (void)arg;
    if (RT_TOTK || rt_game.program_id != ZA_PROGRAM_ID) return;   // (another game: no add-on content here)
    const char *romfs = rt_config()->romfs;
    const char *sep = romfs ? plat_last_sep(romfs) : NULL;
    if (sep) snprintf(g_dir, sizeof g_dir, "%.*s/aoc/%s", (int)(sep - romfs), romfs, ZA_AOC_FOLDER);
    else snprintf(g_dir, sizeof g_dir, "aoc/%s", ZA_AOC_FOLDER);
    if (!rt_knob("AOC", "1")) {
        rt_log("aoc: no add-on content (TOTK_AOC=0)");
        return;
    }
    if (rt_game_version != 202) {
        // The DLC needs the 2.0.0 update or later; 1.0.0 offered it stopped at its own check (Hexveil 097c6e4).
        rt_log("aoc: no add-on content (game version %d, the DLC is offered to 2.0.2 only)", rt_game_version);
        return;
    }
    if (!plat_dir_exists(g_dir)) {
        rt_log("aoc: no add-on content (no %s)", g_dir);
        return;
    }
    AocListing l = {0};
    plat_fs_list(g_dir, count_entry, &l);
    if (!l.keyfile) {
        rt_log("aoc: no add-on content (%s has no %s: set the DLC up again in the launcher)", g_dir, ZA_AOC_KEYFILE);
        return;
    }
    g_present = 1;
    rt_log("aoc: Mega Dimension present (%s)", g_dir);
    // The official data holds keyfile.dat alone, empty. Another package (Hexveil #383: 692 bytes, other files) makes
    // the title screen say "Downloadable content purchased" and the DLC's first mission never starts.
    if (l.others || l.keyfile_size)
        rt_log("aoc: WARNING: %s holds %d file(s) and keyfile.dat of %llu bytes; the official DLC data is one empty "
               "keyfile.dat. If the title screen does not say the DLC is ready, set the DLC up again from your own dump",
               g_dir, l.files, (unsigned long long)l.keyfile_size);
}

int aoc_present(void) {
    plat_once(&g_once, scan, NULL);
    return g_present;
}

// The first calls of each function, with the caller (a report of "the mission does not start" needs them).
static void trace(Cpu *c, const char *what, long long a, long long r) {
    static volatile int32_t n;
    int32_t k = plat_inc32(&n);
    if (k > 64) return;
    rt_log("aoc: %s(%lld) -> %lld (lr %#llx)", what, a, r, (unsigned long long)c->x[30]);
}

// ==== nn::aoc (SDK-internal initialisation and the public API)
static void ov_aoc_initialize(Cpu *c) { (void)c; aoc_present(); }
static void ov_aoc_finalize(Cpu *c) { (void)c; }
// int CountAddOnContent(): the add-on content packages of the running title the user owns and has installed.
static void ov_aoc_count(Cpu *c) {
    int n = aoc_present() ? 1 : 0;
    trace(c, "CountAddOnContent", 0, n);
    ret_x(c, (uint64_t)n);
}
// int ListAddOnContent(AddOnContentIndex *out, int offset, int count): their indices, from offset, at most count.
static void ov_aoc_list(Cpu *c) {
    int32_t *out = arg_p(c, 0);
    int offset = (int)arg_x(c, 1), count = (int)arg_x(c, 2);
    if (offset < 0 || count < 0) rt_fatal("aoc: ListAddOnContent range %d+%d", offset, count);
    int n = 0;
    if (aoc_present() && offset == 0 && count > 0) {
        if (!out) rt_fatal("aoc: ListAddOnContent: null output for %d entries", count);
        out[0] = ZA_AOC_INDEX;
        n = 1;
    }
    trace(c, "ListAddOnContent", offset, n);
    ret_x(c, (uint64_t)n);
}
// Bit64 GetAddOnContentBaseId(): the id the indices are added to.
static void ov_aoc_base_id(Cpu *c) {
    trace(c, "GetAddOnContentBaseId", 0, 0);
    ret_x(c, ZA_AOC_BASE_ID);
}
// Result PrepareAddOnContent(AddOnContentIndex): makes the add-on ready to mount; the host folder always is.
static void ov_aoc_prepare(Cpu *c) {
    int index = (int)arg_x(c, 0);
    uint32_t r = aoc_present() && index == ZA_AOC_INDEX ? 0 : R_FS_TARGET_NOT_FOUND;
    trace(c, "PrepareAddOnContent", index, r);
    ret_x(c, r);
}
// void GetAddOnContentListChangedEvent(nn::os::SystemEvent *out): aoc:u hands out a readable handle, attached with
// automatic clear, that the system signals when add-on content is installed or removed while the game runs. Host
// content never changes, so the event is created and never signalled. nn::os::SystemEvent holds only its
// SystemEventType, so the object's address is the event's.
static void ov_aoc_list_changed_event(Cpu *c) {
    uint64_t ev = arg_x(c, 0);
    if (!ev) rt_fatal("nn::aoc::GetAddOnContentListChangedEvent: null event");
    kern_bind_system_event(c, ev, 1);
}

// ==== nn::fs add-on content
// Result MountAddOnContent(const char *name, AddOnContentIndex, void *cache, size_t cacheSize): the DLC's RomFS files,
// read-only, under name:/.
static void ov_fs_aoc_mount(Cpu *c) {
    const char *name = arg_p(c, 0);
    int index = (int)arg_x(c, 1);
    uint32_t r = aoc_present() && index == ZA_AOC_INDEX ? fs_mount_aoc(name, g_dir) : R_FS_TARGET_NOT_FOUND;
    rt_log("aoc: MountAddOnContent(%s, %d) -> %#x (lr %#llx)", name ? name : "(null)", index, r,
           (unsigned long long)c->x[30]);
    ret_x(c, r);
}
// Result QueryMountAddOnContentCacheSize(size_t *out, AddOnContentIndex)
static void ov_fs_aoc_cache_size(Cpu *c) {
    uint64_t *n = arg_p(c, 0);
    int index = (int)arg_x(c, 1);
    int ok = aoc_present() && index == ZA_AOC_INDEX;
    if (n) *n = ok ? AOC_CACHE_SIZE : 0;
    trace(c, "QueryMountAddOnContentCacheSize", index, ok ? AOC_CACHE_SIZE : -1);
    ret_x(c, ok ? 0 : R_FS_TARGET_NOT_FOUND);
}

HOST_OVERRIDE("_ZN2nn3aoc10InitializeEv", ov_aoc_initialize);
HOST_OVERRIDE("_ZN2nn3aoc8FinalizeEv", ov_aoc_finalize);
HOST_OVERRIDE("_ZN2nn3aoc17CountAddOnContentEv", ov_aoc_count);
HOST_OVERRIDE("_ZN2nn3aoc16ListAddOnContentEPiii", ov_aoc_list);
HOST_OVERRIDE("_ZN2nn3aoc21GetAddOnContentBaseIdEv", ov_aoc_base_id);
HOST_OVERRIDE("_ZN2nn3aoc19PrepareAddOnContentEi", ov_aoc_prepare);
HOST_OVERRIDE("_ZN2nn3aoc31GetAddOnContentListChangedEventEPNS_2os11SystemEventE", ov_aoc_list_changed_event);
HOST_OVERRIDE("_ZN2nn2fs17MountAddOnContentEPKciPvm", ov_fs_aoc_mount);
HOST_OVERRIDE("_ZN2nn2fs31QueryMountAddOnContentCacheSizeEPmi", ov_fs_aoc_cache_size);

// ==== aoc:u (ipc.c), for SDK client code that reaches the service past the overrides above
static uint32_t g_event_w;
static PlatOnce g_event_once = PLAT_ONCE_INIT;
static void event_make(void *arg) { (void)arg; g_event_w = kern_event_new(); }

void aoc_handler(IpcSession *s, const IpcRequest *rq, IpcResponse *rs) {
    int present = aoc_present();
    static volatile int32_t logged;
    if (plat_inc32(&logged) <= 64) rt_log("aoc: aoc:u command %u (add-on %s)", rq->cmd, present ? "present" : "absent");
    switch (rq->cmd) {
    case 0: case 2: {   // CountAddOnContent(ByApplicationId)
        uint32_t n = present ? 1 : 0;
        IPC_OUT(rs, n);
        return;
    }
    case 1: case 3: {   // ListAddOnContent(ByApplicationId)(u32 offset, u32 count) -> u32 count, buffer of u32 indices
        uint32_t offset = IPC_ARG(rq, uint32_t, 0), count = IPC_ARG(rq, uint32_t, 4), n = 0;
        const IpcBuffer *b = rq->nb && rq->b[0].size ? &rq->b[0] : rq->nc && rq->c[0].size ? &rq->c[0] : NULL;
        if (present && offset == 0 && count > 0 && b && b->size >= 4) {
            uint32_t index = ZA_AOC_INDEX;
            memcpy(ipc_guest(b->addr, 4), &index, 4);
            if (b == &rq->c[0]) rs->xout[rs->nxout++] = (IpcBuffer){b->addr, 4, 0};
            n = 1;
        }
        IPC_OUT(rs, n);
        return;
    }
    case 4: case 5: {   // GetAddOnContentBaseId(ByApplicationId)
        uint64_t id = ZA_AOC_BASE_ID;
        IPC_OUT(rs, id);
        return;
    }
    case 6: case 7:     // PrepareAddOnContent(ByApplicationId)
    case 11: case 12:   // NotifyMountAddOnContent, NotifyUnmountAddOnContent
    case 50:            // CheckAddOnContentMountStatus
        return;
    case 8: case 10:    // GetAddOnContentListChangedEvent(WithProcessId): never signalled
        plat_once(&g_event_once, event_make, NULL);
        rs->copy[rs->ncopy++] = kern_event_readable(g_event_w);
        return;
    default: ipc_unimplemented(s, rq, rs);
    }
}

// ==== the DLC battle crash (ports-fixes item 10; PokeZ-ARecomp 5a0926b, #274)
// f_70009e198c (2.0.2) is a leaf getter that copies 48 bytes (three vectors) from an object's +0xc0 into v0-v2. Some of
// its callers (0x7002968c58, 0x7002971074, 0x70009df558) take the object from a handle without checking it, and in the
// first DLC mission's battle the object can already be gone: a read of 0xc0. Here the getter gives zeros for an object
// in the null page instead of crashing. The object register is x0 per Hexveil's description ("accessing 0xc0", a
// leaf with no frame); CHECK it in the lifted C of 2.0.2 before relying on this (README of the patch).
// TOTK_AOC_GUARD=0 turns the guard off. The hook needs FN_ENTER in that function: Z-A's patch table
// (recomp/patches-v202.txt) has no hook lines, so every function has it; a table that adds hook lines must list this one.
#define ZA_NULL_GETTER 0x70009e198cull

static int null_getter_hook(Cpu *c, uint64_t addr) {
    (void)addr;
    if (c->x[0] >= 0x10000) return 0;   // the object is there: the game's own body runs
    c->v[0] = c->v[1] = c->v[2] = 0;
    static volatile int32_t n;
    int32_t k = plat_inc32(&n);
    if (k <= 10 || !(k & (k - 1)))
        rt_log("aoc: guard: f_%llx called with no object (x0 %#llx, lr %#llx): zeros given back (%d so far)",
               (unsigned long long)ZA_NULL_GETTER, (unsigned long long)c->x[0], (unsigned long long)c->x[30], k);
    return 1;
}

// boot.c, before the guest runs: the start-up line and the guard.
void aoc_init(void) {
    aoc_present();
    if (RT_TOTK || rt_game_version != 202) return;
    if (rt_knob("AOC_GUARD", "1")) rt_register_fnhook_at(ZA_NULL_GETTER, null_getter_hook);
}
