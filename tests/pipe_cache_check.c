// The cache file check of runtime/vk_pipeline.c (cache_check, TOTK_PIPE_CACHE_CHECK) through vk_pipeline_prewarm, with a
// made-up Vulkan driver whose pipeline cache is a set of vertex shader numbers, and which may stop reading what a file
// holds while keeping it, as NVIDIA's does. No game, no GPU. What the path does not reach is left unresolved at link
// time: reaching it would crash. tests/pipe_cache_check.py runs it.
#include "../runtime/vk_pipeline.c"

#include <pthread.h>
#include <stdarg.h>
#include <time.h>

#include "nvn_api.h"

#define CHECK(c) do { if (!(c)) { printf("line %d: %s\n", __LINE__, #c); failed = 1; } } while (0)
static int failed;

// ---- the driver

#define RECS 200
struct GfxShader { uint8_t key[32]; uint32_t code[5]; };
static struct GfxShader sh[RECS];

// A cache: entries read from the file (old) and entries stored by this process (own).
typedef struct { uint8_t old[RECS], own[RECS]; } Cache;
static int dead;        // the driver misses every entry it read from a file, and does not store over it
static int mute;        // the driver never reports a hit
static int compiled;    // creations that had to compile
static int live_caches;

VkResult vkCreatePipelineCache(VkDevice d, const VkPipelineCacheCreateInfo *ci, const VkAllocationCallbacks *a,
                               VkPipelineCache *out) {
    (void)d, (void)a;
    Cache *c = calloc(1, sizeof *c);
    const uint8_t *ids = ci->pInitialData;
    for (size_t i = sizeof(VkPipelineCacheHeaderVersionOne); i < ci->initialDataSize; i++) c->old[ids[i]] = 1;
    live_caches++;
    *out = (VkPipelineCache)c;
    return VK_SUCCESS;
}
void vkDestroyPipelineCache(VkDevice d, VkPipelineCache c, const VkAllocationCallbacks *a) {
    (void)d, (void)a;
    live_caches--;
    free((void *)c);
}
// The data is the header and one byte per entry: the size counts the entries, so a dead file's cache does not grow.
VkResult vkGetPipelineCacheData(VkDevice d, VkPipelineCache cache, size_t *n, void *data) {
    (void)d;
    const Cache *c = (const Cache *)cache;
    VkPipelineCacheHeaderVersionOne h = {.headerSize = sizeof h, .headerVersion = VK_PIPELINE_CACHE_HEADER_VERSION_ONE};
    uint8_t all[sizeof h + RECS];
    size_t size = sizeof h;
    memcpy(all, &h, sizeof h);
    for (int i = 0; i < RECS; i++)
        if (c->old[i] || c->own[i]) all[size++] = (uint8_t)i;
    if (data) memcpy(data, all, size);
    *n = size;
    return VK_SUCCESS;
}
VkResult vkCreateShaderModule(VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *m) {
    (void)d, (void)a;
    *m = (VkShaderModule)(uintptr_t)(ci->pCode[3] + 1);
    return VK_SUCCESS;
}
void vkDestroyShaderModule(VkDevice d, VkShaderModule m, const VkAllocationCallbacks *a) { (void)d, (void)m, (void)a; }
VkResult vkCreateGraphicsPipelines(VkDevice d, VkPipelineCache cache, uint32_t n, const VkGraphicsPipelineCreateInfo *ci,
                                   const VkAllocationCallbacks *a, VkPipeline *out) {
    (void)d, (void)n, (void)a;
    Cache *c = (Cache *)cache;
    int id = (int)(uintptr_t)ci->pStages[0].module - 1;
    int hit = c->own[id] || (c->old[id] && !dead);
    if (!hit) compiled++, c->own[id] = !c->old[id];
    for (const VkBaseInStructure *p = ci->pNext; p; p = p->pNext)
        if (p->sType == VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO) {
            VkPipelineCreationFeedback *fb = ((const VkPipelineCreationFeedbackCreateInfo *)p)->pPipelineCreationFeedback;
            fb->flags = VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT |
                        (hit && !mute ? VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT : 0);
        }
    static uintptr_t next = 0x1000;
    *out = (VkPipeline)++next;
    return VK_SUCCESS;
}
void vkDestroyPipeline(VkDevice d, VkPipeline p, const VkAllocationCallbacks *a) { (void)d, (void)p, (void)a; }
VkResult vkCreateDescriptorSetLayout(VkDevice d, const VkDescriptorSetLayoutCreateInfo *ci, const VkAllocationCallbacks *a,
                                     VkDescriptorSetLayout *l) {
    (void)d, (void)ci, (void)a;
    *l = (VkDescriptorSetLayout)(uintptr_t)2;
    return VK_SUCCESS;
}
VkResult vkCreatePipelineLayout(VkDevice d, const VkPipelineLayoutCreateInfo *ci, const VkAllocationCallbacks *a, VkPipelineLayout *l) {
    (void)d, (void)ci, (void)a;
    *l = (VkPipelineLayout)(uintptr_t)3;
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

const uint32_t *gfx_shader_spirv(const GfxShader *s, uint64_t *words) { if (words) *words = 5; return s->code; }
const uint8_t *gfx_shader_key(const GfxShader *s) { return s->key; }
const uint8_t *gfx_shader_input_id(const GfxShader *s) { return s->key; }
int gfx_shader_stage(const GfxShader *s) { (void)s; return GFX_STAGE_VS; }
int gfx_shader_resources(const GfxShader *s, int kind, const GfxShaderRes **res) { (void)s, (void)kind; *res = NULL; return 0; }
uint32_t gfx_shader_inputs(const GfxShader *s, GfxShaderIo io[32]) { (void)s; if (io) memset(io, 0, 32 * sizeof *io); return 0; }
uint32_t gfx_shader_outputs(const GfxShader *s, GfxShaderIo io[32]) { (void)s; if (io) memset(io, 0, 32 * sizeof *io); return 0; }
void gfx_shader_prewarm(const uint8_t (*iids)[32], size_t n, const GfxShader **out, int threads, int procs) {
    (void)threads, (void)procs;
    for (size_t i = 0; i < n; i++) out[i] = &sh[iids[i][0] | iids[i][1] << 8];
}
void gfx_shader_record_flush(int force) { (void)force; }
int gfx_shader_write_drain(uint32_t max_ms) { (void)max_ms; return 1; }
uint32_t plat_cpu_usable(void) { return 1; }
PlatThread *plat_thread_new(void (*fn)(void *), void *arg, const char *name) { (void)fn, (void)arg, (void)name; return NULL; }
int plat_thread_spawn(void (*fn)(void *), void *arg, const char *name, size_t stack) { (void)fn, (void)arg, (void)name, (void)stack; return 0; }
int plat_file_write_atomic(const char *path, const void *data, size_t n) {
    FILE *f = fopen(path, "wb");
    int ok = f && fwrite(data, 1, n, f) == n;
    if (f) fclose(f);
    return ok;
}
uint64_t kern_now_ns(void) { return plat_now_ns(); }
GfxStats gfx_counters;
unsigned rt_trace;
VkCaps vk_caps;
static VkCtx ctx;
VkCtx *vk_ctx(void) { return &ctx; }
static RtConfig config;
const RtConfig *rt_config(void) { return &config; }
static int check_on = 1;
#define FILE_NAME "pipe-cache-check.bin"
#define MARK_NAME FILE_NAME ".rebuilt"
const char *cfg_get(const char *name) { return !strcmp(name, "TOTK_PIPELINE_CACHE") ? FILE_NAME : NULL; }
int cfg_bool(const char *name) {
    if (!strcmp(name, "TOTK_PIPE_CACHE_CHECK")) return check_on;
    return !strcmp(name, "TOTK_PIPE_PREBUILD");
}

const char *cfg_value(const char *name) { (void)name; return "0"; }

static char logged[1 << 18];
void rt_vlogf(const char *fmt, va_list ap) {
    size_t n = strlen(logged);
    vsnprintf(logged + n, sizeof logged - n - 1, fmt, ap);
    strcat(logged, "\n");
}
void rt_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    rt_vlogf(fmt, ap);
    va_end(ap);
}

