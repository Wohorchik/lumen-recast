// The compute pipeline build of runtime/vk_pipeline.c (vk_pipeline_compute, TOTK_COMPUTE_UNLOCKED) and the "stall:" lines
// of runtime/perf.c, with a made-up Vulkan driver whose builds take as long as the test says. No game, no GPU.
// What only ensure_init and the graphics side need is left unresolved at link time: reaching it would crash. tests/compute_build_check.py runs it.
#include "../runtime/vk_pipeline.c"

#include <pthread.h>
#include <stdarg.h>
#include <time.h>

#include "nvn_api.h"

#define CHECK(c) do { if (!(c)) { printf("line %d: %s\n", __LINE__, #c); failed = 1; } } while (0)
static int failed, unlocked;

// ---- the driver

struct GfxShader { uint8_t key[32]; int id; };
static int builds, building_now, destroyed, fail_builds, build_ms;
static _Atomic int hold;                // a build does not return while set

static VkResult create(VkDevice d, VkPipelineCache c, uint32_t n, const VkComputePipelineCreateInfo *ci,
                       const VkAllocationCallbacks *a, VkPipeline *out) {
    (void)d, (void)c, (void)n, (void)ci, (void)a;
    int id = __atomic_add_fetch(&builds, 1, __ATOMIC_SEQ_CST);
    __atomic_add_fetch(&building_now, 1, __ATOMIC_SEQ_CST);
    if (build_ms) plat_sleep_ms((uint32_t)build_ms);
    while (hold) plat_sleep_ms(1);
    __atomic_sub_fetch(&building_now, 1, __ATOMIC_SEQ_CST);
    if (fail_builds) return VK_ERROR_INITIALIZATION_FAILED;
    *out = (VkPipeline)(uintptr_t)(0x1000 + id);
    return VK_SUCCESS;
}
VkResult vkCreateComputePipelines(VkDevice d, VkPipelineCache c, uint32_t n, const VkComputePipelineCreateInfo *ci,
                                  const VkAllocationCallbacks *a, VkPipeline *out) { return create(d, c, n, ci, a, out); }
void vkDestroyPipeline(VkDevice d, VkPipeline p, const VkAllocationCallbacks *a) {
    (void)d, (void)p, (void)a;
    __atomic_add_fetch(&destroyed, 1, __ATOMIC_SEQ_CST);
}
VkResult vkCreateShaderModule(VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *m) {
    (void)d, (void)ci, (void)a;
    *m = (VkShaderModule)(uintptr_t)1;
    return VK_SUCCESS;
}
void vkDestroyShaderModule(VkDevice d, VkShaderModule m, const VkAllocationCallbacks *a) { (void)d, (void)m, (void)a; }
VkResult vkCreateDescriptorSetLayout(VkDevice d, const VkDescriptorSetLayoutCreateInfo *ci, const VkAllocationCallbacks *a,
                                     VkDescriptorSetLayout *l) {
    (void)d, (void)ci, (void)a;
    *l = (VkDescriptorSetLayout)(uintptr_t)2;
    return VK_SUCCESS;
}
void vkDestroyDescriptorSetLayout(VkDevice d, VkDescriptorSetLayout l, const VkAllocationCallbacks *a) { (void)d, (void)l, (void)a; }
VkResult vkCreatePipelineLayout(VkDevice d, const VkPipelineLayoutCreateInfo *ci, const VkAllocationCallbacks *a, VkPipelineLayout *l) {
    (void)d, (void)ci, (void)a;
    *l = (VkPipelineLayout)(uintptr_t)3;
    return VK_SUCCESS;
}
static int saved_during_build;
VkResult vkGetPipelineCacheData(VkDevice d, VkPipelineCache c, size_t *n, void *data) {
    (void)d, (void)c, (void)data;
    if (__atomic_load_n(&building_now, __ATOMIC_SEQ_CST)) saved_during_build = 1;
    *n = 0;                            // nothing to write
    return VK_SUCCESS;
}

