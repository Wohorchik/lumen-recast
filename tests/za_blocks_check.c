// za_blocks.c with made-up groups, no game: the sizes the game's update sees, everything put back, what stays as it is.
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <sys/mman.h>
#include <string.h>

#include "../runtime/za_blocks.c"

const int rt_game_version = 202;
const RtGame rt_game = {.program_id = 0x0100F43008C44000ull};

static const char *g_setting;
static FnHook g_hook;
static int g_calls, g_refused;
static float g_saw_in, g_saw_out, g_saw_min, g_saw_max;

const char *cfg_get(const char *name) { return !strcmp(name, "TOTK_BUILDING_DISTANCE") ? g_setting : NULL; }
void rt_log(const char *fmt, ...) { if (strstr(fmt, "not the one expected")) g_refused++; }
void rt_register_fnhook_at(uint64_t addr, FnHook fn) { assert(addr == ZA_BLOCK_UPDATE); g_hook = fn; }

// no game: the group and its area are in this process, the code at its address in a page mapped below
int mem_guest_readable(uint64_t a, uint64_t n) { (void)a, (void)n; return 1; }

static _Alignas(16) unsigned char group[G_SIZE], area[2 * AREA_SIZE];
static float *f_at(unsigned char *p) { return (float *)p; }

void rt_call_original(Cpu *c, uint64_t addr) {
    (void)c, (void)addr;
    g_calls++;
    g_saw_in = f_at(area + A_IN)[0];
    g_saw_out = f_at(area + A_OUT)[0];
    g_saw_min = f_at(group + G_BOX)[0];
    g_saw_max = f_at(group + G_BOX)[4];
}

static void make(float in, float out, uint32_t shape, int areas) {
    memset(group, 0, sizeof group), memset(area, 0, sizeof area);
    uint64_t a = (uint64_t)(uintptr_t)area, end = a + (uint64_t)areas * AREA_SIZE;
    memcpy(group + G_AREAS, &a, 8), memcpy(group + G_END, &end, 8);
    for (int i = 0; i < 3; i++) {
        f_at(area + A_IN)[i] = in, f_at(area + A_OUT)[i] = out;
        f_at(group + G_BOX)[i] = -900 - out, f_at(group + G_BOX)[4 + i] = -900 + out;
    }
    memcpy(area + A_SHAPE, &shape, 4);
}
static int run(void) {
    Cpu c;
    memset(&c, 0, sizeof c);
    c.x[0] = (uint64_t)(uintptr_t)group;
    return g_hook(&c, ZA_BLOCK_UPDATE);
}

int main(void) {
    // the code check reads the address itself: a page there
    void *page = mmap((void *)(ZA_BLOCK_UPDATE & ~0xfffull), 0x2000, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    assert(page != MAP_FAILED);

    g_setting = "2";
    za_blocks_init();                     // zeros there: not the expected code
    assert(!g_hook && g_refused == 1);
    memcpy((void *)ZA_BLOCK_UPDATE, prologue, sizeof prologue);
    g_setting = NULL;
    za_blocks_init();                     // the game's own distance: nothing hooked
    assert(!g_hook);
    g_setting = "4";
    za_blocks_init();                     // out of range: the game's own
    assert(!g_hook);
    g_setting = "2";
    za_blocks_init();
    assert(g_hook);

    unsigned char g0[sizeof group], a0[sizeof area];
    make(200, 205, SHAPE_BOX, 1);
    memcpy(g0, group, sizeof g0), memcpy(a0, area, sizeof a0);
    assert(run() == 1 && g_calls == 1);
    assert(g_saw_in == 400 && g_saw_out == 410 && g_saw_min == -1310 && g_saw_max == -490);
    assert(!memcmp(g0, group, sizeof g0) && !memcmp(a0, area, sizeof a0));   // put back

    g_k = 1.5f;
    assert(run() == 1 && g_saw_in == 300 && g_saw_out == 307.5f);
    assert(!memcmp(a0, area, sizeof a0));

    make(400, 450, SHAPE_BOX, 1);         // the opening's places, or a mod's larger block
    assert(run() == 0);
    make(50, 55, SHAPE_BOX, 1);
    assert(run() == 0);
    make(200, 205, 2, 1);                 // another shape
    assert(run() == 0);
    make(200, 205, SHAPE_BOX, 2);         // more than one area
    assert(run() == 0);
    assert(g_calls == 2);
    puts("ok");
    return 0;
}
