// Frame replay stand (probe), see stand.h. Guest memory is identity-mapped, so the player commits the same addresses in
// its own reservation and copies the bytes back; host state (pools, images, slots, recordings) is saved by its layer.
// File: "STAND01\n", header, memory, pools, device buffers, images, then one 'S' record per submission of the frame
// (memory pages changed since the previous one, descriptor slots, recordings) and one 'P' record (the present).
#include "stand.h"

#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "dispatch.h"
#include "layout.h"
#include "nvn_api.h"
#include "platform/platform.h"
#include "vk_dlaa.h"

#ifdef _WIN32
#include <windows.h>

#define PAGE 4096ull

void rt_write_png(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h);   // boot.c

typedef struct { uint64_t magic, lo[4], size[4]; int32_t depth_minus_w, pad; uint64_t serial; } StandHdr;

static const char *cap_dir;
static uint64_t cap_frame;
static int cap_on = -1, armed;
static int dumping;   // the state before the frame is being saved: submissions wait
static FILE *cap;
static uint64_t *hash[4];          // per page of each range: 0 not committed, else the hash of its content
static StandHdr hdr;
static int nsubmit;
static int inflight;                      // submissions between the hook and the back end's submit
static _Thread_local int counted;         // this thread is one of them
#define STAND_FORMAT 1                    // StandHdr.pad; 0: captures from before the field, same layout
static PlatMutex cap_lock = PLAT_MUTEX_INIT;   // the file: submissions of several game threads, and the present

static void ranges(StandHdr *h) {
    const RtGuestLayout *l = mem_layout();
    h->lo[0] = MOD_MAIN_BASE;
    h->size[0] = ((rt_layout[rt_layout_count - 1].base + rt_layout[rt_layout_count - 1].size + 0xffff) & ~0xffffull) - MOD_MAIN_BASE;
    h->lo[1] = RT_KERNEL_BASE, h->size[1] = RT_KERNEL_SIZE;
    h->lo[2] = l->aslr.base, h->size[2] = l->alias.base - l->aslr.base;   // stack and heap block, and the gap above
    h->lo[3] = l->alias.base, h->size[3] = l->alias.size;
}

static uint64_t page_hash(const uint8_t *p) {
    uint64_t h = 0x9e3779b97f4a7c15ull, any = 0, w;
    for (unsigned i = 0; i < PAGE; i += 8) {
        memcpy(&w, p + i, 8);
        any |= w;
        h = (h ^ w) * 0xff51afd7ed558ccdull;
        h ^= h >> 32;
    }
    if (!any) return 1;          // a zero page
    return h < 2 ? h + 2 : h;
}

static void put_run(FILE *f, uint64_t addr, uint64_t len, int zero) {
    stand_w64(f, addr);
    stand_w64(f, len);
    stand_w32(f, (uint32_t)zero);
    if (!zero) stand_w(f, (const void *)(uintptr_t)addr, len);
}