// ---- the platform: reader-writer locks and condition variables on one mutex, so ThreadSanitizer follows them

static pthread_mutex_t pm = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t pc = PTHREAD_COND_INITIALIZER;
#define WORD(m) (*(intptr_t *)(m))     // -1 exclusive, n > 0 shared by n
static int try_ex(PlatMutex *m) { return !WORD(m) && (WORD(m) = -1); }
static int try_sh(PlatMutex *m) { return WORD(m) >= 0 && ++WORD(m); }
static void let(PlatMutex *m, intptr_t by) { WORD(m) += by, pthread_cond_broadcast(&pc); }
int plat_mutex_trylock(PlatMutex *m) { pthread_mutex_lock(&pm); int r = try_ex(m); pthread_mutex_unlock(&pm); return r; }
void plat_mutex_lock(PlatMutex *m) { pthread_mutex_lock(&pm); while (!try_ex(m)) pthread_cond_wait(&pc, &pm); pthread_mutex_unlock(&pm); }
void plat_mutex_unlock(PlatMutex *m) { pthread_mutex_lock(&pm); let(m, 1); pthread_mutex_unlock(&pm); }
void plat_mutex_lock_shared(PlatMutex *m) { pthread_mutex_lock(&pm); while (!try_sh(m)) pthread_cond_wait(&pc, &pm); pthread_mutex_unlock(&pm); }
void plat_mutex_unlock_shared(PlatMutex *m) { pthread_mutex_lock(&pm); let(m, -1); pthread_mutex_unlock(&pm); }
void plat_cond_wait(PlatCond *c, PlatMutex *m) {
    pthread_mutex_lock(&pm);
    intptr_t seen = WORD(c);
    let(m, 1);
    while (WORD(c) == seen) pthread_cond_wait(&pc, &pm);
    while (!try_ex(m)) pthread_cond_wait(&pc, &pm);
    pthread_mutex_unlock(&pm);
}
void plat_cond_broadcast(PlatCond *c) { pthread_mutex_lock(&pm); let((PlatMutex *)c, 1); pthread_mutex_unlock(&pm); }
uint64_t plat_now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec; }
void plat_sleep_ms(uint32_t ms) { nanosleep(&(struct timespec){ms / 1000, (long)(ms % 1000) * 1000000}, NULL); }
uint32_t plat_thread_id(void) { static _Thread_local char here; return (uint32_t)(uintptr_t)&here; }
void plat_local_time(struct tm *out) { time_t t = time(NULL); localtime_r(&t, out); }
void plat_thread_priority(int p) { (void)p; }

// ---- the runtime around it

static const uint32_t spirv[5] = {0x07230203, 0x00010600, 0, 1, 0};
const uint32_t *gfx_shader_spirv(const GfxShader *s, uint64_t *words) { (void)s; if (words) *words = 5; return spirv; }
const uint8_t *gfx_shader_key(const GfxShader *s) { return s->key; }
int gfx_shader_stage(const GfxShader *s) { (void)s; return GFX_STAGE_CS; }
int gfx_shader_resources(const GfxShader *s, int kind, const GfxShaderRes **res) { (void)s, (void)kind; *res = NULL; return 0; }
void gfx_shader_local_size(const GfxShader *s, uint32_t local[3]) { (void)s; local[0] = local[1] = local[2] = 1; }
void gfx_shader_record_flush(int force) { (void)force; }
int gfx_shader_write_drain(uint32_t max_ms) { (void)max_ms; return 1; }
uint64_t kern_now_ns(void) { return plat_now_ns(); }
GfxStats gfx_counters;
unsigned rt_trace;
VkCaps vk_caps;
VkCtx *vk_ctx(void) { return NULL; }

const char *cfg_get(const char *name) {
    if (!strcmp(name, "TOTK_COMPUTE_UNLOCKED")) return unlocked ? "1" : "0";
    return NULL;
}

int cfg_bool(const char *name) { (void)name; return 0; }

