// Button prompt images for Z-A, see ui_icons.h.
// Table file (little endian): "ZAICONS1", u32 count, u32 reserved; then per entry: u64 hash, u32 nvn_format, u32 width,
// u32 height, u32 size, size bytes padded to a multiple of 8. hash is FNV-1a 64 over the first `size` bytes of the
// game's texture storage; the bytes are the replacement's storage of the same size.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "cfg.h"
#include "fs.h"
#include "host.h"
#include "input.h"
#include "input_map.h"
#include "platform/platform.h"
#include "ui_icons.h"

typedef struct { uint64_t hash; uint32_t fmt, w, h, size; const uint8_t *data; } Icon;

static Icon *icons;
static uint32_t nicons;
#define MAX_ICON 8192
static int loaded, log_all, failed;
static uint32_t log_left = 400;

static uint64_t fnv64(const uint8_t *p, uint64_t n) {
    uint64_t h = 0xcbf29ce484222645ull;
    for (uint64_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

static const char *active;

const char *ui_icons_style_for(const char *prompts, const char *pad_layout) {
    if (!prompts || !*prompts) return NULL;
    // auto: the gamepad connected now (input_prompts_resolve); the face buttons by the pad layout as for a set style
    int pick = input_prompts_resolve(input_prompts_pick(prompts, pad_layout));
    int by_position = input_pad_layout_pick(pad_layout, 0) == PAD_LAYOUT_NINTENDO;
    switch (pick) {
    case PROMPTS_PC: return "pc";
    case PROMPTS_PS: return by_position ? "ps" : "ps-label";
    case PROMPTS_XBOX: return by_position ? "xbox" : "xbox-label";
    default: return NULL;
    }
}

static int table_path(const char *style, char *path, size_t n) {
    return snprintf(path, n, "%s/ui-icons-%s.bin", romfs_index_dir(), style) < (int)n;
}

int ui_icons_ready(const char *style) {
    char path[2200];
    return style && table_path(style, path, sizeof path) && plat_file_size(path) >= 16;
}

static PlatMutex lock = PLAT_MUTEX_INIT;
static void load(void);
static void ensure(void) {
    plat_mutex_lock(&lock);
    if (!loaded) load(), __atomic_store_n(&loaded, 1, __ATOMIC_RELEASE);
    plat_mutex_unlock(&lock);
}

int ui_icons_failed(void) {
    ensure();
    return failed;
}

const char *ui_icons_active(void) {
    ensure();
    return nicons ? active : NULL;
}

static void load(void) {
    const char *want = NULL;
    log_all = cfg_get("TOTK_ICON_LOG") && *cfg_get("TOTK_ICON_LOG") == '1';
    char path[2200];
    const char *file = cfg_get("TOTK_UI_ICONS");
    if (file && *file) {
        snprintf(path, sizeof path, "%s", file);
    } else {
        const char *prompts = cfg_get("TOTK_PROMPTS");
        const char *style = ui_icons_style_for(prompts, cfg_get("TOTK_PAD_LAYOUT"));
        if (prompts && !strcasecmp(prompts, "auto"))
            rt_log("ui icons: prompts = auto, %s", style ? style : "the game's own (a Nintendo-labelled pad)");
        if (!style || !table_path(style, path, sizeof path)) return;
        want = style;
    }
    int64_t sz = plat_file_size(path);
    if (sz < 16) {
        if (log_all) rt_log("ui icons: no table at %s", path);
        return;
    }
    uint8_t *buf = malloc((size_t)sz);
    PlatFile *f = plat_file_open(path);
    int ok = buf && f && plat_file_pread(f, buf, (uint32_t)sz, 0) == sz && !memcmp(buf, "ZAICONS1", 8);
    if (f) plat_file_close(f);
    if (!ok) {
        rt_log("ui icons: %s is not readable or not a table", path);
        free(buf);
        failed = 1;
        return;
    }
    uint32_t n = *(uint32_t *)(buf + 8);
    if (n > (uint64_t)(sz - 16) / 24) n = (uint32_t)((uint64_t)(sz - 16) / 24);
    Icon *tab = calloc(n ? n : 1, sizeof *tab);
    if (!tab) {
        free(buf);
        failed = 1;
        return;
    }
    uint64_t pos = 16;
    uint32_t k = 0;
    for (; k < n && pos + 24 <= (uint64_t)sz; k++) {
        Icon *e = &tab[k];
        memcpy(&e->hash, buf + pos, 8);
        memcpy(&e->fmt, buf + pos + 8, 4), memcpy(&e->w, buf + pos + 12, 4);
        memcpy(&e->h, buf + pos + 16, 4), memcpy(&e->size, buf + pos + 20, 4);
        pos += 24;
        if (e->size > MAX_ICON || pos + e->size > (uint64_t)sz) break;
        e->data = buf + pos;
        pos += (e->size + 7) & ~7ull;
    }
    if (!k) failed = 1;
    icons = tab, nicons = k;
    active = want;
    rt_log("ui icons: %u images from %s", k, path);
}

// The storage of the texture with the matching image replaced: a buffer of `size` bytes (the texture's whole storage,
// so nothing reads past it), valid until the next call. Called with the texture lock held.
const uint8_t *ui_icons_replace(int fmt, uint32_t w, uint32_t h, const uint8_t *mem, uint64_t size) {
    static uint8_t scratch[MAX_ICON];
    if (!__atomic_load_n(&loaded, __ATOMIC_ACQUIRE)) ensure();
    if (!mem || (fmt != 0x49 && fmt != 0x4B) || w > 128 || h > 128 || size > MAX_ICON) return NULL;
    if (!nicons && !log_all) return NULL;
    for (uint32_t i = 0; i < nicons; i++) {
        const Icon *c = &icons[i];
        if (c->fmt != (uint32_t)fmt || c->w != w || c->h != h || c->size > size || fnv64(mem, c->size) != c->hash)
            continue;
        memcpy(scratch, mem, size);
        memcpy(scratch, c->data, c->size);
        if (log_all && log_left)
            log_left--, rt_log("ui icons: replaced fmt %#x %ux%u storage %llu entry %u hash %016llx", fmt, w, h,
                               (unsigned long long)size, c->size, (unsigned long long)c->hash);
        return scratch;
    }
    if (log_all && log_left) {
        log_left--;
        rt_log("ui icons: seen fmt %#x %ux%u storage %llu hash(all) %016llx", fmt, w, h, (unsigned long long)size,
               (unsigned long long)fnv64(mem, size));
    }
    return NULL;
}