// Writes the pages whose content differs from the last call (all of them on the first), ending with address 0.
static uint64_t mem_save(FILE *f) {
    uint64_t bytes = 0;
    for (int r = 0; r < 4; r++) {
        uint64_t a = hdr.lo[r], end = a + hdr.size[r];
        if (!hash[r]) hash[r] = calloc(hdr.size[r] / PAGE, sizeof *hash[r]);
        if (!hash[r]) rt_fatal("stand: out of memory for the page hashes");
        while (a < end) {
            MEMORY_BASIC_INFORMATION mi;
            if (!VirtualQuery((void *)(uintptr_t)a, &mi, sizeof mi)) break;
            uint64_t stop = (uint64_t)(uintptr_t)mi.BaseAddress + mi.RegionSize;
            if (stop > end) stop = end;
            if (mi.State == MEM_COMMIT && !(mi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
                uint64_t run = 0;
                int zero = 0;
                for (uint64_t p = a; p < stop; p += PAGE) {
                    uint64_t h = page_hash((const uint8_t *)(uintptr_t)p), *old = &hash[r][(p - hdr.lo[r]) / PAGE];
                    int changed = h != *old, z = h == 1;
                    *old = h;
                    if (run && (!changed || z != zero || p - run >= (16u << 20))) {
                        put_run(f, run, p - run, zero);
                        if (!zero) bytes += p - run;
                        run = 0;
                    }
                    if (changed && !run) run = p, zero = z;
                }
                if (run) {
                    put_run(f, run, stop - run, zero);
                    if (!zero) bytes += stop - run;
                }
            }
            a = stop;
        }
    }
    stand_w64(f, 0);
    return bytes;
}

// Reads one mem_save block into guest memory, writing only pages that differ; tells the back end about them when told.
static void mem_load(FILE *f, int notify) {
    static uint8_t *buf;
    static const uint8_t zeros[PAGE];
    if (!buf && !(buf = malloc(16u << 20))) rt_fatal("stand: out of memory");
    for (uint64_t addr; (addr = stand_r64(f)) != 0;) {
        uint64_t len = stand_r64(f);
        int zero = (int)stand_r32(f);
        if (!VirtualAlloc((void *)(uintptr_t)addr, len, MEM_COMMIT, PAGE_READWRITE))
            rt_fatal("stand: cannot commit %#llx + %#llx (error %lu)", (unsigned long long)addr, (unsigned long long)len,
                     GetLastError());
        if (!zero && len > (16u << 20)) rt_fatal("stand: run of %llu bytes", (unsigned long long)len);
        if (!zero) stand_r(f, buf, len);
        for (uint64_t o = 0; o < len; o += PAGE) {
            void *dst = (void *)(uintptr_t)(addr + o);
            const uint8_t *src = zero ? zeros : buf + o;
            if (!memcmp(dst, src, PAGE)) continue;
            DWORD prot;
            MEMORY_BASIC_INFORMATION mi;
            if (VirtualQuery(dst, &mi, sizeof mi) && mi.Protect != PAGE_READWRITE && mi.Protect != PAGE_EXECUTE_READWRITE)
                VirtualProtect(dst, PAGE, PAGE_READWRITE, &prot);
            memcpy(dst, src, PAGE);
            if (notify) gfx_backend()->guest_written(addr + o, PAGE);
        }
    }
}

// The pixels of a presented texture as RGBA with opaque alpha, NULL for a format the stand does not read.
static uint8_t *read_rgba(const tex_t *t) {
    int fmt = t->d.format;
    int bgra = fmt == NVN_FORMAT_BGRA8 || fmt == NVN_FORMAT_BGRA8_SRGB;
    if (!bgra && fmt != NVN_FORMAT_RGBA8 && fmt != NVN_FORMAT_RGBA8_SRGB) {
        rt_log("stand: the presented texture has NVN format %#x, not read", fmt);
        return NULL;
    }
    uint32_t w = t->d.width, h = t->d.height;
    uint8_t *px = malloc(4ull * w * h);
    if (!px) rt_fatal("stand: out of memory for the shot");
    view_t view;
    memset(&view, 0, sizeof view);
    NVNcopyRegion r = {.width = (int)w, .height = (int)h, .depth = 1};
    gfx_backend()->finish();
    gfx_backend()->read_texels(t, &view, &r, px, 4ull * w, 4ull * w * h);
    for (size_t i = 0; i < (size_t)w * h; i++) {
        if (bgra) { uint8_t x = px[4 * i]; px[4 * i] = px[4 * i + 2], px[4 * i + 2] = x; }
        px[4 * i + 3] = 255;
    }
    return px;
}

static void write_shot(const uint8_t *px, uint32_t w, uint32_t h, const char *dir, const char *name) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    rt_write_png(path, px, w, h);
    rt_log("stand: wrote %s (%ux%u)", path, w, h);
}

static void shot(const tex_t *t, const char *dir, const char *name) {
    uint8_t *px = read_rgba(t);
    if (!px) return;
    write_shot(px, t->d.width, t->d.height, dir, name);
    free(px);
}

static int capture_on(void) {
    if (cap_on < 0) {
        cap_dir = getenv("TOTK_STAND_CAPTURE");   // environment only: lumen.ini cannot turn capture on
        const char *n = getenv("TOTK_STAND_FRAME");
        cap_frame = n ? strtoull(n, NULL, 0) : 0;
        cap_on = cap_dir && *cap_dir && cap_frame > 1;
        if (cap_on && gfx_replay_async()) {
            rt_log("stand: capture needs TOTK_REPLAY_ASYNC=0, off");
            cap_on = 0;
        }
        if (cap_on) rt_log("stand: will capture frame %llu into %s", (unsigned long long)cap_frame, cap_dir);
    }
    return cap_on;
}