// ---- the checks

static int exists(const char *p) { FILE *f = fopen(p, "rb"); if (f) fclose(f); return f != NULL; }

// One start: the cache file is loaded, then the prewarm builds `records` recorded pipelines. Returns the compiles.
static int start(int records) {
    logged[0] = 0, compiled = 0;
    if (P.cache) vkDestroyPipelineCache(P.device, P.cache, NULL), P.cache = VK_NULL_HANDLE;
    cache_loaded = 0, saved_size = 0;
    memset(pipes, 0, sizeof pipes);   // the pipelines of the last process (leaked)
    KeyRec *r = calloc((size_t)records, sizeof *r);
    for (int i = 0; i < records; i++) {
        memcpy(r[i].vs, sh[i].key, 32);
    }
    cache_load(&ctx);
    K.file = (uint8_t *)r, K.file_n = (size_t)records, K.built = K.failed = 0;
    vk_pipeline_prewarm();
    CHECK(live_caches == 1);
    return compiled;
}

// How many of the first `records` pipelines the file holds.
static int in_file(int records) {
    uint8_t all[sizeof(VkPipelineCacheHeaderVersionOne) + RECS] = {0};
    FILE *f = fopen(FILE_NAME, "rb");
    size_t n = f ? fread(all, 1, sizeof all, f) : 0;
    if (f) fclose(f);
    int have = 0;
    for (size_t i = sizeof(VkPipelineCacheHeaderVersionOne); i < n; i++) have += all[i] < records;
    return have;
}
static int said(const char *text) { return strstr(logged, text) != NULL; }

