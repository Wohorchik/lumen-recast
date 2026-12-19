// Guest setjmp/longjmp across lifted frames. Pokémon Legends: Z-A runs Lua 5.4, whose error handling (luaD_throw,
// pcall) is _setjmp/longjmp; TotK imports neither (recomp/regs.py).
//
// A lifted function that calls a setjmp PLT stub saves its own host state at the call site (recomp/gen.py
// Emitter.function call(): `if (!rt_sj_save(rt_sj_enter(c, frame))) <setjmp stub>(c); <reload every register>`).
// rt_sj_enter registers that host save under (guest context, guest jmp_buf address) and returns where to save it; the
// guest setjmp then fills the guest jmp_buf as usual. longjmp is a host override: it finds the registration of its
// jmp_buf for the running guest context, checks that the frame that called setjmp is still running, restores the
// guest registers the guest jmp_buf holds and resumes the host save, so rt_sj_save returns 1 in that function and the
// lifted code continues after the setjmp call with every register reloaded from the Cpu.
//
// Liveness: an entry is dead once the lifted frame that made it has returned. Its guest stack pointer then lies below
// the current one and its host frame address below the current host frame, so entries are dropped by those
// comparisons when a newer one is made and when longjmp searches; no exit path has to pop them. Lua reuses the same
// jmp_buf address on the stack across pcalls: a new entry at that address replaces the old one.
//
// The guest jmp_buf layout is the one of the SDK's own _setjmp (sdk lifted f_700679cef0 in Z-A 2.0.2): x19-x30 at
// 0x00-0x58, sp at 0x68, the low halves of v8-v15 at 0x70-0xa8.
#include <stdint.h>
#include <string.h>

#include "host.h"
#include "platform/platform.h"

#define SJ_MAX 256   // live setjmp frames over all guest contexts (a few per nested pcall)

// One table of slots for every guest context, not one per host thread: a guest fiber (its own Cpu and host fiber,
// runtime/kernel.c) can be resumed on another host thread, and its setjmp entries must go with it. A slot never moves
// while used, so the host save rt_sj_enter hands out stays where rt_sj_save fills it; seq orders the entries of one
// context (newer frames have higher numbers). Entries of different contexts never compare. sj_lock guards the table.
typedef struct { int used; uint64_t seq; const Cpu *c; uint64_t buf, guest_sp; uintptr_t host_frame; PlatJmp j; } SjEntry;
static SjEntry sj[SJ_MAX];
static uint64_t sj_seq;
static PlatMutex sj_lock = PLAT_MUTEX_INIT;

// An entry of context c is dead when its guest frame or its host frame has been left: both stacks grow down, so a
// frame that returned lies below the current stack pointer of the same context.
static int sj_dead(const SjEntry *e, const Cpu *c, uintptr_t host_now) {
    return e->c == c && (e->guest_sp < c->sp || e->host_frame < host_now);
}

// Called by lifted code at a setjmp site, before the guest setjmp: x0 is the guest jmp_buf, c->sp the guest stack
// pointer of the caller, frame the lifted function's host frame. Returns the host save rt_sj_save fills.
void *rt_sj_enter(Cpu *c, void *frame) {
    uintptr_t here = (uintptr_t)__builtin_frame_address(0);
    plat_mutex_lock(&sj_lock);
    SjEntry *free_slot = NULL;
    for (int i = 0; i < SJ_MAX; i++) {
        SjEntry *e = &sj[i];
        if (e->used && (sj_dead(e, c, here) || (e->c == c && e->buf == c->x[0]))) e->used = 0;
        if (!e->used && !free_slot) free_slot = e;
    }
    if (!free_slot) rt_fatal("setjmp: more than %d live setjmp frames", SJ_MAX);
    *free_slot = (SjEntry){.used = 1, .seq = ++sj_seq, .c = c, .buf = c->x[0], .guest_sp = c->sp,
                           .host_frame = (uintptr_t)frame};
    plat_mutex_unlock(&sj_lock);
    return &free_slot->j;
}

void rt_sj_forget(const Cpu *c) {
    plat_mutex_lock(&sj_lock);
    for (int i = 0; i < SJ_MAX; i++)
        if (sj[i].used && sj[i].c == c) sj[i].used = 0;
    plat_mutex_unlock(&sj_lock);
}

// void longjmp(jmp_buf env, int val) / _longjmp: never returns to its caller
static void ov_longjmp(Cpu *c) {
    uint64_t buf = c->x[0];
    int val = (int)(uint32_t)c->x[1];
    uintptr_t here = (uintptr_t)__builtin_frame_address(0);
    char lr[96];
    plat_mutex_lock(&sj_lock);
    SjEntry *e = NULL;
    for (int i = 0; i < SJ_MAX; i++)
        if (sj[i].used && sj[i].c == c && sj[i].buf == buf && (!e || sj[i].seq > e->seq)) e = &sj[i];
    if (!e)
        rt_fatal("longjmp(%#llx) from %s: no setjmp of that buffer is live in this guest context",
                 (unsigned long long)buf, ldr_describe(c->x[30], lr, sizeof lr));
    if (e->host_frame < here || LD64(buf + 0x68) != e->guest_sp)
        rt_fatal("longjmp(%#llx) from %s: the frame that called setjmp has returned (guest sp %#llx, saved %#llx)",
                 (unsigned long long)buf, ldr_describe(c->x[30], lr, sizeof lr), (unsigned long long)e->guest_sp,
                 (unsigned long long)LD64(buf + 0x68));
    for (int i = 0; i < SJ_MAX; i++)   // the frames registered after it were inside the code longjmp leaves
        if (sj[i].used && sj[i].c == c && sj[i].seq > e->seq) sj[i].used = 0;
    plat_mutex_unlock(&sj_lock);
    for (int r = 19; r <= 30; r++) c->x[r] = LD64(buf + 8 * (uint64_t)(r - 19));
    c->sp = LD64(buf + 0x68);
    for (int r = 8; r <= 15; r++) c->v[r] = (u128)LD64(buf + 0x70 + 8 * (uint64_t)(r - 8));
    c->x[0] = (uint64_t)(uint32_t)(val ? val : 1);
    plat_jmp_go(&e->j);
}

HOST_OVERRIDE("longjmp", ov_longjmp);
HOST_OVERRIDE("_longjmp", ov_longjmp);