void nvn_stand_submit(const uint64_t *handles, int n) {
    if (!capture_on()) return;
    // Counted until the back end has the submission (nvn_stand_submitted): the dump waits for those already past this
    // point. Counter and dumping are both seq_cst, so one side always sees the other. dumping is read before armed: it is
    // cleared only after armed is set, so a submission cannot see both as 0.
    for (;;) {
        __atomic_add_fetch(&inflight, 1, __ATOMIC_SEQ_CST);
        counted = 1;
        if (!__atomic_load_n(&dumping, __ATOMIC_SEQ_CST)) break;
        nvn_stand_submitted();
        plat_mutex_lock(&cap_lock);   // waits here, ahead of the GPU submit, while the starting state is being saved
        plat_mutex_unlock(&cap_lock);
    }
    if (!armed) return;
    plat_mutex_lock(&cap_lock);
    if (!armed) { plat_mutex_unlock(&cap_lock); return; }
    uint64_t t0 = plat_now_ms();
    stand_w32(cap, 'S');
    uint64_t bytes = mem_save(cap);
    vk_stand_pools_save(cap);
    vk_stand_slots_save(cap);
    nvn_stand_handles_save(cap, handles, n);
    rt_log("stand: submission %d: %d command handles, %llu KiB of memory changed (%llu ms)", nsubmit++, n,
           (unsigned long long)(bytes >> 10), (unsigned long long)(plat_now_ms() - t0));
    plat_mutex_unlock(&cap_lock);
}

void nvn_stand_submitted(void) {
    if (!counted) return;
    counted = 0;
    __atomic_sub_fetch(&inflight, 1, __ATOMIC_SEQ_CST);
}

void nvn_stand_present(const tex_t *t, const int crop[4], uint64_t presents) {
    if (!capture_on()) return;
    if (!armed && presents == cap_frame - 1) {
        uint64_t t0 = plat_now_ms();
        char path[1024];
        snprintf(path, sizeof path, "%s/frame.bin", cap_dir);
        CreateDirectoryA(cap_dir, NULL);
        if (!(cap = fopen(path, "wb"))) rt_fatal("stand: cannot write %s", path);
        setvbuf(cap, NULL, _IOFBF, 4u << 20);
        plat_mutex_lock(&cap_lock);
        __atomic_store_n(&dumping, 1, __ATOMIC_SEQ_CST);
        // Bounded: a submission waiting for something this thread holds must not hang the game.
        while (__atomic_load_n(&inflight, __ATOMIC_SEQ_CST) && plat_now_ms() - t0 < 2000) Sleep(1);
        if (__atomic_load_n(&inflight, __ATOMIC_SEQ_CST)) rt_log("stand: a submission is still in flight after 2 s");
        gfx_backend()->finish();
        memcpy(&hdr.magic, "STAND01\n", 8);
        ranges(&hdr);
        hdr.pad = STAND_FORMAT;
        nvn_stand_state_get(&hdr.depth_minus_w, &hdr.serial);
        stand_w(cap, &hdr, sizeof hdr);
        uint64_t bytes = mem_save(cap), m = (uint64_t)_ftelli64(cap);
        vk_stand_pools_save(cap);
        uint64_t p = (uint64_t)_ftelli64(cap);
        vk_stand_devbuf_save(cap);
        uint64_t d = (uint64_t)_ftelli64(cap);
        vk_stand_images_save(cap);
        uint64_t i = (uint64_t)_ftelli64(cap);
        vk_stand_exec_save(cap);
        rt_log("stand: state before frame %llu: memory %llu MiB, pools %llu KiB, device buffers %llu MiB, images %llu MiB "
               "(%llu ms)", (unsigned long long)cap_frame, (unsigned long long)(bytes >> 20),
               (unsigned long long)((p - m) >> 10), (unsigned long long)((d - p) >> 20),
               (unsigned long long)((i - d) >> 20), (unsigned long long)(plat_now_ms() - t0));
        armed = 1;
        __atomic_store_n(&dumping, 0, __ATOMIC_RELEASE);
        plat_mutex_unlock(&cap_lock);
        return;
    }
    if (!armed || presents < cap_frame) return;
    plat_mutex_lock(&cap_lock);   // a submission still being written finishes first
    armed = 0;
    stand_w32(cap, 'P');
    stand_w(cap, t, sizeof *t);
    stand_w(cap, crop, 4 * sizeof *crop);
    uint64_t size = (uint64_t)_ftelli64(cap);
    if (fclose(cap)) rt_fatal("stand: write failed (disk full?)");
    cap_on = 0;
    shot(t, cap_dir, "capture.png");
    rt_log("stand: captured %d submissions, frame.bin %llu MiB; exiting", nsubmit, (unsigned long long)(size >> 20));
    fflush(stderr);
    plat_exit(0);
}

