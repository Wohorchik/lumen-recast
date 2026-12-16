// Button prompt images for Z-A, see ui_icons.h.
// Table file (little endian): "ZAICONS1", u32 count, u32 reserved; then per entry: u64 hash, u32 nvn_format, u32 width,
// u32 height, u32 size, size bytes padded to a multiple of 8. hash is FNV-1a 64 over the first `size` bytes of the
// game's texture storage; the bytes are the replacement's storage of the same size.
//
// Every table next to romfs-index.bin is read once, at the first texture (no file I/O under the texture lock after
// that). The style in effect is picked again whenever the prompts setting, the pad layout or the pad changes
// (input_prompts_style; with prompts = auto from the pad's family). A change bumps the generation: vk_texture.c uploads
// a prompt texture again, from the game's own storage, the next time it is used, so the prompts follow without a restart
// and no other texture is touched. TOTK_UI_ICONS names one table that stays in effect.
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
typedef struct { Icon *icons; uint32_t n; } Table;

static const char *const styles[] = {"pc", "ps", "ps-label", "xbox", "xbox-label"};
enum { N_STYLES = sizeof styles / sizeof *styles, CUSTOM = N_STYLES };
static Table tables[N_STYLES + 1];   // [CUSTOM]: TOTK_UI_ICONS
#define MAX_ICON 8192
static int loaded, log_all, failed, custom, any;   // any: some table has images
static uint32_t log_left = 400;