static char logged[1 << 18];
static pthread_mutex_t log_mutex = PTHREAD_MUTEX_INITIALIZER;
void rt_vlogf(const char *fmt, va_list ap) {
    pthread_mutex_lock(&log_mutex);
    size_t n = strlen(logged);
    vsnprintf(logged + n, sizeof logged - n, fmt, ap);
    pthread_mutex_unlock(&log_mutex);
}
void rt_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    rt_vlogf(fmt, ap);
    va_end(ap);
}
static int lines_with(const char *text) {
    int n = 0;
    pthread_mutex_lock(&log_mutex);
    for (const char *p = logged; (p = strstr(p, text)); p++) n++;
    pthread_mutex_unlock(&log_mutex);
    return n;
}

// ---- the checks

typedef struct { const GfxShader *cs; VkPipeline pipe; const VkPipeInfo *info; volatile int done; pthread_t t; } Ask;
// Leaves other bytes on the stack at every call: a key with padding then differs between two requests for one shader.
static __attribute__((noinline)) void dirty_stack(void) {
    static _Atomic int n;
    volatile uint8_t b[12000];
    memset((void *)b, ++n, sizeof b);
}
static void *ask_main(void *arg) {
    Ask *a = arg;
    dirty_stack();
    a->pipe = vk_pipeline_compute(a->cs, &a->info);
    __atomic_store_n(&a->done, 1, __ATOMIC_SEQ_CST);
    return NULL;
}
static void ask(Ask *a, const GfxShader *cs) {
    *a = (Ask){.cs = cs};
    pthread_create(&a->t, NULL, ask_main, a);
}
static int done(Ask *a) { return __atomic_load_n(&a->done, __ATOMIC_SEQ_CST); }
static int in_driver(int n) {          // waits up to 5 s for n builds inside the driver
    for (int i = 0; i < 5000; i++, plat_sleep_ms(1))
        if (__atomic_load_n(&building_now, __ATOMIC_SEQ_CST) == n) return 1;
    return 0;
}

static struct GfxShader sh[128];

static void one_build(void) {          // 16 requests for one shader: one build, one pipeline
    Ask a[16];
    builds = 0, build_ms = 10;
    for (int i = 0; i < 16; i++) ask(&a[i], &sh[0]);
    for (int i = 0; i < 16; i++) pthread_join(a[i].t, NULL);
    CHECK(builds == 1);
    for (int i = 0; i < 16; i++) CHECK(a[i].pipe && a[i].pipe == a[0].pipe && a[i].info == a[0].info && a[i].info->pipeline == a[0].pipe);
    build_ms = 0;
}

static void failed_build(void) {       // everyone wakes with no pipeline, and it is not tried again
    Ask a[8];
    const VkPipeInfo *info;
    builds = 0, fail_builds = 1, build_ms = 10;
    for (int i = 0; i < 8; i++) ask(&a[i], &sh[1]);
    for (int i = 0; i < 8; i++) pthread_join(a[i].t, NULL);
    for (int i = 0; i < 8; i++) CHECK(!a[i].pipe);
    fail_builds = 0, build_ms = 0;
    CHECK(!vk_pipeline_compute(&sh[1], &info) && builds == 1);
}

static void others_go_on(void) {       // a long build holds up other threads only when it has the lock
    Ask a, b;
    const VkPipeInfo *info;
    CHECK(vk_pipeline_compute(&sh[2], &info) != VK_NULL_HANDLE);
    hold = 1;
    ask(&a, &sh[3]);
    CHECK(in_driver(1));
    ask(&b, &sh[2]);
    plat_sleep_ms(60);
    CHECK(done(&b) == unlocked);
    CHECK(!done(&a));                  // the dispatch itself waits: none is skipped
    hold = 0;
    pthread_join(a.t, NULL), pthread_join(b.t, NULL);
    CHECK(a.pipe && b.pipe);
}