// ---------------------------------------------------------------- player
int nvn_stand_peek(uint64_t *low, uint64_t *alias) {
    const char *dir = getenv("TOTK_STAND_PLAY");
    if (!dir || !*dir) return 0;
    char path[1024];
    snprintf(path, sizeof path, "%s/frame.bin", dir);
    StandHdr h;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;   // nvn_stand_play reports it
    int ok = fread(&h, sizeof h, 1, f) == 1 && !memcmp(&h.magic, "STAND01\n", 8);
    fclose(f);
    if (ok) *low = h.lo[2], *alias = h.lo[3];
    return ok;
}

typedef struct { int64_t mem, submits; } Marks;

static int dry(void) {
    const char *v = getenv("TOTK_STAND_DRY");
    return v && !strcmp(v, "1");
}

// Black into the texture to be presented, so a picture that matches afterwards was drawn by the replay.
static void blank(const tex_t *t) {
    uint32_t w = t->d.width, h = t->d.height;
    uint8_t *px = calloc(4ull * w, h);
    if (!px) rt_fatal("stand: out of memory");
    view_t view;
    memset(&view, 0, sizeof view);
    NVNcopyRegion r = {.width = (int)w, .height = (int)h, .depth = 1};
    gfx_backend()->write_texels(t, &view, &r, px, 4ull * w, 4ull * w * h);
    gfx_backend()->finish();
    free(px);
}

// Replays the recorded submissions once, from the file position of the first one, and presents. *ns: the time in the
// back end (recording, submission and the GPU), without reading the file.
static struct { int ran, jittered; float jx, jy; } dl;   // DLSS in the frame run_frame replayed last

static void run_frame(FILE *f, tex_t *present, int *crop, int *subs, uint64_t *ns) {
    static uint64_t h[8192];
    *subs = 0, *ns = 0;
    for (;;) {
        uint32_t tag = stand_r32(f);
        if (tag == 'P') break;
        if (tag != 'S') rt_fatal("stand: bad record %#x", tag);
        mem_load(f, 1);
        vk_stand_pools_load(f);
        vk_stand_slots_load(f);
        int n = nvn_stand_handles_load(f, h, 8192);
        uint64_t t = kern_now_ns();
        // Control: TOTK_STAND_DRY=1 restores and presents without the recordings, so a picture that still matches was
        // not drawn by the replay.
        if (!dry()) gfx_backend()->submit(h, n);
        *ns += kern_now_ns() - t;
        (*subs)++;
    }
    stand_r(f, present, sizeof *present);
    stand_r(f, crop, 4 * sizeof *crop);
    uint64_t t = kern_now_ns();
    gfx_backend()->finish();   // the GPU is done with the frame; the present (display pacing) is not counted
    *ns += kern_now_ns() - t;
    vk_dlaa_stand_state(&dl.ran, &dl.jittered, &dl.jx, &dl.jy);
    gfx_backend()->present(present, crop, 0);
    gfx_backend()->finish();
}

// The presented texture is named at the end of the file: read past the submissions for it.
static void find_present(FILE *f, int64_t sub_at, tex_t *present) {
    _fseeki64(f, -(int64_t)(sizeof *present + 4 * sizeof(int)), SEEK_END);
    stand_r(f, present, sizeof *present);
    _fseeki64(f, sub_at, SEEK_SET);
}