static uint64_t fnv64(const uint8_t *p, uint64_t n) {
    uint64_t h = 0xcbf29ce484222645ull;
    for (uint64_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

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
    if (__atomic_load_n(&loaded, __ATOMIC_ACQUIRE)) return;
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
        return 0;
    }
    uint8_t *buf = malloc((size_t)sz);
    PlatFile *f = plat_file_open(path);
    int ok = buf && f && plat_file_pread(f, buf, (uint32_t)sz, 0) == sz && !memcmp(buf, "ZAICONS1", 8);
    if (f) plat_file_close(f);
    if (!ok) {
        rt_log("ui icons: %s is not readable or not a table", path);
        free(buf);
        failed = 1;
        return 0;
    }
    uint32_t n = *(uint32_t *)(buf + 8);
    if (n > (uint64_t)(sz - 16) / 24) n = (uint32_t)((uint64_t)(sz - 16) / 24);
    Icon *tab = calloc(n ? n : 1, sizeof *tab);
    if (!tab) {
        free(buf);
        failed = 1;
        return 0;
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
    t->icons = tab, t->n = k;
    any |= k > 0;
    rt_log("ui icons: %u images from %s", k, path);
    return k > 0;
}

static void load(void) {
    log_all = cfg_get("TOTK_ICON_LOG") && *cfg_get("TOTK_ICON_LOG") == '1';
    char path[2200];
    const char *file = cfg_get("TOTK_UI_ICONS");
    if (file && *file) {
        snprintf(path, sizeof path, "%s", file);
        custom = load_table(path, &tables[CUSTOM]);
        return;
    }
    for (int i = 0; i < N_STYLES; i++)
        if (table_path(styles[i], path, sizeof path)) load_table(path, &tables[i]);
}

// ---- the style in effect
static volatile uint32_t generation = 1;   // bumped when the style in effect changes
static int cur = -1;                       // index into styles (or CUSTOM), -1 the game's own; under lock
static int auto_last = -1;                 // prompts = auto: the style of the last pad, kept while none is connected
static unsigned seen_cfg = ~0u;
static uint32_t seen_pad = ~0u;
static int seen_layout = -2;

static int style_index(const char *name) {
    for (int i = 0; name && i < N_STYLES; i++)
        if (!strcmp(styles[i], name)) return tables[i].n ? i : -1;   // a style without its table: the game's own
    return -1;
}

// Under lock: the style for the settings and the pad now, cached until one of them changes.
static int pick(void) {
    if (custom) return CUSTOM;
    unsigned ver = cfg_version();
    GpProfile prof;
    uint32_t pad_gen;
    int have = input_pad_profile(&prof, &pad_gen), layout = input_pad_layout();
    if (ver == seen_cfg && pad_gen == seen_pad && layout == seen_layout) return cur;
    seen_cfg = ver, seen_pad = pad_gen, seen_layout = layout;
    const char *set_layout = cfg_value("TOTK_PAD_LAYOUT");
    int prompts = input_prompts_pick(cfg_get("TOTK_PROMPTS"), set_layout);
    int lay = layout >= 0 ? layout : input_pad_layout_pick(set_layout, 0);
    int next;
    if (prompts == PROMPTS_AUTO) {
        if (have) auto_last = style_index(input_prompts_style(prompts, lay, prof.family, prof.labels[0] == PAD_LABEL_A));
        next = auto_last;
    } else {
        next = style_index(input_prompts_style(prompts, lay, GP_FAMILY_NONE, 0));
    }
    if (next != cur) {
        cur = next;
        __atomic_add_fetch(&generation, 1, __ATOMIC_RELEASE);
        rt_log("ui icons: prompts %s%s%s", next >= 0 ? styles[next] : "of the game", prompts == PROMPTS_AUTO ? " (auto, " : "",
               prompts == PROMPTS_AUTO ? (have ? prof.name : "no gamepad, kept)") : "");
    }
    return cur;
}

uint32_t ui_icons_generation(void) {
    ensure();
    plat_mutex_lock(&lock);
    pick();
    uint32_t g = __atomic_load_n(&generation, __ATOMIC_ACQUIRE);
    plat_mutex_unlock(&lock);
    return g;
}

const char *ui_icons_active(void) {
    ensure();
    plat_mutex_lock(&lock);
    int s = pick();
    plat_mutex_unlock(&lock);
    return s < 0 ? NULL : s == CUSTOM ? "custom" : styles[s];
}

// The entry of table t matching the texture, NULL for none. Each storage size is hashed once per call (hashes[]).
static const Icon *find(const Table *t, int fmt, uint32_t w, uint32_t h, const uint8_t *mem, uint64_t size,
                        uint64_t *hash_size, uint64_t *hash) {
    for (uint32_t i = 0; i < t->n; i++) {
        const Icon *c = &t->icons[i];
        if (c->fmt != (uint32_t)fmt || c->w != w || c->h != h || c->size > size) continue;
        if (*hash_size != c->size) *hash_size = c->size, *hash = fnv64(mem, c->size);
        if (*hash == c->hash) return c;
    }
    return NULL;
}

// The storage of the texture with the matching image replaced: a buffer of `size` bytes (the texture's whole storage,
// so nothing reads past it), valid until the next call. Called with the texture lock held.
const uint8_t *ui_icons_replace(int fmt, uint32_t w, uint32_t h, const uint8_t *mem, uint64_t size, uint32_t *gen) {
    static uint8_t scratch[MAX_ICON];
    *gen = 0;
    ensure();
    if (!mem || (fmt != 0x49 && fmt != 0x4B) || w > 128 || h > 128 || size > MAX_ICON) return NULL;
    if (!any && !log_all) return NULL;
    plat_mutex_lock(&lock);
    int s = pick();
    uint32_t g = __atomic_load_n(&generation, __ATOMIC_ACQUIRE);
    plat_mutex_unlock(&lock);
    uint64_t hs = ~0ull, hv = 0;
    const Icon *hit = NULL;
    int prompt = 0;
    if (s >= 0) prompt = (hit = find(&tables[s], fmt, w, h, mem, size, &hs, &hv)) != NULL;
    for (int i = 0; i <= N_STYLES && !prompt; i++)   // a prompt image of any style: uploaded again when the style changes
        prompt = i != s && find(&tables[i], fmt, w, h, mem, size, &hs, &hv) != NULL;
    if (prompt) *gen = g;
    if (hit) {
        memcpy(scratch, mem, size);
        memcpy(scratch, hit->data, hit->size);
        if (log_all && log_left)
            log_left--, rt_log("ui icons: replaced fmt %#x %ux%u storage %llu entry %u hash %016llx", fmt, w, h,
                               (unsigned long long)size, hit->size, (unsigned long long)hit->hash);
        return scratch;
    }
    if (log_all && log_left && !prompt) {
        log_left--;
        rt_log("ui icons: seen fmt %#x %ux%u storage %llu hash(all) %016llx", fmt, w, h, (unsigned long long)size,
               (unsigned long long)fnv64(mem, size));
    }
    return NULL;
}