int main(void) {
    for (int i = 0; i < RECS; i++) {
        sh[i].key[0] = (uint8_t)i, sh[i].key[1] = (uint8_t)(i >> 8);
        sh[i].code[0] = 0x07230203, sh[i].code[1] = 0x00010600, sh[i].code[3] = (uint32_t)i;
    }
    remove(FILE_NAME), remove(MARK_NAME);
    P.ready = 1, A.on = 1;

    // no file: nothing to check
    CHECK(start(RECS) == RECS && !said("cache check"));
    CHECK(cache_save(1) && in_file(RECS) == RECS);

    // a file the driver reads stays
    CHECK(start(RECS) == 0 && said("cache check: 64 of 64") && !exists(MARK_NAME));

    // the driver stops reading it: replaced in the same start, marked, and the next start compiles nothing
    dead = 1;
    CHECK(start(RECS) == CHECK_SAMPLE + RECS && said("a new one is built") && exists(MARK_NAME) && in_file(RECS) == RECS);
    dead = 0;   // the new file's entries are of the dictionary the driver has
    CHECK(start(RECS) == 0 && said("cache check: 64 of 64") && !exists(MARK_NAME));

    // turned off: the dead file is left alone and everything compiles
    dead = 1, check_on = 0;
    CHECK(start(RECS) == RECS && !said("cache check") && !exists(MARK_NAME));
    check_on = 1;

    // a marked file is kept
    dead = 0, mute = 1;   // a driver that reports no hits
    CHECK(start(RECS) == RECS && said("a new one is built") && exists(MARK_NAME));
    CHECK(start(RECS) == 0 && said("rebuilt for that already") && in_file(RECS) == RECS);
    mute = 0;
    CHECK(start(RECS) == 0 && !exists(MARK_NAME));

    // half of the pipelines are new to the file (a crash before the save): kept, as two fifths hit
    remove(FILE_NAME);
    start(RECS / 2);
    CHECK(cache_save(1) && in_file(RECS) == RECS / 2);
    CHECK(start(RECS) == RECS / 2 && !said("a new one is built"));

    // too few records to judge
    remove(FILE_NAME);
    start(CHECK_MIN - 1);
    CHECK(cache_save(1));
    dead = 1;
    CHECK(start(CHECK_MIN - 1) == 2 * (CHECK_MIN - 1) &&   // the sample and the prewarm
          said("cache check: 0 of 15") && !said("a new one is built"));

    remove(FILE_NAME), remove(MARK_NAME);
    printf("pipe_cache_check: %s\n", failed ? "FAILED" : "ok");
    return failed;
}