static void *prebuild_main(void *arg) { dirty_stack(), lb_compute(arg); return NULL; }
static void against_prebuild(void) {   // the boot prebuild has the same shader in the driver: one stays, one goes
    Ask a;
    pthread_t t;
    const VkPipeInfo *info;
    builds = destroyed = 0, hold = 1;
    pthread_create(&t, NULL, prebuild_main, &sh[4]);
    CHECK(in_driver(1));
    ask(&a, &sh[4]);
    CHECK(in_driver(2));               // it does not wait for the idle-priority thread
    hold = 0;
    pthread_join(a.t, NULL), pthread_join(t, NULL);
    CHECK(builds == 2 && a.pipe && vk_pipeline_compute(&sh[4], &info) == a.info->pipeline);
    CHECK(destroyed == 1);
    builds = 0;
    prebuild_main(&sh[6]);             // prebuilt before play: the dispatch finds it
    ask(&a, &sh[6]);
    pthread_join(a.t, NULL);
    CHECK(builds == 1 && a.pipe);
}

static void *save_main(void *arg) { vk_pipeline_save(); __atomic_store_n((int *)arg, 1, __ATOMIC_SEQ_CST); return NULL; }
static void save_at_exit(void) {       // the exit save waits for the build, then goes through
    Ask a;
    pthread_t t;
    int saved = 0;
    hold = 1;
    ask(&a, &sh[5]);
    CHECK(in_driver(1));
    pthread_create(&t, NULL, save_main, &saved);
    plat_sleep_ms(50);
    CHECK(!__atomic_load_n(&saved, __ATOMIC_SEQ_CST));
    hold = 0;
    pthread_join(a.t, NULL), pthread_join(t, NULL);
    CHECK(saved && !saved_during_build && a.pipe);
}

static void many(void) {               // 8 threads over 64 shaders: every shader is built once
    Ask a[8][64];
    builds = 0;
    for (int s = 0; s < 64; s++)
        for (int i = 0; i < 8; i++) ask(&a[i][s], &sh[8 + s]);
    for (int s = 0; s < 64; s++)
        for (int i = 0; i < 8; i++) {
            pthread_join(a[i][s].t, NULL);
            CHECK(a[i][s].pipe && a[i][s].pipe == a[0][s].pipe);
        }
    CHECK(builds == 64);
}

static void stall_lines(void) {
    const VkPipeInfo *info;
    int before = lines_with("stall:");   // of the checks above, in the same 10 s
    logged[0] = 0;
    vk_pipeline_compute(&sh[80], &info);
    CHECK(!lines_with("stall:"));      // a quick build gets no line
    build_ms = 8;
    vk_pipeline_compute(&sh[82], &info);
    CHECK(!lines_with("stall:"));
    build_ms = 30;
    vk_pipeline_compute(&sh[81], &info);
    build_ms = 0;
    CHECK(lines_with("stall: compute pipeline build") == 1 && lines_with("shader 5100000000000000") == 1);
    Ask a;                             // the wait for the lock is a line of its own
    plat_mutex_lock(&P.lock);
    ask(&a, &sh[80]);
    plat_sleep_ms(40);
    plat_mutex_unlock(&P.lock);
    pthread_join(a.t, NULL);
    CHECK(lines_with("stall: wait for the pipeline lock") == 1 && lines_with("stall:") == 2);
    for (int i = 0; i < 100; i++) perf_stall(STALL_XLATE, 20000000, NULL, NULL);
    CHECK(lines_with("stall:") + before == 30);  // the limit per 10 s
}

int main(int argc, char **argv) {
    unlocked = argc > 1 && !strcmp(argv[1], "1");
    for (int i = 0; i < 128; i++) sh[i].key[0] = (uint8_t)i;
    P.ready = 1, P.max_push = 32, P.cache = (VkPipelineCache)(uintptr_t)4;
    strcpy(P.cache_path, "compute-build-check-cache.bin");
    one_build();
    failed_build();
    others_go_on();
    against_prebuild();
    save_at_exit();
    many();
    stall_lines();
    printf("compute_build_check: compute_unlocked %d: %s\n", unlocked, failed ? "FAILED" : "ok");
    return failed;
}
