// Unknown OS calls: what the runtime does when the game reaches an SVC, a service, an IPC command or an SDK import the
// host does not implement.
//
// By default each of them stops the game with its name, the caller and a backtrace (svc.c, ipc.c, loader.c), so
// nothing is answered with a made-up success. Bringing up a new game (games/<game>/game.toml) needs the whole list,
// not the first entry of it, so TOTK_UNKNOWN=log turns them into one log line each and an error result:
//
//   unknown: <kind> <name> from <caller>       first time only per kind and name, then counted
//
// and writes the list (kind, name, calls, first caller) to the log once more at exit (rt_unknown_report). Kinds: svc,
// service, port, ipc (service and command id) and import (the symbol). The game then usually fails further on; the
// list says what to implement first.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "host.h"
#include "platform/platform.h"

#define MAX_UNKNOWN 1024

typedef struct {
    char kind[8];
    char name[88];
    char first_at[120];
    uint64_t calls;
} Unknown;

static Unknown seen[MAX_UNKNOWN];
static int nseen;
static uint64_t dropped;
static PlatMutex lock = PLAT_MUTEX_INIT;
static int mode = -1;   // -1 not read yet, 0 fatal, 1 log

int rt_unknown_tolerated(void) {
    int m = __atomic_load_n(&mode, __ATOMIC_ACQUIRE);
    if (m < 0) {
        const char *v = cfg_get("TOTK_UNKNOWN");
        m = v && !strcmp(v, "log");
        if (v && *v && m == 0 && strcmp(v, "fatal")) rt_log("unknown: TOTK_UNKNOWN=%s is neither log nor fatal: fatal", v);
        __atomic_store_n(&mode, m, __ATOMIC_RELEASE);
    }
    return m;
}

int rt_unknown(const char *kind, const char *name, const char *at) {
    if (!rt_unknown_tolerated()) return 0;
    plat_mutex_lock(&lock);
    Unknown *u = NULL;
    for (int i = 0; i < nseen && !u; i++)
        if (!strcmp(seen[i].kind, kind) && !strcmp(seen[i].name, name)) u = &seen[i];
    int first = !u;
    if (!u && nseen < MAX_UNKNOWN) {
        u = &seen[nseen];
        snprintf(u->kind, sizeof u->kind, "%s", kind);
        snprintf(u->name, sizeof u->name, "%s", name);
        snprintf(u->first_at, sizeof u->first_at, "%s", at ? at : "?");
        __atomic_store_n(&nseen, nseen + 1, __ATOMIC_RELEASE);
    }
    if (u) u->calls++;
    else dropped++;
    plat_mutex_unlock(&lock);
    if (first) rt_log("unknown: %s %s from %s", kind, name, at ? at : "?");
    return 1;
}

// No lock: rt_fatal calls it, possibly on a thread that holds it. Entries are complete before nseen counts them.
void rt_unknown_report(void) {
    if (__atomic_load_n(&mode, __ATOMIC_ACQUIRE) != 1) return;
    int n = __atomic_load_n(&nseen, __ATOMIC_ACQUIRE);
    rt_log("unknown: %d different calls the host does not implement (TOTK_UNKNOWN=log)%s", n,
           dropped ? ", more not counted" : "");
    for (int i = 0; i < n; i++)
        rt_log("unknown:\t%s\t%s\t%llu\t%s", seen[i].kind, seen[i].name, (unsigned long long)seen[i].calls,
               seen[i].first_at);
}

// Kept for --probe-unknown (main.c): the table without a game.
int rt_unknown_count(void) {
    plat_mutex_lock(&lock);
    int n = nseen;
    plat_mutex_unlock(&lock);
    return n;
}