int nvn_stand_play(const char *dir) {
    char path[1024];
    snprintf(path, sizeof path, "%s/frame.bin", dir);
    FILE *f = fopen(path, "rb");
    if (!f) rt_fatal("stand: cannot read %s", path);
    setvbuf(f, NULL, _IOFBF, 4u << 20);
    if (gfx_replay_async()) rt_fatal("stand: play needs TOTK_REPLAY_ASYNC=0");
    uint64_t t0 = plat_now_ms();
    StandHdr h, mine;
    stand_r(f, &h, sizeof h);
    if (memcmp(&h.magic, "STAND01\n", 8)) rt_fatal("stand: %s is not a capture", path);
    if (h.pad != 0 && h.pad != STAND_FORMAT) rt_fatal("stand: capture format %d, this build reads %d", h.pad, STAND_FORMAT);
    ranges(&mine);
    for (int r = 0; r < 4; r++)
        if (mine.lo[r] != h.lo[r] || mine.size[r] != h.size[r])
            rt_fatal("stand: address range %d is %#llx + %#llx here and %#llx + %#llx in the capture", r,
                     (unsigned long long)mine.lo[r], (unsigned long long)mine.size[r], (unsigned long long)h.lo[r],
                     (unsigned long long)h.size[r]);
    // Where the pictures go, and how many times the frame is replayed (the first is the cold one).
    const char *out = getenv("TOTK_STAND_OUT"), *np = getenv("TOTK_STAND_PASSES");
    if (!out || !*out) out = dir;
    CreateDirectoryA(out, NULL);
    int passes = np ? atoi(np) : 8;
    if (passes < 1 || passes > 100) passes = 8;
    int64_t mem_at = _ftelli64(f);
    mem_load(f, 0);
    nvn_stand_state_set(h.depth_minus_w, h.serial);
    gfx_window_start();
    int64_t pool_at = _ftelli64(f);
    vk_stand_pools_load(f);
    int64_t dev_at = _ftelli64(f);
    vk_stand_devbuf_load(f);
    int64_t img_at = _ftelli64(f);
    vk_stand_images_load(f);
    int64_t exec_at = _ftelli64(f);
    vk_stand_exec_load(f);
    int64_t sub_at = _ftelli64(f);
    rt_log("stand: state restored in %llu ms", (unsigned long long)(plat_now_ms() - t0));
    tex_t present;
    int crop[4], subs;
    // Pass 0 is the frame from the file alone (its time includes making the images and pipelines). Later passes put
    // the same state back and replay it again: repeatability and the render time of a warm frame. The presented texture
    // is blanked before every pass, so a matching picture was drawn by that pass.
    find_present(f, sub_at, &present);
    for (int pass = 0; pass < passes; pass++) {
        if (pass) {
            _fseeki64(f, mem_at, SEEK_SET);
            mem_load(f, 1);
            _fseeki64(f, pool_at, SEEK_SET);
            vk_stand_pools_load(f);
            _fseeki64(f, dev_at, SEEK_SET);
            vk_stand_devbuf_load(f);
            _fseeki64(f, img_at, SEEK_SET);
            vk_stand_images_load(f);
            _fseeki64(f, exec_at, SEEK_SET);
            vk_stand_exec_load(f);
        }
        blank(&present);
        _fseeki64(f, sub_at, SEEK_SET);
        uint64_t ns;
        GfxStats was = gfx_stats();
        run_frame(f, &present, crop, &subs, &ns);
        GfxStats g = gfx_stats();
        rt_log("stand: pass %d: %d submissions rendered in %.1f ms, draws skipped %llu, shader failures %llu", pass, subs,
               (double)ns / 1e6, (unsigned long long)(g.draws_skipped - was.draws_skipped),
               (unsigned long long)(g.shader_failures - was.shader_failures));
        if (pass > 2) continue;
        char name[32];
        snprintf(name, sizeof name, dry() ? "dry-pass%d.png" : pass == 0 ? "replay.png" : "replay-pass%d.png", pass);
        shot(&present, out, name);
    }
    // Jitter sweep (TOTK_STAND_SWEEP=1, DLSS on): the frame once per jitter phase from the same state and without history,
    // the darkest and brightest value of every pixel over the phases. What flickers in the game as the jitter goes round
    // differs between the two. Phase 0 is replayed again at the end: it must give the same picture.
    const char *sw = getenv("TOTK_STAND_SWEEP");
    if (sw && !strcmp(sw, "1")) {
        uint32_t w = present.d.width, hh = present.d.height, phases = 0;
        size_t bytes = 4ull * w * hh;
        uint8_t *lo = malloc(bytes), *hi = malloc(bytes), *first = NULL;
        if (!lo || !hi) rt_fatal("stand: out of memory");
        memset(lo, 255, bytes), memset(hi, 0, bytes);
        for (uint32_t i = 0; i <= (phases ? phases : 1); i++) {
            _fseeki64(f, mem_at, SEEK_SET);
            mem_load(f, 1);
            _fseeki64(f, pool_at, SEEK_SET);
            vk_stand_pools_load(f);
            _fseeki64(f, dev_at, SEEK_SET);
            vk_stand_devbuf_load(f);
            _fseeki64(f, img_at, SEEK_SET);
            vk_stand_images_load(f);
            _fseeki64(f, exec_at, SEEK_SET);
            vk_stand_exec_load(f);
            blank(&present);
            uint32_t n = vk_dlaa_stand_phase(phases && i == phases ? 0 : i);
            if (!n) { rt_log("stand: sweep: DLSS has not run in this replay"); break; }
            phases = n;
            _fseeki64(f, sub_at, SEEK_SET);
            uint64_t ns;
            run_frame(f, &present, crop, &subs, &ns);
            uint8_t *px = read_rgba(&present);
            if (!px) break;
            rt_log("stand: sweep %u/%u ran %d jittered %d offset %.3f %.3f", i, phases, dl.ran, dl.jittered, dl.jx, dl.jy);
            if (i == phases) {
                size_t diff = 0;
                for (size_t k = 0; k < bytes; k += 4) diff += memcmp(px + k, first + k, 4) != 0;
                rt_log("stand: sweep repeat of phase 0 differs in %llu pixels", (unsigned long long)diff);
            } else {
                for (size_t k = 0; k < bytes; k++) {
                    if (px[k] < lo[k]) lo[k] = px[k];
                    if (px[k] > hi[k]) hi[k] = px[k];
                }
                if (!i) { first = px; continue; }
            }
            free(px);
        }
        if (first) {
            for (size_t k = 3; k < bytes; k += 4) lo[k] = hi[k] = 255;
            write_shot(lo, w, hh, out, "sweep-min.png");
            write_shot(hi, w, hh, out, "sweep-max.png");
        }
        free(lo), free(hi), free(first);
    }
    // Render time. The passes above read the file in between, so the GPU drops its clocks and each one meets another
    // clock: here the same submission is replayed back to back with nothing in between. The picture is no longer
    // compared, so what a repeat leaves in the targets does not matter. One-submission frames only.
    if (subs == 1 && !dry()) {
        static uint64_t h[8192];
        _fseeki64(f, sub_at, SEEK_SET);
        if (stand_r32(f) != 'S') rt_fatal("stand: bad record");
        mem_load(f, 1);
        vk_stand_pools_load(f);
        vk_stand_slots_load(f);
        int n = nvn_stand_handles_load(f, h, 8192);
        for (int i = -20; i < 100; i++) {   // the first 20 warm the clocks up
            uint64_t t = kern_now_ns();
            gfx_backend()->submit(h, n);
            gfx_backend()->finish();
            if (i >= 0) rt_log("stand: timing %.3f ms", (double)(kern_now_ns() - t) / 1e6);
        }
    }
    fclose(f);
    fflush(stderr);
    return 0;
}

#else
void nvn_stand_submit(const uint64_t *handles, int n) { (void)handles, (void)n; }
void nvn_stand_present(const tex_t *t, const int crop[4], uint64_t presents) { (void)t, (void)crop, (void)presents; }
void nvn_stand_submitted(void) {}
int nvn_stand_peek(uint64_t *low, uint64_t *alias) { (void)low, (void)alias; return 0; }
int nvn_stand_play(const char *dir) { (void)dir; rt_log("stand: Windows only"); return 2; }
#endif
